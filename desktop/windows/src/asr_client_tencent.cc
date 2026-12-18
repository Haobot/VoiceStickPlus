#include "asr_client_tencent.h"

#include "cJSON.h"
#include "log.h"
#include "tencent_asr_vocab_client.h"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <optional>
#include <sstream>
#include <string>

namespace voicestick {

namespace {

// ---- WinHTTP 基础工具 ----

std::wstring Utf16FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        wide.data(), length);
    return wide;
}

bool StartsWithScheme(std::string_view text, std::string_view scheme) {
    return text.size() >= scheme.size() &&
           std::equal(scheme.begin(), scheme.end(), text.begin(), [](char lhs, char rhs) {
               return std::tolower(static_cast<unsigned char>(lhs)) ==
                      std::tolower(static_cast<unsigned char>(rhs));
           });
}

std::optional<std::wstring> WinHttpUrlFromWebSocketUrl(std::string_view websocket_url) {
    std::string http_url;
    if (StartsWithScheme(websocket_url, "wss://")) {
        http_url = "https://";
        http_url.append(websocket_url.substr(6));
    } else if (StartsWithScheme(websocket_url, "ws://")) {
        http_url = "http://";
        http_url.append(websocket_url.substr(5));
    } else {
        http_url = std::string(websocket_url);
    }
    auto wide = Utf16FromUtf8(http_url);
    if (wide.empty()) return std::nullopt;
    return wide;
}

constexpr int kResolveTimeoutMs = 5000;
constexpr int kConnectTimeoutMs = 5000;
constexpr int kSendTimeoutMs = 5000;
constexpr int kReceiveTimeoutMs = 15000;

void SetWinHttpTimeouts(HINTERNET handle) {
    if (!handle) return;
    WinHttpSetTimeouts(handle,
                       kResolveTimeoutMs,
                       kConnectTimeoutMs,
                       kSendTimeoutMs,
                       kReceiveTimeoutMs);
}

void CloseHandles(HINTERNET session, HINTERNET connect,
                  HINTERNET request, HINTERNET websocket) {
    if (websocket) WinHttpCloseHandle(websocket);
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
}

std::string QueryStatusCode(HINTERNET request) {
    DWORD status_code = 0;
    DWORD size = sizeof(status_code);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code,
                             &size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    return std::to_string(status_code);
}

// ---- JSON 工具 ----

std::unique_ptr<cJSON, decltype(&cJSON_Delete)> ParseJson(std::string_view text) {
    return {cJSON_ParseWithLength(text.data(), text.size()), cJSON_Delete};
}

std::optional<std::string> JsonString(const cJSON* obj, const char* key) {
    if (!obj) return std::nullopt;
    const auto* child = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!child || !cJSON_IsString(child)) return std::nullopt;
    return std::string(child->valuestring);
}

std::optional<int> JsonInt(const cJSON* obj, const char* key) {
    if (!obj) return std::nullopt;
    const auto* child = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!child || !cJSON_IsNumber(child)) return std::nullopt;
    return child->valueint;
}

// ---- 字符转义 ----

std::string JsonEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned char>(ch));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

} // namespace

AsrClientTencent::AsrClientTencent(AppConfig config) : config_(std::move(config)) {
    // B7 启动预热：构造点在锁外（UpdateConfig / 字幕周期创建），立即把热词表同步丢到
    // 后台线程，使首次 Start 时通常已就绪——首会话不再因同步未完成而缺失自动热词表。
    KickHotwordVocabSync(config_.asr_hotwords);
}

AsrClientTencent::~AsrClientTencent() {
    ShutdownConnection();
}

// ============================================================
// 热词表同步（B7）
// ============================================================

void AsrClientTencent::KickHotwordVocabSync(const std::vector<std::string>& hotwords) {
    if (!config_.tencent_hotword_id.empty()) return;  // 用户自管 VocabId，不自动同步
    if (hotwords.empty()) return;
    {
        std::lock_guard lock(vocab_sync_->mu);
        // 幂等：已在飞不重复起；已成功不再重跑（词表变更由 UpdateConfig 重建客户端覆盖）。
        if (vocab_sync_->in_flight || vocab_sync_->succeeded) return;
        vocab_sync_->in_flight = true;
    }
    // 全部按值捕获：线程不持有 this，客户端被 UpdateConfig 重建 / 字幕周期销毁时
    // 后台同步仍能安全收尾，也无需在析构里 join（避免销毁路径再引入网络阻塞）。
    auto state = vocab_sync_;
    auto sync_fn = vocab_sync_fn_for_test_;  // 测试缝快照（生产为 nullptr → 真实 HTTP）
    AppConfig config = config_;
    std::vector<std::string> words = hotwords;
    std::thread([state, sync_fn, config = std::move(config), words = std::move(words)]() {
        std::string id;
        if (sync_fn) {
            id = sync_fn(config, words);
        } else {
            TencentAsrVocabClient client(config);
            id = client.SyncHotwords(words);
        }
        {
            std::lock_guard lock(state->mu);
            state->in_flight = false;
            if (!id.empty()) {
                state->vocab_id = id;
                state->succeeded = true;
            }
        }
        // 词表同步成败必须可见：失败时热词（用户词 + 标点名）整批失效，
        // 此前成功/失败都无日志、静默失联没法排障（2026-12-18 乘号漂移排查）。
        Log("TASR", id.empty()
                        ? "hotword vocab sync FAILED; hotwords inactive this run"
                        : "hotword vocab synced, words=" + std::to_string(words.size()));
    }).detach();
}

std::string AsrClientTencent::CachedVocabId() const {
    std::lock_guard lock(vocab_sync_->mu);
    return vocab_sync_->vocab_id;
}

void AsrClientTencent::SetWinHttpTestSeams(WebSocketReceiveFn receive, WebSocketCloseFn ws_close,
                                           HandleCloseFn close) {
    websocket_receive_ = receive;
    websocket_close_ = ws_close;
    handle_close_ = close;
}

void AsrClientTencent::SetWebSocketHandleForTest(HINTERNET handle) {
    std::lock_guard lock(mutex_);
    websocket_ = handle;
}

// ============================================================
// 公开接口
// ============================================================

bool AsrClientTencent::Start(AsrSessionOptions options) {
    LogApp("TencentAsr::Start called appid=" + config_.ActiveTencentAppid() + " secret_id=" + config_.ActiveTencentSecretId().substr(0, 8) + "...");
    SetLastStartError({});
    if (config_.ActiveTencentSecretId().empty() || config_.ActiveTencentSecretKey().empty()) {
        SetLastStartError("缺少腾讯云 SecretId/SecretKey");
        return false;
    }
    if (config_.ActiveTencentAppid().empty()) {
        SetLastStartError("缺少腾讯云 AppId");
        return false;
    }
    session_options_ = std::move(options);
    if (session_options_.hotwords.empty()) {
        session_options_.hotwords = config_.asr_hotwords;
    }
    emitted_definite_segment_keys_.clear();
    latest_transcript_.clear();

    // B7：热词表同步已移出本路径——Start 常在调用方持 audio_mutex_ 时执行，早先在这里
    // 内联 HTTP 会把状态机/按键/音频帧冻结至超时（最长 ~80s）。此处只做幂等触发：
    // 尚未成功且未在飞才起后台线程；本次会话若未就绪则不带自动热词表，完成后下次生效。
    KickHotwordVocabSync(session_options_.hotwords);

    {
        std::lock_guard lock(mutex_);
        if (session_state_ != SessionState::kIdle) {
            last_start_error_ = "ASR 会话已在进行中";
            return false;
        }
    }

    // 先彻底关闭可能存在的旧 worker 会话，避免它把我们刚设的 voice_id/state 清掉。
    ShutdownConnection();

    // 本会话依次尝试的引擎（Hy-ASR 冷却期内直接跳过）与 Hy-ASR 上行要用的 Opus 解码器。
    std::vector<std::string> engine_plan =
        EffectiveTencentAsrEnginePlan(config_.tencent_engine_model_type);
    std::unique_ptr<AudioOpusDecoder> opus_decoder;
    for (const auto& engine : engine_plan) {
        if (TencentAsrRequiresPcm(engine)) {
            opus_decoder = std::make_unique<AudioOpusDecoder>(16000, 1);
            break;
        }
    }

    {
        std::lock_guard lock(mutex_);
        current_voice_id_ = GenerateVoiceId();
        queued_audio_chunks_.clear();
        latest_transcript_.clear();
        accumulated_final_text_.clear();
        emitted_definite_segment_keys_.clear();
        final_emitted_ = false;
        session_state_ = SessionState::kStarting;
        connection_state_ = ConnectionState::kConnecting;
        cancelled_ = false;
        engine_plan_ = std::move(engine_plan);
        engine_index_ = 0;
        opus_decoder_ = std::move(opus_decoder);
        pcm_slicer_ = TencentPcmSlicer();
        energy_gate_.Reset();
        sent_audio_seconds_ = 0;
        time_offset_ms_ = 0;
        rollover_pending_ = false;
        gated_sentence_count_ = 0;
        decode_failure_logged_ = false;
    }

    worker_ = std::thread([this] { RunWebSocket(); });
    return true;
}

