#pragma once

#include "app_config.h"
#include "voice_stick_coordinator.h"

#include <Windows.h>
#include <Winhttp.h>

#include "audio_opus_decoder.h"
#include "speech_energy_gate.h"
#include "tencent_asr_engine.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace voicestick {

/// 腾讯云实时语音识别（WebSocket）客户端。
///
/// 协议要点（参考 https://cloud.tencent.com/document/product/1093/48982）：
/// - 鉴权：URL 查询参数 HMAC-SHA1 签名
/// - 握手成功后服务端先返回 {"code":0,"message":"success","voice_id":"..."}
/// - 音频数据：二进制帧。通用引擎直传 Opus（voice_format=10），每帧封装为
///   "opus"(4B) + 小端长度(2B) + Opus 一帧压缩数据（实现与单测断言均为小端，旧注释
///   误写"大端"）；Hy-ASR 只收裸 PCM（voice_format=1，16k/单声道/16bit 小端），同一份
///   Opus 帧在本地解码后按 40ms 一片上行（引擎能力表见 tencent_asr_engine.h）。
/// - 握手：连接建立后服务端立刻回确认帧 {"code":0,"message":"success","voice_id":…}；
///   引擎不可用时回错误 JSON（如 4001 参数不合法）并立即断开（2026-12-15 实测）。
///   通用引擎沿用「不等确认、连上即发」；Hy-ASR 等到确认帧再发——确认之前被拒就
///   整体回退 16k_zh，此时音频一个字节都还没发出去，无损。
/// - 结束识别：文本帧 JSON（{"type":"end"}）
/// - 识别结果：文本帧 JSON（slice_type 0=开始/1=中间/2=稳态结束）
///
/// Hy-ASR 专有的三件事（默认引擎 16k_zh 一概不走；与 macOS TencentASRClient 同构）：
/// 1. 握手被拒 → 回退 16k_zh（本次会话）并进入冷却期（进程级，10 分钟内不再试）。
/// 2. 单连接音频满 270s 滚动会话：挑一个句间停顿（本地能量判据）让旧连接发 end 收尾，
///    新连接接着发，文本跨连接拼接；等不到停顿则服务端稳态句结果到达时滚，290s 仍没有就强制滚。
///    带 end 的最后一块不滚（它自己就收尾）；滚动之后新连接才失败时交付已累积的文本，不整段报错。
/// 3. 能量门控（SpeechEnergyGate）：整段还没听到人声时中间结果不下发、稳态句不累积，
///    压掉 Hy-ASR 在静音上的幻听。
///
/// 线程模型：worker_ 线程按连接串行推进——一个会话可以依次开多条连接（被拒回退重连、
/// 滚动会话），旧连接的收尾也由同一个 worker 继续读；主线程在 kStreaming 时直接发音频，
/// kStarting 时缓冲。
///
/// 状态机：Disconnected → Connecting → Ready → Streaming → Finishing → Idle
class AsrClientTencent : public AsrClient {
public:
    explicit AsrClientTencent(AppConfig config);
    ~AsrClientTencent() override;

    // ---- AsrClient 接口 ----
    bool Start(AsrSessionOptions options = {}) override;
    void SendOggOpusChunk(std::span<const std::uint8_t> data, bool is_last) override;
    void Cancel() override;
    std::string LastStartError() const override;

