// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// LocalAsrClient 实现：sherpa-onnx C API（SenseVoice / Cohere Transcribe 离线识别）。
// 二进制来源见 CMakeLists sherpa-onnx 段（m0 venv wheel，与 Python 端同版本 ABI）。

#include "local_asr_client_win.h"

#include <sherpa-onnx/c-api/c-api.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

#include "audio_opus_decoder.h"
#include "ogg_opus_demuxer.h"

namespace voicestick {
namespace {

// partial 推理节流周期默认值（ms）：worker 对当前全量音频滚动重解码，两次推理至少
// 间隔该值——首块立即解码尽快出首个 partial，其后按周期轮转；单次推理超过周期时
// 完成后立即追赶下一轮（长录音下 partial 频率随推理耗时自然下降，不丢尾）。
// 2026-12-10 由 600 下调为 300（缩短文字流动间隔，见
// Doc/Plan/local-asr-streaming-latency-optimization.md §6 P0）；可经
// [local_asr].partial_interval_ms 覆盖（与 macOS 同名键）。
constexpr int kDefaultPartialIntervalMs = 300;

// SenseVoice 推理吃的 float 样本与 16-bit PCM 的换算（sherpa-onnx 惯例 [-1,1]）。
std::vector<float> Pcm16ToFloat(const std::vector<std::int16_t>& pcm) {
    std::vector<float> out(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i) {
        out[i] = static_cast<float>(pcm[i]) / 32768.0f;
    }
    return out;
}

// 生产引擎：包 sherpa-onnx C API。recognizer 跨会话复用（模型加载 ~1s）。
// 支持两种模型族（与 macOS SherpaOfflineAsrEngine 同构）：
// - kSenseVoice：model.int8.onnx + tokens.txt；language 恒 auto（忽略入参）、
//   use_itn=1、feat 16kHz/80 维。
// - kCohereTranscribe：encoder.onnx(+.data) + decoder.onnx(+.data) + tokens.txt；
//   多语种自动识别，但上游仍强制要求一个合法 language 占位值（留空/非法会
//   建会话失败），故引擎内部固定 kCoherePlaceholderLanguage；use_punct/use_itn=1、
//   feat 16kHz/128 维。
// 共同点：decoding_method=greedy_search（cohere 上游只支持 greedy）。
constexpr char kCoherePlaceholderLanguage[] = "zh";

class SherpaOfflineAsrEngine : public SenseVoiceEngine {
 public:
    ~SherpaOfflineAsrEngine() override {
        if (recognizer_) SherpaOnnxDestroyOfflineRecognizer(recognizer_);
    }

    // 构建 recognizer；失败返回 nullptr（调用方如实报错，不静默降级）。
    static std::unique_ptr<SherpaOfflineAsrEngine> Create(
        const std::string& models_dir, LocalAsrModel model, int num_threads) {
        namespace fs = std::filesystem;
        const fs::path tokens = fs::path(models_dir) / "tokens.txt";
        // config 里的 const char* 必须指向稳定内存（CreateRecognizer 读取前临时
        // string 不能析构），先落地局部变量。
        const std::string tokens_path = tokens.string();
        const char* kProvider = "cpu";
        const char* kDecoding = "greedy_search";

        SherpaOnnxOfflineRecognizerConfig config = {};
        if (model == LocalAsrModel::kCohereTranscribe) {
            const std::string encoder_path =
                (fs::path(models_dir) / "encoder.onnx").string();
            const std::string decoder_path =
                (fs::path(models_dir) / "decoder.onnx").string();
            config.model_config.cohere_transcribe.encoder = encoder_path.c_str();
            config.model_config.cohere_transcribe.decoder = decoder_path.c_str();
            config.model_config.cohere_transcribe.language =
                kCoherePlaceholderLanguage;
            config.model_config.cohere_transcribe.use_punct = 1;
            config.model_config.cohere_transcribe.use_itn = 1;
            config.model_config.tokens = tokens_path.c_str();
            config.model_config.num_threads = num_threads;
            config.model_config.provider = kProvider;
            config.feat_config.sample_rate = 16000;
            config.feat_config.feature_dim = 128;
            config.decoding_method = kDecoding;
        } else {
            const std::string model_path =
                (fs::path(models_dir) / "model.int8.onnx").string();
            const char* kLanguage = "auto";
            config.model_config.sense_voice.model = model_path.c_str();
            config.model_config.sense_voice.language = kLanguage;
            config.model_config.sense_voice.use_itn = 1;
            config.model_config.tokens = tokens_path.c_str();
            config.model_config.num_threads = num_threads;
            config.model_config.provider = kProvider;
            config.feat_config.sample_rate = 16000;
            config.feat_config.feature_dim = 80;
            config.decoding_method = kDecoding;
        }

        auto engine = std::unique_ptr<SherpaOfflineAsrEngine>(new SherpaOfflineAsrEngine());
        engine->recognizer_ = SherpaOnnxCreateOfflineRecognizer(&config);
        if (!engine->recognizer_) return nullptr;
        return engine;
    }