void AsrClientTencent::SendOggOpusChunk(std::span<const std::uint8_t> data, bool is_last) {
    SendAudio(data, is_last);
}

void AsrClientTencent::Cancel() {
    std::lock_guard lock(mutex_);
    queued_audio_chunks_.clear();
    latest_transcript_.clear();
    emitted_definite_segment_keys_.clear();
    if (session_state_ == SessionState::kStarting ||
        session_state_ == SessionState::kStreaming ||
        session_state_ == SessionState::kFinishing) {
        if (websocket_) {
            auto end_msg = MakeEndMessage();
            SendTextFrame(websocket_, end_msg);
        }
    }
    current_voice_id_.clear();
    session_state_ = SessionState::kIdle;
}

std::string AsrClientTencent::LastStartError() const {
    std::lock_guard lock(mutex_);
    return last_start_error_;
}

// ============================================================
// URL 签名
// ============================================================

std::string AsrClientTencent::HmacSha1(std::string_view key, std::string_view message) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash_handle = nullptr;
    std::string result;

    // 打开 SHA1 算法提供者，指定 HMAC 模式
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return {};
    }

    // 通过 pbSecret 参数传入密钥，创建 HMAC 哈希对象
    auto key_bytes = const_cast<PUCHAR>(reinterpret_cast<const std::uint8_t*>(key.data()));
    if (BCryptCreateHash(alg, &hash_handle, nullptr, 0,
                         key_bytes, static_cast<ULONG>(key.size()), 0) != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    // 传入消息数据
    auto msg_bytes = const_cast<PUCHAR>(reinterpret_cast<const std::uint8_t*>(message.data()));
    if (BCryptHashData(hash_handle, msg_bytes, static_cast<ULONG>(message.size()), 0) != 0) {
        BCryptDestroyHash(hash_handle);
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    // 获取 HMAC 结果长度
    DWORD hash_size = 0;
    DWORD cb_data = 0;
    BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_size),
                      sizeof(hash_size), &cb_data, 0);

    // 获取 HMAC 结果
    std::vector<std::uint8_t> hash(hash_size);
    if (BCryptFinishHash(hash_handle, hash.data(), static_cast<ULONG>(hash.size()), 0) == 0) {
        result = std::string(reinterpret_cast<const char*>(hash.data()), hash.size());
    }

    BCryptDestroyHash(hash_handle);
    BCryptCloseAlgorithmProvider(alg, 0);
    return result;
}

std::string AsrClientTencent::Base64Encode(std::span<const std::uint8_t> data) {
    // Base64 编码表
    static const char kBase64Table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);

    for (std::size_t i = 0; i < data.size(); i += 3) {
        std::uint32_t n = static_cast<std::uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) n |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        if (i + 2 < data.size()) n |= static_cast<std::uint32_t>(data[i + 2]);

        out.push_back(kBase64Table[(n >> 18) & 0x3F]);
        out.push_back(kBase64Table[(n >> 12) & 0x3F]);
        out.push_back((i + 1 < data.size()) ? kBase64Table[(n >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < data.size()) ? kBase64Table[n & 0x3F] : '=');
    }
    return out;
}

std::string AsrClientTencent::UrlEncode(std::string_view value) {
    std::string out;
    out.reserve(value.size() * 3);
    for (char ch : value) {
        if (std::isalnum(static_cast<unsigned char>(ch)) ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back(ch);
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned char>(ch));
            out += buf;
        }
    }
    return out;
}

std::string AsrClientTencent::UrlWithoutQuery(std::string_view url) {
    const auto cut = url.find_first_of("?#");
    return std::string(url.substr(0, cut));
}

std::string AsrClientTencent::BuildSignedUrl(const AppConfig& config,
                                              std::string_view voice_id,
                                              std::string_view engine) {
    // 收集签名参数（除 signature 外）
    struct Param { std::string key; std::string value; };
    std::vector<Param> params;

    auto now = std::chrono::system_clock::now();
    auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();
    auto expired = timestamp + 86400; // 24 小时后过期

    params.push_back({"secretid", config.ActiveTencentSecretId()});
    params.push_back({"timestamp", std::to_string(timestamp)});
    params.push_back({"expired", std::to_string(expired)});

    // nonce: 随机整数
    std::array<std::uint8_t, 4> nonce_bytes{};
    BCryptGenRandom(nullptr, nonce_bytes.data(), static_cast<ULONG>(nonce_bytes.size()),
                    BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    std::uint32_t nonce = (static_cast<std::uint32_t>(nonce_bytes[0]) << 24) |
                          (static_cast<std::uint32_t>(nonce_bytes[1]) << 16) |
                          (static_cast<std::uint32_t>(nonce_bytes[2]) << 8) |
                          static_cast<std::uint32_t>(nonce_bytes[3]);
    params.push_back({"nonce", std::to_string(nonce)});

    // 引擎与上行格式成对（见 tencent_asr_engine.h）：Hy-ASR 只收 PCM，其余直传 Opus。
    // 引擎名归一化（服务端拒收小写 hy-asr），与 voice_format 的判定同源。
    params.push_back({"engine_model_type", NormalizeTencentAsrEngine(engine)});
    params.push_back({"voice_format", std::string(TencentAsrVoiceFormat(engine))});
    params.push_back({"needvad", "1"});
    params.push_back({"voice_id", std::string(voice_id)});

    // 热词表 ID
    if (!config.tencent_hotword_id.empty()) {
        params.push_back({"hotword_id", config.tencent_hotword_id});
    }

    // 按 key 字典序排序
    std::sort(params.begin(), params.end(),
              [](const Param& a, const Param& b) { return a.key < b.key; });

    // 拼接签名原文：asr.cloud.tencent.com/asr/v2/<appid>?<sorted_query_params>
    // 注意：不包含 wss:// 协议头。
    std::ostringstream sign_str;
    sign_str << "asr.cloud.tencent.com/asr/v2/" << config.ActiveTencentAppid() << "?";
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) sign_str << "&";
        sign_str << params[i].key << "=" << params[i].value;
    }

    // HMAC-SHA1 → Base64 → URL Encode
    auto hmac_result = HmacSha1(config.ActiveTencentSecretKey(), sign_str.str());
    auto hmac_bytes = std::span(reinterpret_cast<const std::uint8_t*>(hmac_result.data()),
                                 hmac_result.size());
    auto signature = UrlEncode(Base64Encode(hmac_bytes));
    // C8：sign_str 含 secretid、signature 可直接当签名 URL 用，都不入日志。
    // 构建完整 URL
    std::ostringstream url;
    url << "wss://asr.cloud.tencent.com/asr/v2/" << config.ActiveTencentAppid() << "?";
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) url << "&";
        url << params[i].key << "=" << params[i].value;
    }
    url << "&signature=" << signature;

    return url.str();
}

std::string AsrClientTencent::GenerateVoiceId() {
    std::array<std::uint8_t, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        static std::atomic_uint counter = 0;
        const auto value = ++counter;
        char fallback[37]{};
        snprintf(fallback, sizeof(fallback), "vs-tencent-%08x", value);
        return fallback;
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    char out[37]{};
    snprintf(out, sizeof(out),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             bytes[0], bytes[1], bytes[2], bytes[3],
             bytes[4], bytes[5], bytes[6], bytes[7],
             bytes[8], bytes[9], bytes[10], bytes[11],
             bytes[12], bytes[13], bytes[14], bytes[15]);
    return out;
}

// ============================================================
// 协议消息构造
// ============================================================