    // ---- 静态工具方法（公开以便单元测试）----
    /// engine 决定 engine_model_type 与 voice_format，两者必须成对（见 tencent_asr_engine.h）。
    static std::string BuildSignedUrl(const AppConfig& config, std::string_view voice_id,
                                      std::string_view engine);
    static std::string BuildSignedUrl(const AppConfig& config, std::string_view voice_id) {
        return BuildSignedUrl(config, voice_id, config.tencent_engine_model_type);
    }
    static std::string HmacSha1(std::string_view key, std::string_view message);
    static std::string Base64Encode(std::span<const std::uint8_t> data);
    static std::string UrlEncode(std::string_view value);
    static std::string GenerateVoiceId();
    static std::string MakeEndMessage();
    static ByteVector ExtractTencentOpusFrame(std::span<const std::uint8_t> data);
    /// 从一个 Ogg Opus 块里取出全部 Opus 音频包（Hy-ASR 的 PCM 上行用）：逐页、逐 lacing
    /// 段解析，一页多包也能拆开，OpusHead/OpusTags 不是音频包、跳过。与
    /// ExtractTencentOpusFrame 的差别：那个只认现网 muxer 的「一页一包」，且块首是头页时
    /// 整块丢弃（muxer 第一次 append 把头两页和第一个音频页拼在一起，于是第一个音频帧
    /// 不上行）——通用引擎的现网行为保持不变；这里把第一个音频帧也解出来。
    static std::vector<ByteVector> ExtractTencentOpusPackets(std::span<const std::uint8_t> data);
    static std::string ExtractVoiceText(std::string_view json);
    static int ExtractSliceType(std::string_view json);
    static int ExtractFinalFlag(std::string_view json);
    static int ExtractErrorCode(std::string_view json);
    static std::string ExtractErrorMessage(std::string_view json);
    /// time_offset_ms：服务端的 start/end 是相对单个连接的毫秒数，滚动会话后新连接从头
    /// 计时，加上偏移保持整段时间轴单调、判重键不撞。
    static std::vector<AsrSegment> ExtractWordListSegments(std::string_view json,
                                                           std::set<std::string>* emitted_keys,
                                                           int time_offset_ms = 0);
    static std::string SegmentKey(int start_ms, int end_ms, std::string_view text);
    /// 把单句稳态结果累积到已确定文本上。空 sentence 不改变累积。
    static std::string AccumulateSentence(std::string_view current, std::string_view sentence);
    /// C8：日志脱敏——去掉 URL 的 query 与 fragment，只留 scheme/host/path。
    /// 腾讯签名串（authorization=…/signature=…）就在 query 里，整串入日志等于泄密钥。
    static std::string UrlWithoutQuery(std::string_view url);

    // ---- 单元测试缝（公开以便单元测试；生产路径走真实 WinHTTP 默认值）----
    // WinHTTP 函数指针注入：测试替换为 fake 免真实网络，可复刻「服务端 final=1
    // 后不断开、Receive 无限期阻塞」等死锁场景。
    using WebSocketReceiveFn = DWORD (WINAPI*)(HINTERNET, PVOID, DWORD, DWORD*,
                                               WINHTTP_WEB_SOCKET_BUFFER_TYPE*);
    using WebSocketCloseFn = DWORD (WINAPI*)(HINTERNET, USHORT, PVOID, DWORD);
    using HandleCloseFn = BOOL (WINAPI*)(HINTERNET);
    void SetWinHttpTestSeams(WebSocketReceiveFn receive, WebSocketCloseFn ws_close,
                             HandleCloseFn close);
    /// 直接设置 websocket_ 成员（配合 ShutdownConnection 单测，不走真实连接）。
    void SetWebSocketHandleForTest(HINTERNET handle);
    /// 接收循环（RunWebSocket 的收帧分发段）：独立成函数便于单测 final=1 退出行为。
    void ReceiveLoop(HINTERNET websocket);
    /// 关停连接（公开以便单测断言强制关闭路径）。
    void ShutdownConnection();

    // ---- 热词表同步（B7）----
    // 同步是纯网络操作（Find+Update/Create，WinHTTP 各阶段 10s 超时）。Start() 常被
    // 调用方持 audio_mutex_ 调用（HandleAudioFrame → SendOrBufferOggChunk → Start），
    // 在其中同步等待会把状态机/按键/音频帧全部冻结——故改为后台线程预热 + 幂等触发，
    // 本方法绝不阻塞。线程只持有 config/词表的值拷贝与共享状态，不触碰 this。
    void KickHotwordVocabSync(const std::vector<std::string>& hotwords);
    /// 后台同步已完成后返回词表 ID；未就绪返回空（本次会话不带自动热词表）。
    std::string CachedVocabId() const;

    // ---- 单元测试缝（公开以便单元测试；生产路径 nullptr → 真实 HTTP）----
    using VocabSyncFn =
        std::function<std::string(const AppConfig&, const std::vector<std::string>&)>;
    /// 注入同步实现。**必须在构造实例之前设置**（构造即预热，否则预热线程会走真实
    /// HTTP）；进程级静态，仅单测使用。
    static void SetVocabSyncTestSeam(VocabSyncFn fn) { vocab_sync_fn_for_test_ = std::move(fn); }

private:
    inline static VocabSyncFn vocab_sync_fn_for_test_;