    std::string Decode(std::span<const std::int16_t> samples) override {
        const SherpaOnnxOfflineStream* s = SherpaOnnxCreateOfflineStream(recognizer_);
        if (!s) return {};
        const auto samples_f = Pcm16ToFloat(std::vector<std::int16_t>(
            samples.begin(), samples.end()));
        SherpaOnnxAcceptWaveformOffline(s, 16000, samples_f.data(),
                                        static_cast<std::int32_t>(samples_f.size()));
        SherpaOnnxDecodeOfflineStream(recognizer_, s);
        const SherpaOnnxOfflineRecognizerResult* result =
            SherpaOnnxGetOfflineStreamResult(s);
        std::string text = result && result->text ? result->text : "";
        if (result) SherpaOnnxDestroyOfflineRecognizerResult(result);
        SherpaOnnxDestroyOfflineStream(s);
        return text;
    }

 private:
    const SherpaOnnxOfflineRecognizer* recognizer_ = nullptr;
};

}  // namespace

struct LocalAsrClient::Impl {
    std::string models_dir;
    int num_threads = 2;
    LocalAsrModel model = LocalAsrModel::kSenseVoice;
    // partial 节流周期（ms），来自 [local_asr].partial_interval_ms（默认 300）。
    int partial_interval_ms = kDefaultPartialIntervalMs;

    std::string last_start_error;
    // 实际使用的推理引擎：生产 = SherpaOfflineAsrEngine（跨会话复用），
    // 测试 = 构造注入的假引擎（跳过模型校验与创建）。
    std::unique_ptr<SenseVoiceEngine> engine;

    std::mutex mutex;
    std::condition_variable work_signal;
    std::thread worker;
    std::atomic_bool cancelled{false};

    // 锁保护会话输入状态（SendOggOpusChunk 追加，worker 快照消费）。
    bool shutting_down = false;
    std::uint64_t session_id = 0;    // Start/Cancel 递增：worker 据此丢弃增量状态
    std::uint64_t ogg_version = 0;   // 每次追加递增：worker 据此判断有新数据
    bool is_last_received = false;
    ByteVector ogg_buffer;