std::string AsrClientTencent::MakeEndMessage() {
    // 腾讯云实时 ASR 结束消息固定为 {"type":"end"}（小写，不带 voice_id）。
    return R"({"type":"end"})";
}

// ============================================================
// WebSocket 帧发送
// ============================================================

bool AsrClientTencent::SendTextFrame(HINTERNET websocket, std::string_view text) {
    return WinHttpWebSocketSend(websocket,
                                WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                const_cast<char*>(text.data()),
                                static_cast<DWORD>(text.size())) == ERROR_SUCCESS;
}

bool AsrClientTencent::SendBinaryFrame(HINTERNET websocket, std::span<const std::uint8_t> data) {
    return WinHttpWebSocketSend(websocket,
                                WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                const_cast<std::uint8_t*>(data.data()),
                                static_cast<DWORD>(data.size())) == ERROR_SUCCESS;
}

// ============================================================
// 结果解析
// ============================================================

void AsrClientTencent::HandleTextResponse(std::string_view json, HINTERNET websocket) {
    Log("TASR", "received: " + std::string(json).substr(0, 200));
    auto root = ParseJson(json);
    if (!root) return;

    // 这条连接还承载会话吗：被拒后放弃的连接不再处理；滚动退役的旧连接只收尾句。
    bool draining = false;
    {
        std::lock_guard lock(mutex_);
        if (connection_abandoned_) return;
        draining = (draining_websocket_ == websocket);
    }
    if (draining) {
        HandleDrainingTextResponse(json);
        return;
    }

    int code = JsonInt(root.get(), "code").value_or(-1);
    if (code != 0) {
        auto msg = ExtractErrorMessage(json);
        if (msg.empty()) {
            msg = "腾讯云 ASR 错误 (code=" + std::to_string(code) + ")";
        }
        // Hy-ASR 在握手确认帧之前被拒：不算识别失败，换通用引擎重来（冷却期内不再试）。
        if (FallbackBeforeHandshakeConfirmed("code=" + std::to_string(code) + " " + msg,
                                             /*server_rejection=*/true)) {
            return;
        }
        // 某些错误码可以恢复（如资源包耗尽），通过 on_upgrade_url 通知
        if (code == 4004 || code == 4005) {
            std::string upgrade_url;
            if (on_upgrade_url) {
                on_upgrade_url("https://console.cloud.tencent.com/asr", msg);
            }
        }
        FailSession(msg);
        return;
    }

    // 整段识别结束信号：顶层 final=1（无 result 字段）。
    // 腾讯云实时 ASR 在音频流全部识别完成后返回 {"code":0,...,"final":1} 并断开连接。
    // 这才是整段最终结果，触发 on_final 输出累积全文。
    if (JsonInt(root.get(), "final").value_or(0) == 1) {
        Log("TASR", "received final=1, emitting accumulated final text");
        EmitFinalText();
        return;
    }

    // 识别结果（优先检查 result 字段，因为消息可能同时包含 message_id 和 result）
    const auto* result_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "result");
    if (result_obj) {
        int slice_type = JsonInt(result_obj, "slice_type").value_or(-1);
        auto voice_text = JsonString(result_obj, "voice_text_str");

        if (slice_type == 0 || slice_type == 1) {
            // 中间结果（非稳态）
            std::vector<AsrSegment> segments;
            bool emit_partial = false;
            {
                std::lock_guard lock(mutex_);
                // Hy-ASR 且整段还没听到人声时不下发：多半是幻听，真开口后服务端的后续
                // 中间结果自带全文，不会丢字。
                if (GateOpenLocked()) {
                    if (voice_text.has_value() && !voice_text->empty()) {
                        latest_transcript_ = *voice_text;
                        emit_partial = true;
                    }
                    segments = ExtractWordListSegments(json, &emitted_definite_segment_keys_,
                                                       time_offset_ms_);
                }
            }
            if (emit_partial && on_partial && voice_text.has_value()) {
                on_partial(*voice_text);
            }
            for (const auto& seg : segments) {
                if (on_segment) on_segment(seg);
            }
        } else if (slice_type == 2) {
            // 单句稳态结果（VAD 切句，index 逐句递增）。
            // 注意：slice_type=2 是“一句话”的稳态结束，不是整段录音结束。
            // 整段结束由顶层 final=1 标识。此处仅累积该句文本，不触发 on_final、
            // 不重置会话——保持 kStreaming 以便继续接收后续句子与 button_up 的 end。
            std::vector<AsrSegment> segments;
            bool should_roll_over = false;
            {
                std::lock_guard lock(mutex_);
                // Hy-ASR 且整段还没听到人声：这句多半是幻听，不累积（之后开口了也不找回）。
                if (GateOpenLocked()) {
                    const std::string sentence =
                        (voice_text.has_value() && !voice_text->empty()) ? *voice_text
                                                                        : latest_transcript_;
                    accumulated_final_text_ = AccumulateSentence(accumulated_final_text_, sentence);
                    segments = ExtractWordListSegments(json, &emitted_definite_segment_keys_,
                                                       time_offset_ms_);
                    should_roll_over = rollover_pending_ &&
                                       session_state_ == SessionState::kStreaming;
                } else {
                    ++gated_sentence_count_;
                }
                // 当前句已稳态，清空中间结果缓冲，准备下一句；会话状态与累积文本保留。
                latest_transcript_.clear();
            }
            for (const auto& seg : segments) {
                if (on_segment) on_segment(seg);
            }
            // 音频已到滚动线：稳态句结果就是句边界，在这里切（本地没判出句间停顿时的兜底）。
            if (should_roll_over) RollOverSession(websocket);
        }
        return;
    }

    // 握手确认或控制消息确认（无 result 字段）：
    // 腾讯云实时 ASR 握手成功后会返回 {"code":0,"message":"success","voice_id":"..."}，
    // 收到该消息后从 kStarting 进入 kStreaming 并刷新缓冲的音频。通用引擎连上即发，
    // 这里是空操作；Hy-ASR 到此才开始发音频。
    CancelTimer(handshake_timer_);
    MarkConnectionReadyAndFlush();
}

void AsrClientTencent::HandleDrainingTextResponse(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return;
    if (JsonInt(root.get(), "code").value_or(-1) != 0 ||
        JsonInt(root.get(), "final").value_or(0) == 1) {
        // 这条连接结束了；它的 final=1 只表示这条连接结束，不是整段结束。
        drain_done_ = true;
        return;
    }
    std::vector<AsrSegment> segments;
    {
        std::lock_guard lock(mutex_);
        const auto* result_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "result");
        if (!result_obj) return;
        if (JsonInt(result_obj, "slice_type").value_or(-1) == 2 && GateOpenLocked()) {
            auto sentence = JsonString(result_obj, "voice_text_str");
            if (sentence.has_value() && !sentence->empty()) {
                accumulated_final_text_ = AccumulateSentence(accumulated_final_text_, *sentence);
            }
        }
        segments = ExtractWordListSegments(json, &emitted_definite_segment_keys_,
                                           draining_time_offset_ms_);
    }
    for (const auto& seg : segments) {
        if (on_segment) on_segment(seg);
    }
}

bool AsrClientTencent::HandleConnectionEnded(HINTERNET websocket) {
    std::lock_guard lock(mutex_);
    if (connection_abandoned_) {
        Log("TASR", "abandoned connection closed");
        return true;
    }
    if (draining_websocket_ == websocket) {
        Log("TASR", "retired connection closed after rollover");
        return true;
    }
    return false;
}

void AsrClientTencent::MarkConnectionReadyAndFlush() {
    bool should_flush = false;
    {
        std::lock_guard lock(mutex_);
        if (session_state_ == SessionState::kStarting) {
            session_state_ = SessionState::kStreaming;
            should_flush = true;
        }
    }
    if (should_flush) {
        Log("TASR", "handshake confirmed, flushing queued audio");
        FlushQueuedAudioChunks();
    } else {
        Log("TASR", "connection already streaming; nothing to flush");
    }
}