    /// 热词表同步的共享状态：后台线程与 RunWebSocket（锁外）通过它交换结果。
    struct VocabSyncState {
        mutable std::mutex mu;
        std::string vocab_id;  // 成功后写入
        bool succeeded = false;
        bool in_flight = false;
    };
    std::shared_ptr<VocabSyncState> vocab_sync_ = std::make_shared<VocabSyncState>();

private:
    enum class ConnectionState {
        kDisconnected,
        kConnecting,
        kReady,
    };

    enum class SessionState {
        kIdle,
        kStarting,   // WebSocket 已连接，等待服务端握手确认
        kStreaming,  // 可发送音频数据
        kFinishing,  // 已发送 end，等待最终结果
    };

    struct QueuedAudioChunk {
        ByteVector data;
        bool is_last = false;
    };

    // ---- WebSocket 生命周期 ----
    void RunWebSocket();
    /// 会话失败。返回 true 表示失败被转成了「换引擎重连」（Hy-ASR 握手确认之前失败，
    /// 音频还没发出去），调用方应接着开下一条连接而不是结束 worker。
    bool FailSession(const std::string& message);

    // ---- 帧发送 ----
    static bool SendTextFrame(HINTERNET websocket, std::string_view text);
    static bool SendBinaryFrame(HINTERNET websocket, std::span<const std::uint8_t> data);

    // ---- 结果分发 ----
    void HandleTextResponse(std::string_view json, HINTERNET websocket);
    /// 滚动会话中退役的旧连接（已发 end）的尾段消息：只收最后几句稳态文本与词段，
    /// 不下发中间结果；它的 final=1 只表示这条连接结束，不是整段结束。
    void HandleDrainingTextResponse(std::string_view json);
    /// 这条连接不再承载会话（被拒后放弃 / 滚动退役）时它读到断开或出错不算会话失败。
    bool HandleConnectionEnded(HINTERNET websocket);
    /// 当前连接可以发音频了：kStarting → kStreaming 并补发缓冲。
    void MarkConnectionReadyAndFlush();
    /// 整段识别结束（收到 final=1 或连接关闭兜底）时输出累积全文并重置会话。
    /// 受 final_emitted_ 守卫保护，本会话只触发一次 on_final；cancelled_ 时不触发。
    void EmitFinalText();

    // ---- 音频发送 ----
    enum class TransmitResult {
        kSent,     // 已发出（或已按 end 收尾）
        kDeferred, // 状态刚变（滚动/回退把会话打回 kStarting），这一块已放回缓冲
        kFailed,   // 发送失败，会话已按失败处理
    };
    void SendAudio(std::span<const std::uint8_t> data, bool is_last);
    void FlushQueuedAudioChunks();
    void FinishSessionIfNeeded();
    /// 按当前引擎发送一个音频块。返回 kDeferred 表示会话刚被打回 kStarting（滚动会话/
    /// 回退重连）：这一块没发，已由本函数放回缓冲（触发滚动的块在队首，其余在队尾），
    /// 调用方不必再处理。
    TransmitResult TransmitChunk(const ByteVector& data, bool is_last);
    /// TransmitChunk 的持锁版本（须持 mutex_，内部不放回缓冲）。滚动会话时把旧连接句柄写进
    /// *retire 并返回 kDeferred——调用方把当前块放回队首后，须在锁外 CompleteRollover(*retire)。
    TransmitResult TransmitChunkLocked(const ByteVector& data, bool is_last, HINTERNET* retire);
    /// Hy-ASR 上行：Opus 帧解码成 16k PCM，喂门控，按 40ms 一片发裸 PCM（须持 mutex_）。
    bool SendDecodedPcmLocked(const ByteVector& packet);
    /// 滚动会话：旧连接退役收尾，音频回缓冲，新连接由 RunWebSocket 的循环接着开。
    void RollOverSession(HINTERNET websocket);
    /// 须持 mutex_。reason 进日志（本地停顿 / 强制 / 服务端句边界）。返回 false 表示补发
    /// 零头失败、会话已按失败处理（没有滚）。
    bool BeginRolloverLocked(const char* reason);
    void CompleteRollover(HINTERNET old);
    void ForceCloseDrainedConnection(HINTERNET handle);

    // ---- Hy-ASR 引擎计划 ----
    bool UsesPcmUplink() const;
    bool UsesPcmUplinkLocked() const;
    /// 门控放行：通用引擎恒放行；Hy-ASR 要听到过人声。
    bool GateOpenLocked() const;
    std::string ActiveEngineLocked() const;
    /// Hy-ASR 在握手确认帧之前失败的回退：音频一个字节都还没发出去，换下一个引擎重来
    ///（音频仍在 queued_audio_chunks_ 里）。返回 false 表示不符合条件，调用方按普通失败处理。
    bool FallbackBeforeHandshakeConfirmed(const std::string& reason, bool server_rejection);
    /// 引擎被服务端拒绝且已回退：这次识别仍能出字，但用户得知道实际用的不是自己选的引擎。
    void NotifyEngineUnavailable(const std::string& reason);