    AsrClient* client = nullptr;   // 回透回调（owner 即 LocalAsrClient）

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            shutting_down = true;
        }
        work_signal.notify_all();
        if (worker.joinable()) worker.join();
    }

    void ResetSessionLocked() {
        ++session_id;
        ++ogg_version;
        ogg_buffer.clear();
        is_last_received = false;
    }

    // 增量解析+解码 ogg 快照中尚未解码的 Opus packet，追加 pcm。
    // 返回 false = 无可解析数据或解码出错（partial 阶段调用方静默跳过——与云端
    // 网络抖动不杀会话同口径；final 阶段由调用方统一报错）。
    bool AppendNewPackets(const ByteVector& ogg, std::size_t& packets_decoded,
                          AudioOpusDecoder& decoder, std::vector<std::int16_t>& pcm,
                          std::string& error) {
        OggOpusStream stream;
        if (!ParseOggOpus(ogg, stream) && stream.packets.empty()) {
            error = "音频数据无法解析";
            return false;
        }
        if (stream.packets.size() <= packets_decoded) return true;   // 无新包
        for (std::size_t i = packets_decoded; i < stream.packets.size(); ++i) {
            const auto& packet = stream.packets[i];
            std::vector<std::int16_t> frame(5760);   // 最大 Opus 帧长（120ms）余量
            const auto result = decoder.Decode(packet.data(), packet.size(),
                                               frame.data(), frame.size());
            if (result.decoded_samples <= 0) {
                error = "Opus 解码出错 (" + std::to_string(result.opus_error) + ")";
                return false;
            }
            frame.resize(static_cast<std::size_t>(result.decoded_samples));
            pcm.insert(pcm.end(), frame.begin(), frame.end());
        }
        packets_decoded = stream.packets.size();
        return true;
    }

    void WorkerMain() {
        // worker 私有增量状态（锁外独占），随 session_id 变化整体重置。
        std::uint64_t my_session = 0;
        std::uint64_t my_version = 0;
        bool session_final_done = false;
        bool throttle_armed = false;
        auto next_decode_time = std::chrono::steady_clock::now();
        AudioOpusDecoder decoder;
        std::vector<std::int16_t> pcm;
        std::size_t packets_decoded = 0;
        std::string last_text;        // 上次推理文本（final 无新样本时直接复用）
        std::size_t last_decoded_samples = 0;

        for (;;) {
            ByteVector ogg;
            std::uint64_t session = 0;
            bool final_job = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                for (;;) {
                    if (shutting_down) return;
                    final_job = is_last_received && !session_final_done;
                    // 空 buffer 的版本变化是 Start/Cancel 的重置产物，不算新数据
                    // （否则首个真音频块会被误武装的节流挡住 600ms）。
                    const bool has_new =
                        ogg_version > my_version && !ogg_buffer.empty();
                    // 会话首块立即解码（尽快出首个 partial），其后按节流周期。
                    if (final_job || (has_new && !throttle_armed)) break;
                    if (has_new && std::chrono::steady_clock::now() >= next_decode_time) {
                        break;
                    }
                    // 无新数据睡到事件；有新数据睡到节流点（虚假唤醒由谓词兜底）。
                    work_signal.wait_until(
                        lock,
                        has_new ? next_decode_time
                                : std::chrono::steady_clock::time_point::max(),
                        [&] {
                            if (shutting_down) return true;
                            if (is_last_received && !session_final_done) return true;
                            if (ogg_version <= my_version || ogg_buffer.empty()) {
                                return false;
                            }
                            return !throttle_armed ||
                                   std::chrono::steady_clock::now() >=
                                       next_decode_time;
                        });
                }
                session = session_id;
                final_job = is_last_received && !session_final_done;
                ogg.assign(ogg_buffer.begin(), ogg_buffer.end());
                my_version = ogg_version;
            }
            // P1c：本轮解码起点——下轮节流以此为基准，使周期
            // = max(interval, 本轮推理耗时)，而非「推理耗时 + interval」。
            // 长句推理 > interval 时下轮立即追赶（背压退避），gap 不被二次放大。
            const auto round_start = std::chrono::steady_clock::now();

            if (session != my_session) {   // 新会话：丢弃上轮增量状态
                my_session = session;
                session_final_done = false;
                throttle_armed = false;
                decoder.Reset();
                pcm.clear();
                packets_decoded = 0;
                last_text.clear();
                last_decoded_samples = 0;
            }
            if (cancelled.load()) continue;   // 已取消：丢弃积压，挂起等新会话

            std::string error;
            if (!AppendNewPackets(ogg, packets_decoded, decoder, pcm, error)) {
                if (final_job) {
                    client->on_error("本地识别失败：" + error);
                    session_final_done = true;
                } else if (!throttle_armed) {   // 首块即失败：武装节流防高频重试
                    throttle_armed = true;
                    next_decode_time = round_start +
                                       std::chrono::milliseconds(partial_interval_ms);
                }
                continue;
            }
            if (pcm.empty()) {
                if (final_job) {
                    client->on_error("本地识别失败：无有效音频样本");
                    session_final_done = true;
                }
                continue;
            }
            if (pcm.size() == last_decoded_samples) {
                // 无新音频样本：final 直接复用上次推理结果（松键即出，省一次推理）。
                if (final_job && !cancelled.load()) {
                    client->on_final(last_text);
                    session_final_done = true;
                }
                continue;
            }
            const std::string text = engine->Decode(pcm);
            if (cancelled.load()) continue;
            last_text = text;
            last_decoded_samples = pcm.size();
            // P1c：下一轮节流基准 = 本轮解码起点（而非推理结束）——周期
            // = max(interval, 本轮推理)，长句推理超 interval 时立即追赶（见上）。
            next_decode_time = round_start +
                               std::chrono::milliseconds(partial_interval_ms);
            throttle_armed = true;
            if (final_job) {
                client->on_final(text);
                session_final_done = true;
            } else if (!text.empty()) {
                // 空文本 partial 不上报：录音起始静音阶段保持 Listening 显示。
                client->on_partial(text);
            }
        }
    }
};

LocalAsrClient::LocalAsrClient(std::string models_dir, int num_threads,
                               std::unique_ptr<SenseVoiceEngine> engine_override,
                               LocalAsrModel model, int partial_interval_ms)
    : impl_(std::make_unique<Impl>()) {
    impl_->models_dir = std::move(models_dir);
    impl_->num_threads = num_threads;
    impl_->engine = std::move(engine_override);
    impl_->model = model;
    if (partial_interval_ms > 0) {
        impl_->partial_interval_ms = partial_interval_ms;
    }
    impl_->client = this;
}