void AsrClientTencent::EmitFinalText() {
    std::string text;
    {
        std::lock_guard lock(mutex_);
        // 主动取消不 paste；本会话已触发过则不重复。
        if (cancelled_.load() || final_emitted_) return;
        final_emitted_ = true;
        text = accumulated_final_text_;
        if (text.empty()) text = latest_transcript_;  // 兜底：仅有中间结果未稳态
        // Hy-ASR 且门控判「没人说话」：最终文本置空（压幻听），照常触发 on_final 让会话收尾。
        if (UsesPcmUplinkLocked() && !energy_gate_.HasSpeech()) {
            if (!text.empty() || gated_sentence_count_ > 0) {
                Log("TASR", "gate suppressed output: sentences=" +
                                std::to_string(gated_sentence_count_) +
                                " text_len=" + std::to_string(text.size()) +
                                " max_frame_dbfs=" + std::to_string(energy_gate_.MaxFrameDbfs()) +
                                " active_ms=" +
                                std::to_string(static_cast<int>(energy_gate_.ActiveMilliseconds())));
            }
            text.clear();
        }
        rollover_pending_ = false;
        accumulated_final_text_.clear();
        latest_transcript_.clear();
        current_voice_id_.clear();
        queued_audio_chunks_.clear();
        emitted_definite_segment_keys_.clear();
        session_state_ = SessionState::kIdle;
    }
    if (on_final) on_final(text);
}

std::string AsrClientTencent::ExtractVoiceText(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return {};
    const auto* result = cJSON_GetObjectItemCaseSensitive(root.get(), "result");
    if (!result) return {};
    return JsonString(result, "voice_text_str").value_or("");
}

int AsrClientTencent::ExtractSliceType(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return -1;
    const auto* result = cJSON_GetObjectItemCaseSensitive(root.get(), "result");
    if (!result) return -1;
    return JsonInt(result, "slice_type").value_or(-1);
}

int AsrClientTencent::ExtractFinalFlag(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return 0;
    // final 是顶层字段（与 code/message/voice_id 同级），返回 1 表示整段音频识别结束。
    return JsonInt(root.get(), "final").value_or(0);
}

std::string AsrClientTencent::AccumulateSentence(std::string_view current,
                                                 std::string_view sentence) {
    if (sentence.empty()) return std::string(current);
    if (current.empty()) return std::string(sentence);
    return std::string(current) + std::string(sentence);
}

int AsrClientTencent::ExtractErrorCode(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return -1;
    return JsonInt(root.get(), "code").value_or(-1);
}

std::string AsrClientTencent::ExtractErrorMessage(std::string_view json) {
    auto root = ParseJson(json);
    if (!root) return {};
    return JsonString(root.get(), "message").value_or("");
}

std::vector<AsrSegment> AsrClientTencent::ExtractWordListSegments(
    std::string_view json,
    std::set<std::string>* emitted_keys,
    int time_offset_ms) {
    std::vector<AsrSegment> segments;
    auto root = ParseJson(json);
    if (!root) return segments;

    const auto* result = cJSON_GetObjectItemCaseSensitive(root.get(), "result");
    if (!result) return segments;

    const auto* word_list = cJSON_GetObjectItemCaseSensitive(result, "word_list");
    if (!word_list || !cJSON_IsArray(word_list)) return segments;

    // 聚合所有稳态词 (stable_flag == 1)
    std::string accumulated_text;
    int segment_start = -1;
    int segment_end = -1;

    const auto* array = word_list;
    for (int i = 0; i < cJSON_GetArraySize(array); ++i) {
        const auto* word_obj = cJSON_GetArrayItem(array, i);
        if (!word_obj) continue;

        auto word = JsonString(word_obj, "word");
        auto start_ms = JsonInt(word_obj, "start_time");
        auto end_ms = JsonInt(word_obj, "end_time");
        auto stable = JsonInt(word_obj, "stable_flag");

        if (!word.has_value()) continue;

        bool is_stable = stable.value_or(0) == 1;
        int start = start_ms.value_or(0) + time_offset_ms;
        int end = end_ms.value_or(0) + time_offset_ms;

        if (is_stable && !word->empty()) {
            accumulated_text += *word;
            if (segment_start < 0) segment_start = start;
            segment_end = end;
        }
    }

    if (!accumulated_text.empty()) {
        AsrSegment seg;
        seg.text = accumulated_text;
        seg.definite = true;
        seg.start_time = segment_start >= 0 ? std::optional<int>(segment_start) : std::nullopt;
        seg.end_time = segment_end >= 0 ? std::optional<int>(segment_end) : std::nullopt;

        auto key = SegmentKey(seg.start_time.value_or(-1),
                              seg.end_time.value_or(-1), seg.text);
        if (!emitted_keys || !emitted_keys->contains(key)) {
            if (emitted_keys) emitted_keys->insert(std::move(key));
            segments.push_back(std::move(seg));
        }
    }

    return segments;
}

std::string AsrClientTencent::SegmentKey(int start_ms, int end_ms, std::string_view text) {
    return std::to_string(start_ms) + ":" + std::to_string(end_ms) + ":" + std::string(text);
}

// ============================================================
// WebSocket 主循环
// ============================================================