    // ---- 延时回调（Hy-ASR 握手确认超时、滚动收尾宽限）----
    // detached 线程到点回调。state 与对象生命周期解耦：析构/ShutdownConnection 在 state->mu
    // 下置 cancelled，回调在同一把锁下检查后才执行——回调绝不会在对象销毁后触碰 this。
    // 回调执行期间持有 state->mu，所以回调里不能再动同一个 timer（CancelTimer 会重入死锁）。
    struct TimerState {
        std::mutex mu;
        bool cancelled = false;
    };
    void ArmTimer(std::shared_ptr<TimerState>& slot, int milliseconds,
                  std::function<void()> fire);
    static void CancelTimer(std::shared_ptr<TimerState>& slot);

    // ---- 工具 ----
    bool SendFrameOrFail(HINTERNET websocket, const ByteVector& frame,
                         WINHTTP_WEB_SOCKET_BUFFER_TYPE type,
                         const std::string& context);
    void SetLastStartError(std::string message);
    static std::string LastErrorText();

    AppConfig config_;
    std::atomic_bool cancelled_ = false;
    std::thread worker_;
    mutable std::recursive_mutex mutex_;
    std::vector<QueuedAudioChunk> queued_audio_chunks_;
    ConnectionState connection_state_ = ConnectionState::kDisconnected;
    SessionState session_state_ = SessionState::kIdle;
    std::string current_voice_id_;
    std::string latest_transcript_;
    std::string accumulated_final_text_;  // 累积各句 slice_type=2 稳态文本，整段结束(on_final)时输出
    bool final_emitted_ = false;          // 本会话是否已触发 on_final（防 final=1 与 close 兜底重复）
    std::set<std::string> emitted_definite_segment_keys_;
    AsrSessionOptions session_options_;
    HINTERNET websocket_ = nullptr;
    // 测试缝默认值：生产路径等价直调对应 WinHTTP 函数。
    WebSocketReceiveFn websocket_receive_ = &WinHttpWebSocketReceive;
    WebSocketCloseFn websocket_close_ = &WinHttpWebSocketClose;
    HandleCloseFn handle_close_ = &WinHttpCloseHandle;
    std::string last_start_error_;
    std::string pending_error_message_; // 延迟触发的错误消息（避免跨线程死锁）

    // ---- Hy-ASR（能力表与常量见 tencent_asr_engine.h）----
    /// 本会话依次尝试的引擎：配置引擎在前，Hy-ASR 被拒后轮到回退引擎。
    std::vector<std::string> engine_plan_;
    std::size_t engine_index_ = 0;
    std::unique_ptr<AudioOpusDecoder> opus_decoder_;
    TencentPcmSlicer pcm_slicer_;
    SpeechEnergyGate energy_gate_;
    /// 当前连接已上行的音频时长（滚动判据）。
    double sent_audio_seconds_ = 0;
    /// 当前连接的 word_list 时间轴相对整段的偏移（毫秒）：每滚动一次累加。
    int time_offset_ms_ = 0;
    /// 音频已到滚动线，等句间停顿（或稳态句结果）就滚动会话。
    bool rollover_pending_ = false;
    /// 门控未放行期间被拦下的稳态句数（只用于日志）。
    int gated_sentence_count_ = 0;
    bool decode_failure_logged_ = false;
    /// 滚动中已发 end 的旧连接（worker 继续读它的尾段，直到 final=1 / 断开 / 宽限超时）。
    HINTERNET draining_websocket_ = nullptr;
    int draining_time_offset_ms_ = 0;
    std::atomic_bool drain_done_{false};
    /// 被拒回退后放弃的那条连接：worker 读到它的任何消息都不再处理。
    bool connection_abandoned_ = false;
    /// worker 当前这条连接的句柄是否已被别处关闭（ShutdownConnection / 宽限定时器 / 回退）：
    /// 关过就不再关，避免 double close。
    bool connection_handle_closed_ = false;
    std::shared_ptr<TimerState> handshake_timer_;
    std::shared_ptr<TimerState> retire_timer_;
};

} // namespace voicestick