// C5：此处只查存在性，**不**做整文件哈希——本函数同时用于 LocalAsrClient::Start
//（音频启动路径）与设置页状态刷新（UI 线程），整文件哈希会冻结两者。完整性的权威
// 判定在模型下载会话（ModelFilePresentAndVerified，后台线程）：在位必须过 SHA-256，
// 校验不过即重下修复。
std::optional<std::string> ValidateLocalAsrModelsDir(const std::string& models_dir,
                                                     LocalAsrModel model) {
    namespace fs = std::filesystem;
    const auto exists = [&](const char* name) {
        return fs::exists(fs::path(models_dir) / name);
    };
    if (model == LocalAsrModel::kCohereTranscribe) {
        if (!exists("encoder.onnx") || !exists("encoder.onnx.data") ||
            !exists("decoder.onnx") || !exists("decoder.onnx.data") ||
            !exists("tokens.txt")) {
            return "本地识别模型未就位: " + models_dir +
                   "（需 Cohere Transcribe encoder.onnx、encoder.onnx.data、"
                   "decoder.onnx、decoder.onnx.data 与 tokens.txt）";
        }
    } else if (!exists("model.int8.onnx") || !exists("tokens.txt")) {
        return "本地识别模型未就位: " + models_dir +
               "（需 SenseVoice model.int8.onnx 与 tokens.txt）";
    }
    return std::nullopt;
}

std::string ResolveLocalMicModelsDir(const std::string& configured,
                                     const std::string& exe_dir) {
    namespace fs = std::filesystem;
    fs::path dir = configured.empty() ? fs::path("models") : fs::path(configured);
    if (dir.is_relative()) dir = fs::path(exe_dir) / dir;
    return dir.string();
}

std::string ResolveLocalRefineModelPath(const std::string& models_dir,
                                        const std::string& refine_model,
                                        bool cross_turn) {
    namespace fs = std::filesystem;
    if (const char* env_model = std::getenv("VOICESTICK_REFINE_MODEL")) {
        if (*env_model && fs::exists(env_model)) return env_model;
    }
    fs::path candidate;
    if (!refine_model.empty()) {
        const fs::path configured(refine_model);
        candidate = configured.is_absolute() ? configured
                                             : fs::path(models_dir) / configured;
    } else if (cross_turn) {
        // 跨轮纠错优先 4B（M0 GO 口径）；缺失回退 1.7B 默认档
        const fs::path four_b = fs::path(models_dir) / "Qwen3-4B-Q4_K_M" /
                                "Qwen3-4B-Q4_K_M.gguf";
        if (fs::exists(four_b)) return four_b.string();
        candidate = fs::path(models_dir) / "Qwen3-1.7B-Q4_K_M" /
                    "Qwen3-1.7B-Q4_K_M.gguf";
    } else {
        candidate = fs::path(models_dir) / "Qwen3-1.7B-Q4_K_M" /
                    "Qwen3-1.7B-Q4_K_M.gguf";
    }
    if (fs::exists(candidate)) return candidate.string();
    return {};
}

LocalAsrClient::~LocalAsrClient() = default;

bool LocalAsrClient::Start(AsrSessionOptions /*options*/) {
    impl_->last_start_error.clear();

    if (!impl_->engine) {
        if (auto error = ValidateLocalAsrModelsDir(impl_->models_dir, impl_->model)) {
            impl_->last_start_error = *error;
            return false;
        }
        impl_->engine = SherpaOfflineAsrEngine::Create(
            impl_->models_dir, impl_->model, impl_->num_threads);
        if (!impl_->engine) {
            impl_->last_start_error = "本地识别引擎初始化失败（模型损坏或不受支持）";
            return false;
        }
    }

    // 引擎跨会话复用；会话输入状态整体重置（丢弃上一会话/取消后的残留数据）。
    impl_->cancelled = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->ResetSessionLocked();
    }
    impl_->work_signal.notify_all();
    if (!impl_->worker.joinable()) {
        impl_->worker = std::thread([this] { impl_->WorkerMain(); });
    }
    return true;
}

void LocalAsrClient::SendOggOpusChunk(std::span<const std::uint8_t> data,
                                      bool is_last) {
    if (!impl_->engine) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->ogg_buffer.insert(impl_->ogg_buffer.end(), data.begin(), data.end());
        ++impl_->ogg_version;
        if (is_last) impl_->is_last_received = true;
    }
    // 逐块唤醒 worker：录音期间即按节流周期滚动推理产出 partial。
    impl_->work_signal.notify_all();
}

void LocalAsrClient::Cancel() {
    impl_->cancelled = true;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->ResetSessionLocked();   // 清积压并递增 session_id，worker 丢弃增量态
    }
    impl_->work_signal.notify_all();
    // 引擎跨会话复用不销毁；下次 Start 重置取消态即可。
}

std::string LocalAsrClient::LastStartError() const {
    return impl_->last_start_error;
}

}  // namespace voicestick