void AsrClientTencent::RunWebSocket() {
    // RAII scope guard：无论 RunWebSocket 从哪个 return 退出（包括
    // FailSession 触发的提前返回），都会在析构时触发延迟的 on_error 回调。
    // 这避免了在 worker 线程内同步调用 on_error 导致与主线程的死锁。
    struct FirePendingError {
        AsrClientTencent* self;
        ~FirePendingError() {
            if (!self) return;
            std::string msg;
            {
                std::lock_guard lock(self->mutex_);
                msg = std::move(self->pending_error_message_);
                self->pending_error_message_.clear();
            }
            if (!msg.empty() && self->on_error) {
                Log("TASR", "firing pending error: " + msg);
                self->on_error(msg);
            }
        }
    } fire_guard{this};

    // 一个会话可以依次开多条连接：首轮连接、Hy-ASR 握手被拒后的回退重连、滚动会话的新连接。
    // 每轮开一条；ReceiveLoop 退出后会话仍在 kStarting（音频还在缓冲里）就接着开下一条。
    for (;;) {
    if (cancelled_.load()) return;  // 上一条连接收尾期间被 Cancel/Shutdown
    // 热词表 ID：优先使用配置的 VocabId，否则用后台同步已完成的结果（B7：Start 不再
    // 内联同步，未就绪时本会话不带自动热词表，由构造预热/后续 Start 补上）。
    std::string hotword_id = config_.tencent_hotword_id;
    if (hotword_id.empty()) {
        hotword_id = CachedVocabId();
    }

    // 复制本次连接的 voice_id 与引擎（在锁外使用）
    std::string voice_id;
    std::string engine;
    {
        std::lock_guard lock(mutex_);
        voice_id = current_voice_id_;
        engine = ActiveEngineLocked();
        connection_abandoned_ = false;
        drain_done_ = false;
        connection_handle_closed_ = false;
    }

    // 临时修改 hotword_id 用于本次签名（不修改 config_，因为在锁外）
    AppConfig signed_config = config_;
    if (!hotword_id.empty()) {
        signed_config.tencent_hotword_id = hotword_id;
    }
    auto signed_url = BuildSignedUrl(signed_config, voice_id, engine);
    // C8：只记 scheme/host/path——签名串在 query 里，截前 150 字符照样会带出片段。
    Log("TASR", "connecting to: " + UrlWithoutQuery(signed_url) + ", engine=" + engine +
                ", voice_format=" + std::string(TencentAsrVoiceFormat(engine)));

    URL_COMPONENTSW components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);

    const auto url_wide = WinHttpUrlFromWebSocketUrl(signed_url);
    if (!url_wide.has_value() || !WinHttpCrackUrl(url_wide->c_str(), 0, 0, &components)) {
        // 连接阶段的失败经 FailSession 可能被转成「换引擎重连」（返回 true）：接着开下一条。
        if (FailSession("无效的腾讯云 ASR URL")) continue;
        return;
    }

    HINTERNET session = WinHttpOpen(L"VoiceStick/Windows", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        if (FailSession("腾讯云 ASR 网络初始化失败: " + LastErrorText())) continue;
        return;
    }
    SetWinHttpTimeouts(session);

    std::wstring host(components.lpszHostName, components.dwHostNameLength);
    HINTERNET connect = WinHttpConnect(session, host.c_str(), components.nPort, 0);
    if (!connect) {
        CloseHandles(session, nullptr, nullptr, nullptr);
        if (FailSession("腾讯云 ASR 连接失败: " + LastErrorText())) continue;
        return;
    }

    const DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    std::wstring path_and_query;
    if (components.lpszUrlPath && components.dwUrlPathLength > 0) {
        path_and_query.assign(components.lpszUrlPath, components.dwUrlPathLength);
    }
    if (components.lpszExtraInfo && components.dwExtraInfoLength > 0) {
        path_and_query.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }
    if (path_and_query.empty()) path_and_query = L"/";

    // WebSocket 握手：偶发网络抖动或休眠唤醒后 WinHTTP 栈未就绪时，WinHttpSendRequest 可能
    // 瞬时失败（GetLastError()=0，已观测到第二次尝试成功）。session/connect 句柄复用，
    // 仅重建 request 重试，避免用户感知到"握手失败"。
    constexpr int kHandshakeMaxAttempts = 3;
    constexpr int kHandshakeRetryDelayMs = 500;
    HINTERNET request = nullptr;
    DWORD last_err = 0;
    for (int attempt = 1; attempt <= kHandshakeMaxAttempts; ++attempt) {
        request = WinHttpOpenRequest(connect, L"GET", path_and_query.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!request) {
            last_err = GetLastError();
            CloseHandles(session, connect, nullptr, nullptr);
            if (FailSession("腾讯云 ASR 请求创建失败: " + std::to_string(last_err))) continue;
            return;
        }
        SetWinHttpTimeouts(request);
        if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
            last_err = GetLastError();
            WinHttpCloseHandle(request);
            CloseHandles(session, connect, nullptr, nullptr);
            if (FailSession("腾讯云 ASR WebSocket 升级准备失败: " + std::to_string(last_err))) {
                continue;
            }
            return;
        }
        Log("TASR", "sending WebSocket handshake request (attempt " +
                     std::to_string(attempt) + "/" + std::to_string(kHandshakeMaxAttempts) + ")");
        if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            break;  // 握手成功
        }
        // 失败：在 CloseHandle 前取错误码（CloseHandle 会覆盖 GetLastError），重建 request 重试
        last_err = GetLastError();
        WinHttpCloseHandle(request);
        request = nullptr;
        if (attempt < kHandshakeMaxAttempts) {
            Log("TASR", "WebSocket handshake attempt " + std::to_string(attempt) +
                         " failed (err=" + std::to_string(last_err) + "); retrying in " +
                         std::to_string(kHandshakeRetryDelayMs) + "ms");
            Sleep(kHandshakeRetryDelayMs);
        }
    }
    if (!request) {
        CloseHandles(session, connect, nullptr, nullptr);
        if (FailSession("腾讯云 ASR WebSocket 握手失败: " + std::to_string(last_err))) continue;
        return;
    }
    const auto handshake_status = QueryStatusCode(request);
    Log("TASR", "WebSocket handshake response received, HTTP status=" + handshake_status);

    HINTERNET websocket = WinHttpWebSocketCompleteUpgrade(request, 0);
    if (!websocket) {
        const auto status_code = QueryStatusCode(request);
        CloseHandles(session, connect, request, nullptr);
        if (FailSession(status_code.empty()
                            ? "腾讯云 ASR WebSocket 升级失败: " + LastErrorText()
                            : "腾讯云 ASR WebSocket 升级失败: HTTP " + status_code)) {
            continue;
        }
        return;
    }
    SetWinHttpTimeouts(websocket);
    WinHttpCloseHandle(request);
    request = nullptr;

    {
        std::lock_guard lock(mutex_);
        websocket_ = websocket;
        connection_state_ = ConnectionState::kReady;
        // 腾讯云实时 ASR 官方文档：握手成功后客户端直接上传音频数据。
        // 不等待服务端握手确认文本帧，避免服务端不发送确认时无限阻塞。
        // 例外：Hy-ASR 等到确认帧再发（见类注释）——确认之前被拒可以无损回退。
        if (session_state_ == SessionState::kStarting && !UsesPcmUplinkLocked()) {
            session_state_ = SessionState::kStreaming;
        }
    }

    if (UsesPcmUplink()) {
        Log("TASR", "WebSocket connected, voice_id=" + voice_id + ", engine=" + engine +
                    ", waiting for handshake ack");
        ArmTimer(handshake_timer_, kTencentAsrHandshakeTimeoutMilliseconds, [this] {
            Log("TASR", "handshake ack timeout; sending queued audio anyway");
            MarkConnectionReadyAndFlush();
        });
    } else {
        Log("TASR", "WebSocket connected, voice_id=" + voice_id + ", flushing queued audio");
        FlushQueuedAudioChunks();
    }

    ReceiveLoop(websocket);

    // 滚动退役的旧连接：它的结束不代表会话结束，不走「断开兜底出字」。
    bool retired = false;
    {
        std::lock_guard lock(mutex_);
        retired = (draining_websocket_ == websocket);
    }

    // 连接关闭兜底：正常流程服务端先发 final=1 再断开（EmitFinalText 已触发 on_final）。
    // 若服务端异常只断开未发 final=1，且本会话已发 end（kFinishing）并有累积文本，
    // 则补触发一次 on_final，避免 button_up 后丢文本。主动取消（cancelled_）不补。
    if (!cancelled_.load() && !retired) {
        bool need_fallback = false;
        {
            std::lock_guard lock(mutex_);
            need_fallback = !final_emitted_ &&
                            session_state_ == SessionState::kFinishing &&
                            !accumulated_final_text_.empty();
        }
        if (need_fallback) {
            Log("TASR", "connection closed without final=1, emitting accumulated text as fallback");
            EmitFinalText();
        }
    }

    // websocket 句柄所有权判断：ShutdownConnection 强制关闭、宽限定时器或回退已关过句柄时
    // connection_handle_closed_ 为真，此处不再关，避免 double close。
    HINTERNET websocket_to_close = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (!connection_handle_closed_) {
            websocket_to_close = websocket;
            connection_handle_closed_ = true;
        }
        if (websocket_ == websocket) websocket_ = nullptr;
        if (draining_websocket_ == websocket) draining_websocket_ = nullptr;
        connection_state_ = ConnectionState::kDisconnected;
    }
    if (websocket_to_close) handle_close_(websocket_to_close);
    CloseHandles(session, connect, request, nullptr);

    // 会话还在等下一条连接（Hy-ASR 被拒后回退重连 / 滚动会话）：音频在缓冲里，接着开。
    bool open_next = false;
    {
        std::lock_guard lock(mutex_);
        open_next = !cancelled_.load() && session_state_ == SessionState::kStarting;
        if (open_next) current_voice_id_ = GenerateVoiceId();
    }
    if (!open_next) return;
    Log("TASR", "opening next connection (fallback or rollover)");
    }
}

void AsrClientTencent::ReceiveLoop(HINTERNET websocket) {
    // 接收循环
    int receive_timeouts = 0;
    while (!cancelled_) {
        std::array<std::uint8_t, 64 * 1024> buffer{};
        DWORD bytes_read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        const DWORD result = websocket_receive_(websocket, buffer.data(),
                                                static_cast<DWORD>(buffer.size()),
                                                &bytes_read, &type);
        if (result == ERROR_WINHTTP_TIMEOUT) {
            ++receive_timeouts;
            Log("TASR", "websocket receive timeout #" + std::to_string(receive_timeouts));
            continue;
        }
        if (result != ERROR_SUCCESS) {
            if (cancelled_.load()) break;
            // 不再承载会话的连接（被拒后放弃 / 滚动退役）断开不算会话失败。
            if (HandleConnectionEnded(websocket)) break;
            FailSession("腾讯云 ASR WebSocket 接收失败: " + std::to_string(result));
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            if (cancelled_.load()) break;
            if (HandleConnectionEnded(websocket)) break;
            Log("TASR", "websocket received close frame");
            // Hy-ASR：还没发 end 服务端就断开，按传输失败处理（滚动之后交付已有文本）。
            if (UsesPcmUplink()) FailSession("腾讯云 ASR 连接被服务端断开");
            break;
        }
        if (bytes_read == 0) {
            Log("TASR", "websocket received empty frame");
            continue;
        }
        Log("TASR", "websocket received " + std::to_string(bytes_read) + " bytes type=" +
                        std::to_string(type));
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            std::string_view text(reinterpret_cast<const char*>(buffer.data()), bytes_read);
            HandleTextResponse(text, websocket);
        }
        // 忽略二进制帧（腾讯云不发送二进制帧）

        // final=1 已触发 on_final，整段识别结束——主动退出接收循环。实测服务端
        // 在 final=1 后可能保持连接不断开，此时 WinHttpWebSocketReceive 无有效
        // 超时（WinHttpSetTimeouts 的接收超时对 WebSocket Receive 不生效）会无限
        // 阻塞，曾致析构时 join 卡死 UI 线程 30s+（2026-09-10 事故）。
        {
            std::lock_guard lock(mutex_);
            if (final_emitted_) break;
            // 被拒后放弃的连接不再读；滚动退役的旧连接读到它的 final=1 为止。
            if (connection_abandoned_ || drain_done_.load()) break;
        }
    }
}

void AsrClientTencent::ShutdownConnection() {
    cancelled_ = true;
    const bool has_worker = worker_.joinable();
    // 先停掉延时回调（回调可能要关句柄/补发音频，不能与下面的拆除并发）。
    // CancelTimer 不持 mutex_：回调线程是「先 state->mu 再 mutex_」，这里反过来会死锁。
    CancelTimer(handshake_timer_);
    CancelTimer(retire_timer_);
    HINTERNET force_close = nullptr;
    {
        std::lock_guard lock(mutex_);
        // 句柄所有权移交本函数：worker 收尾按所有权标记跳过已关闭的句柄，避免 double close。
        // 滚动会话中当前连接还是空的，在收尾的是退役的旧连接。
        if (websocket_) {
            force_close = websocket_;
        } else if (draining_websocket_ && !connection_handle_closed_) {
            force_close = draining_websocket_;
        }
        websocket_ = nullptr;
        draining_websocket_ = nullptr;
        connection_handle_closed_ = true;
        connection_abandoned_ = false;
        rollover_pending_ = false;
        drain_done_ = false;
        queued_audio_chunks_.clear();
        current_voice_id_.clear();
        latest_transcript_.clear();
        emitted_definite_segment_keys_.clear();
        session_state_ = SessionState::kIdle;
        connection_state_ = ConnectionState::kDisconnected;
    }
    // 锁外强制关闭：WinHttpCloseHandle 使该句柄上未完成的 WinHttpWebSocketReceive
    // 立即返回 OPERATION_CANCELLED（worker 自行收尾退出，join 快速返回）。不能用
    // WinHttpWebSocketClose——它要与 worker 阻塞中的 Receive 并发操作同一句柄
    //（WinHTTP 并发限制），且 close 握手需等服务端 ack（服务端不断开时永久等待），
    // 曾在 UI 线程同步析构路径死锁 30s+（2026-09-10 事故）。
    if (force_close) handle_close_(force_close);
    if (has_worker) {
        if (worker_.get_id() == std::this_thread::get_id()) {
            worker_.detach();
        } else {
            worker_.join();
        }
    }
}

bool AsrClientTencent::FailSession(const std::string& message) {
    // Hy-ASR 握手确认之前失败（连接失败/传输错误/被拒）：音频还没发出去，换通用引擎重来。
    if (FallbackBeforeHandshakeConfirmed(message, /*server_rejection=*/false)) {
        return true;
    }

    // 滚动会话之后新连接才失败：前一段的文本是好的，交付已有的而不是整段报错。
    bool salvage = false;
    {
        std::lock_guard lock(mutex_);
        salvage = !cancelled_.load() && !final_emitted_ && time_offset_ms_ > 0 &&
                  !accumulated_final_text_.empty();
        if (salvage) {
            Log("TASR", "connection after rollover failed (" + message + "); emitting accumulated text");
        }
    }
    if (salvage) {
        // 锁外触发：on_final 会被上层同步回调 Cancel()。
        EmitFinalText();
        return false;
    }

    const bool was_cancelled = cancelled_.load();
    bool had_active_session = false;
    cancelled_ = true;
    {
        std::lock_guard lock(mutex_);
        had_active_session = session_state_ != SessionState::kIdle;
        queued_audio_chunks_.clear();
        current_voice_id_.clear();
        latest_transcript_.clear();
        session_state_ = SessionState::kIdle;
        connection_state_ = ConnectionState::kDisconnected;
        websocket_ = nullptr;
    }
    // 重要：不在持有锁或跨线程时同步回调 on_error。
    // FinishWithAsrError 会回调 asr_->Cancel()，如果本函数被 worker 线程调用，
    // 可能与主线程的 SendAudio/Cancel 形成锁序死锁。
    // 因此仅记录 pending 错误，由 RunWebSocket 退出后在安全上下文触发。
    if (!was_cancelled && had_active_session) {
        std::lock_guard lock(mutex_);
        if (pending_error_message_.empty()) {
            pending_error_message_ = message;
        }
    }
    return false;
}

bool AsrClientTencent::SendFrameOrFail(HINTERNET /*websocket*/,
                                        const ByteVector& frame,
                                        WINHTTP_WEB_SOCKET_BUFFER_TYPE type,
                                        const std::string& context) {
    const auto message = "失败: " + context;
    bool should_notify = false;
    bool salvage_after_rollover = false;
    HINTERNET dead_socket = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (websocket_ && WinHttpWebSocketSend(websocket_, type,
                                 const_cast<std::uint8_t*>(frame.data()),
                                 static_cast<DWORD>(frame.size())) == ERROR_SUCCESS) {
            Log("TASR", context + " succeeded, bytes=" + std::to_string(frame.size()));
            return true;
        }
        const bool was_cancelled = cancelled_.load();
        const bool had_active_session = session_state_ != SessionState::kIdle;
        last_start_error_ = message;
        // 滚动会话之后发送失败：连接已死，但前一段的文本是好的——不按整段失败处理
        //（不置 cancelled_、不报错）。关掉句柄让阻塞中的接收立即返回，随后的接收失败路径
        //（FailSession）会把已有文本交付出去。
        salvage_after_rollover = !was_cancelled && !final_emitted_ && time_offset_ms_ > 0 &&
                                 !accumulated_final_text_.empty();
        if (salvage_after_rollover) {
            dead_socket = websocket_;
            websocket_ = nullptr;
            if (dead_socket && !connection_handle_closed_) {
                connection_handle_closed_ = true;  // 句柄所有权移到这里，worker 收尾不再关
            } else {
                dead_socket = nullptr;
            }
            queued_audio_chunks_.clear();
        } else {
        cancelled_ = true;
        queued_audio_chunks_.clear();
        current_voice_id_.clear();
        latest_transcript_.clear();
        session_state_ = SessionState::kIdle;
        connection_state_ = ConnectionState::kDisconnected;
        websocket_ = nullptr;
        should_notify = !was_cancelled && had_active_session;
        }
    }
    if (dead_socket) {
        Log("TASR", "send failed after a rollover (" + message + "); closing dead socket, will emit accumulated text");
        handle_close_(dead_socket);
    }
    // 延后回调，避免跨线程锁竞争导致死锁
    if (should_notify) {
        std::lock_guard lock(mutex_);
        if (pending_error_message_.empty()) {
            pending_error_message_ = message;
        }
    }
    return false;
}

// ============================================================
// 音频格式转换
// ============================================================

// 将 Ogg Opus 页面中的单个 Opus 包转换为腾讯云实时 ASR 要求的封装格式：
// "Opus"（4 字节）+ 帧数据长度（2 字节，小端）+ Opus 一帧压缩数据。
// 返回空 vector 表示该数据不是可发送的音频帧（如 OpusHead/OpusTags）。
ByteVector AsrClientTencent::ExtractTencentOpusFrame(std::span<const std::uint8_t> data) {
    if (data.size() < 27) return {};
    if (data[0] != 'O' || data[1] != 'g' || data[2] != 'g' || data[3] != 'S') return {};
    const auto page_segments = data[26];
    const auto header_size = static_cast<std::size_t>(27) + page_segments;
    if (header_size >= data.size()) return {};
    const auto raw = data.subspan(header_size);
    // OpusHead/OpusTags 头包以 "Opus" 开头（4字节），但不是音频帧
    if (raw.size() >= 4 && raw[0] == 'O' && raw[1] == 'p' &&
        raw[2] == 'u' && raw[3] == 's') {
        return {};
    }
    // 当前 OggOpusMuxer 每页只放一个 Opus 包（packet <= 255），所以 raw 即为一帧。
    ByteVector frame;
    frame.reserve(4 + 2 + raw.size());
    frame.insert(frame.end(), {'o', 'p', 'u', 's'});
    frame.push_back(static_cast<std::uint8_t>(raw.size() & 0xFF));
    frame.push_back(static_cast<std::uint8_t>((raw.size() >> 8) & 0xFF));
    frame.insert(frame.end(), raw.begin(), raw.end());
    return frame;
}

std::vector<ByteVector> AsrClientTencent::ExtractTencentOpusPackets(
    std::span<const std::uint8_t> data) {
    std::vector<ByteVector> packets;
    // 跨页/跨段续着的包：凑齐（lacing 值 < 255）才算一个包。
    ByteVector pending;
    std::size_t offset = 0;
    while (offset + 27 <= data.size() && data[offset] == 'O' && data[offset + 1] == 'g' &&
           data[offset + 2] == 'g' && data[offset + 3] == 'S') {
        const std::size_t page_segments = data[offset + 26];
        const std::size_t table_start = offset + 27;
        if (table_start + page_segments > data.size()) break;
        std::size_t body = table_start + page_segments;
        for (std::size_t i = 0; i < page_segments; ++i) {
            const std::size_t length = data[table_start + i];
            // 页被截断：凑齐的包照常返回
            if (body + length > data.size()) return packets;
            pending.insert(pending.end(), data.begin() + body, data.begin() + body + length);
            body += length;
            if (length < 255) {
                // OpusHead/OpusTags 头包以 "Opus" 开头，但不是音频帧
                const bool is_header = pending.size() >= 4 && pending[0] == 'O' &&
                                       pending[1] == 'p' && pending[2] == 'u' && pending[3] == 's';
                if (!is_header) packets.push_back(std::move(pending));
                pending.clear();
            }
        }
        offset = body;
    }
    return packets;
}

// ============================================================
// 音频发送
// ============================================================

void AsrClientTencent::SendAudio(std::span<const std::uint8_t> data, bool is_last) {
    SessionState state = SessionState::kIdle;
    {
        std::lock_guard lock(mutex_);
        state = session_state_;
        if (state == SessionState::kStarting) {
            queued_audio_chunks_.push_back(QueuedAudioChunk{ByteVector(data.begin(), data.end()), is_last});
            if (is_last) {
                Log("TASR", "audio chunk queued (session still starting, marked as last)");
            }
            return;
        }
        if (state == SessionState::kIdle || state == SessionState::kFinishing) return;
    }

    // kDeferred（会话刚被别处打回 kStarting）时这一块已由 TransmitChunk 放回缓冲。
    static_cast<void>(TransmitChunk(ByteVector(data.begin(), data.end()), is_last));
}

void AsrClientTencent::FlushQueuedAudioChunks() {
    HINTERNET retire = nullptr;
    {
        // 不把队列换出去：滚动会话会把当前块放回队首，中途追加的块必须排在它后面，
        // 整个补发过程对 SendAudio 是原子的。
        std::lock_guard lock(mutex_);
        while (!queued_audio_chunks_.empty()) {
            QueuedAudioChunk chunk = std::move(queued_audio_chunks_.front());
            queued_audio_chunks_.erase(queued_audio_chunks_.begin());
            const TransmitResult result = TransmitChunkLocked(chunk.data, chunk.is_last, &retire);
            if (result == TransmitResult::kSent) continue;
            if (result == TransmitResult::kDeferred) {
                queued_audio_chunks_.insert(queued_audio_chunks_.begin(), std::move(chunk));
            }
            break;
        }
    }
    // 滚动会话：旧连接在锁外发 end（CompleteRollover 内部会动定时器，不能持 mutex_）。
    if (retire) CompleteRollover(retire);
}

void AsrClientTencent::FinishSessionIfNeeded() {
    {
        std::lock_guard lock(mutex_);
        if (session_state_ == SessionState::kStarting) {
            // 音频已到达但握手尚未确认，将 end 标记加入缓冲
            const auto has_last = std::any_of(
                queued_audio_chunks_.begin(), queued_audio_chunks_.end(),
                [](const QueuedAudioChunk& chunk) { return chunk.is_last; });
            if (!has_last) {
                queued_audio_chunks_.push_back(QueuedAudioChunk{{}, true});
                Log("TASR", "queueing end marker until handshake confirmation");
            }
            return;
        }
        if (session_state_ != SessionState::kStreaming || current_voice_id_.empty()) {
            Log("TASR", "FinishSessionIfNeeded skipped: state=" +
                            std::to_string(static_cast<int>(session_state_)));
            return;
        }
        session_state_ = SessionState::kFinishing;
        // Hy-ASR：切片器里不足一片的零头在 end 之前补发
        if (UsesPcmUplinkLocked()) {
            const ByteVector tail = pcm_slicer_.Flush();
            if (!tail.empty()) {
                SendFrameOrFail(websocket_, tail,
                                WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, "发送 PCM 零头");
            }
        }
    }
    Log("TASR", "sending end message");
    auto end_msg = MakeEndMessage();
    SendFrameOrFail(websocket_,
                    ByteVector(end_msg.begin(), end_msg.end()),
                    WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                    "发送 end 消息");
}

// ============================================================
// 音频发送（按引擎）
// ============================================================

AsrClientTencent::TransmitResult AsrClientTencent::TransmitChunk(const ByteVector& data,
                                                                  bool is_last) {
    HINTERNET retire = nullptr;
    TransmitResult result = TransmitResult::kFailed;
    {
        std::lock_guard lock(mutex_);
        result = TransmitChunkLocked(data, is_last, &retire);
        if (result == TransmitResult::kDeferred && !cancelled_.load() && !final_emitted_ &&
            session_state_ == SessionState::kStarting) {
            if (retire) {
                // 这次调用触发了滚动：这一块属于新连接，排在队首。
                queued_audio_chunks_.insert(queued_audio_chunks_.begin(),
                                            QueuedAudioChunk{data, is_last});
            } else {
                // 调用方已确认过 kStreaming，这里被打回 kStarting 说明别处刚滚动/回退：排到尾部。
                queued_audio_chunks_.push_back(QueuedAudioChunk{data, is_last});
            }
        }
    }
    // 锁外收尾旧连接（CompleteRollover 内部会动定时器，不能持 mutex_）。
    if (retire) CompleteRollover(retire);
    return result;
}

AsrClientTencent::TransmitResult AsrClientTencent::TransmitChunkLocked(const ByteVector& data,
                                                                        bool is_last,
                                                                        HINTERNET* retire) {
    if (cancelled_.load() || final_emitted_) return TransmitResult::kFailed;
    if (session_state_ != SessionState::kStreaming) return TransmitResult::kDeferred;

    if (UsesPcmUplinkLocked()) {
        if (!rollover_pending_ &&
            TencentAsrShouldRollOver(sent_audio_seconds_, ActiveEngineLocked())) {
            rollover_pending_ = true;
            Log("TASR", "connection audio reached " +
                            std::to_string(static_cast<int>(sent_audio_seconds_)) +
                            "s; rolling over at the next pause (forced at " +
                            std::to_string(static_cast<int>(kTencentHyForcedRolloverSeconds)) + "s)");
        }
        // 滚动切分点：到了硬线，或已到软线且末尾是句间停顿（400ms）。这一块属于新连接——
        // 留给调用方放回队首，旧连接手上的音频恰好是整句。最后一块（is_last）不滚：
        // 它自己就带着 end，没必要再开一条连接。
        if (rollover_pending_ && !is_last) {
            const bool forced = TencentAsrMustRollOver(sent_audio_seconds_, ActiveEngineLocked());
            if (forced ||
                energy_gate_.TrailingQuietMilliseconds() >= kTencentAsrRolloverQuietMilliseconds) {
                *retire = websocket_;
                if (!BeginRolloverLocked(forced ? "forced (no pause found since the soft line)"
                                                 : "at a local pause")) {
                    *retire = nullptr;
                    return TransmitResult::kFailed;
                }
                return TransmitResult::kDeferred;
            }
        }
        for (const auto& packet : ExtractTencentOpusPackets(data)) {
            if (!SendDecodedPcmLocked(packet)) return TransmitResult::kFailed;
        }
    } else {
        auto tencent_frame = ExtractTencentOpusFrame(data);
        if (!tencent_frame.empty()) {
            if (!SendFrameOrFail(websocket_,
                                 tencent_frame,
                                 WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                 "发送音频数据")) {
                return TransmitResult::kFailed;
            }
        }
    }
    if (is_last) {
        FinishSessionIfNeeded();
    }
    return TransmitResult::kSent;
}

bool AsrClientTencent::SendDecodedPcmLocked(const ByteVector& packet) {
    if (!opus_decoder_ || !websocket_) return true;
    // 一个 Opus 包最长 120ms = 1920 采样；留足余量。
    std::int16_t pcm[5760];
    const AudioOpusDecoder::Result decoded =
        opus_decoder_->Decode(packet.data(), packet.size(), pcm, 5760);
    if (decoded.decoded_samples <= 0) {
        if (!decode_failure_logged_) {
            decode_failure_logged_ = true;
            Log("TASR", "Opus decode failed for PCM uplink (error=" +
                            std::to_string(decoded.opus_error) + "); dropping packet");
        }
        return true;
    }
    const std::span<const std::int16_t> samples(pcm, static_cast<std::size_t>(decoded.decoded_samples));
    energy_gate_.Feed(samples);
    sent_audio_seconds_ += static_cast<double>(decoded.decoded_samples) / 16000.0;
    for (const auto& slice : pcm_slicer_.Push(samples)) {
        if (!SendFrameOrFail(websocket_, slice,
                             WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, "发送 PCM 音频")) {
            return false;
        }
    }
    return true;
}

// ============================================================
// 滚动会话（Hy-ASR）
// ============================================================

void AsrClientTencent::RollOverSession(HINTERNET websocket) {
    HINTERNET retire = nullptr;
    {
        std::lock_guard lock(mutex_);
        // 这条连接已经不是当前连接（已滚过 / 已关停 / 已发 end）就不动。
        if (cancelled_.load() || websocket_ != websocket ||
            session_state_ != SessionState::kStreaming) {
            return;
        }
        retire = websocket_;
        if (!BeginRolloverLocked("at a server sentence boundary")) return;
    }
    CompleteRollover(retire);
}

bool AsrClientTencent::BeginRolloverLocked(const char* reason) {
    // 切片器里不足一片的零头属于旧连接：先补发过去，再退役（时长在解码时已计入）。
    const ByteVector tail = pcm_slicer_.Flush();
    if (!tail.empty() && !SendFrameOrFail(websocket_, tail,
                                          WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                          "发送 PCM 零头")) {
        return false;
    }
    Log("TASR", "connection audio reached " + std::to_string(static_cast<int>(sent_audio_seconds_)) +
                    "s (quiet=" +
                    std::to_string(static_cast<int>(energy_gate_.TrailingQuietMilliseconds())) +
                    "ms); rolling over " + reason);
    draining_websocket_ = websocket_;
    draining_time_offset_ms_ = time_offset_ms_;
    time_offset_ms_ += static_cast<int>(sent_audio_seconds_ * 1000.0);
    websocket_ = nullptr;
    session_state_ = SessionState::kStarting;
    rollover_pending_ = false;
    pcm_slicer_ = TencentPcmSlicer();
    sent_audio_seconds_ = 0;
    drain_done_ = false;
    return true;
}

void AsrClientTencent::CompleteRollover(HINTERNET old) {
    if (!old) return;
    if (!SendTextFrame(old, MakeEndMessage())) {
        Log("TASR", "sending end to retired connection failed; closing it");
        ForceCloseDrainedConnection(old);
        return;
    }
    Log("TASR", "sent end to retired connection; draining remaining results");
    // 旧连接的 final=1 通常几百毫秒内到；万一不来就强制关，让 worker 去开新连接。
    ArmTimer(retire_timer_, kTencentAsrRolloverRetireGraceMilliseconds, [this, old] {
        Log("TASR", "retired connection did not finish in time; closing it");
        ForceCloseDrainedConnection(old);
    });
}

void AsrClientTencent::ForceCloseDrainedConnection(HINTERNET handle) {
    bool close = false;
    {
        std::lock_guard lock(mutex_);
        // worker 已收尾（句柄已关或已换连接）就什么都不做。
        if (draining_websocket_ != handle || connection_handle_closed_) return;
        connection_handle_closed_ = true;
        drain_done_ = true;
        close = true;
    }
    if (close) handle_close_(handle);
}

// ============================================================
// Hy-ASR 引擎计划
// ============================================================

bool AsrClientTencent::UsesPcmUplink() const {
    std::lock_guard lock(mutex_);
    return UsesPcmUplinkLocked();
}

bool AsrClientTencent::UsesPcmUplinkLocked() const {
    return TencentAsrRequiresPcm(ActiveEngineLocked());
}

bool AsrClientTencent::GateOpenLocked() const {
    return !UsesPcmUplinkLocked() || energy_gate_.HasSpeech();
}

std::string AsrClientTencent::ActiveEngineLocked() const {
    if (engine_index_ < engine_plan_.size()) return engine_plan_[engine_index_];
    return std::string(kTencentAsrFallbackEngine);
}

bool AsrClientTencent::FallbackBeforeHandshakeConfirmed(const std::string& reason,
                                                        bool server_rejection) {
    HINTERNET stale = nullptr;
    std::string next_engine;
    {
        std::lock_guard lock(mutex_);
        // 只有「Hy-ASR、还没发音频、计划里还有下一个引擎」才回退；其余按普通失败处理。
        if (cancelled_.load() || session_state_ != SessionState::kStarting ||
            !UsesPcmUplinkLocked() || engine_index_ + 1 >= engine_plan_.size()) {
            return false;
        }
        ++engine_index_;
        next_engine = ActiveEngineLocked();
        pcm_slicer_ = TencentPcmSlicer();
        sent_audio_seconds_ = 0;
        // 旧连接作废：worker 不再处理它的消息；句柄在这里关，worker 收尾按所有权标记跳过。
        stale = websocket_;
        websocket_ = nullptr;
        connection_abandoned_ = true;
    }
    // CancelTimer 不持 mutex_（回调线程是「先 state->mu 再 mutex_」）。
    CancelTimer(handshake_timer_);
    if (stale) {
        handle_close_(stale);
        std::lock_guard lock(mutex_);
        connection_handle_closed_ = true;
    }

    if (server_rejection) {
        // 服务端明确拒绝：10 分钟内不再试（进程级冷却），这次会话用回退引擎出字。
        SuppressTencentHyAsr();
        Log("TASR", "Hy-ASR rejected before handshake ack (" + reason + "); falling back to " +
                    next_engine + " for this session, suppressed for " +
                    std::to_string(kTencentAsrHySuppressCooldownSeconds / 60) + " minutes");
        NotifyEngineUnavailable(reason);
    } else {
        // 连接失败/传输错误：只这一次会话回退，下次照常先试 Hy-ASR。
        Log("TASR", "Hy-ASR connection failed before handshake ack (" + reason +
                    "); falling back to " + next_engine + " for this session");
    }
    return true;
}

void AsrClientTencent::NotifyEngineUnavailable(const std::string& reason) {
    if (!on_upgrade_url) return;
    on_upgrade_url("https://console.cloud.tencent.com/asr",
                   "腾讯 Hy-ASR 引擎不可用（" + reason +
                       "），已自动改用 16k_zh，10 分钟内不再尝试。请到控制台确认已开通大模型"
                       "实时识别，或在 config.toml 里把 tencent_engine_model_type 改回 16k_zh。");
}

// ============================================================
// 延时回调
// ============================================================

void AsrClientTencent::ArmTimer(std::shared_ptr<TimerState>& slot, int milliseconds,
                                std::function<void()> fire) {
    CancelTimer(slot);
    slot = std::make_shared<TimerState>();
    std::thread([state = slot, milliseconds, fire = std::move(fire)]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
        std::lock_guard lock(state->mu);
        if (state->cancelled) return;
        state->cancelled = true;
        fire();
    }).detach();
}

void AsrClientTencent::CancelTimer(std::shared_ptr<TimerState>& slot) {
    if (!slot) return;
    {
        // 等正在执行的回调结束（回调全程持 state->mu）；之后不可能再有回调启动。
        std::lock_guard lock(slot->mu);
        slot->cancelled = true;
    }
    // 锁外释放：定时器线程自己还持有一份 state，这里析构的未必是最后一个引用。
    slot.reset();
}

void AsrClientTencent::SetLastStartError(std::string message) {
    std::lock_guard lock(mutex_);
    last_start_error_ = std::move(message);
}

std::string AsrClientTencent::LastErrorText() {
    return std::to_string(GetLastError());
}

} // namespace voicestick
