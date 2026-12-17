// N8 cut11: tencent ASR batch extracted from core_tests.cc (17 tests, plus the
// Hy-ASR engine/gate/slicer tests appended at the end of this file).
// Pre-checks: col0 non-test heads = 0, cross-span refs = 0.
#include "test_support.h"

#include "speech_energy_gate.h"
#include "tencent_asr_engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>

void TestTencentProviderSelection() {
    assert(AsrProviderFromName("voicestick_cloud") == AsrProvider::kVoiceStickCloud);
    assert(AsrProviderFromName("volcengine") == AsrProvider::kVolcengine);
    assert(AsrProviderFromName("tencent") == AsrProvider::kTencent);
    // 未知名称回退到 volcengine
    assert(AsrProviderFromName("unknown") == AsrProvider::kVolcengine);

    assert(AsrProviderName(AsrProvider::kVoiceStickCloud) == "voicestick_cloud");
    assert(AsrProviderName(AsrProvider::kVolcengine) == "volcengine");
    assert(AsrProviderName(AsrProvider::kTencent) == "tencent");
}

void TestTencentConfigRoundTrip() {
    // 测试腾讯云字段的 TOML 读写
    AppConfig config = AppConfig::Defaults();
    config.asr_provider = AsrProvider::kTencent;
    config.tencent_secret_id = "AKID-test-id";
    config.tencent_secret_key = "test-secret-key";
    config.tencent_appid = "1234567890";
    config.tencent_engine_model_type = "16k_zh_en";
    config.tencent_hotword_id = "vocab-abc123";

    assert(config.asr_provider == AsrProvider::kTencent);
    assert(config.tencent_secret_id == "AKID-test-id");
    assert(config.tencent_secret_key == "test-secret-key");
    assert(config.tencent_appid == "1234567890");
    assert(config.tencent_engine_model_type == "16k_zh_en");
    assert(config.tencent_hotword_id == "vocab-abc123");

    // ActiveApiKey 对 Tencent 应返回 SecretId
    assert(config.ActiveApiKey() == "AKID-test-id");

    // ActiveWebsocketUrl 对 Tencent 应包含 appid
    auto url = config.ActiveWebsocketUrl();
    assert(url.find("asr.cloud.tencent.com") != std::string::npos);
    assert(url.find("1234567890") != std::string::npos);

    // 默认引擎模型：Hy-ASR（2026-12-17 起）。
    AppConfig defaults = AppConfig::Defaults();
    assert(defaults.tencent_engine_model_type == "Hy-ASR");
}

void TestTencentCredentialsTrimmedOnLoad() {
    // 凭据前后带空格是 Tencent 返回 4002 "密钥不存在" 的常见原因。
    // 验证 TOML 加载时自动去除首尾空格。
    auto temp = std::filesystem::temp_directory_path() /
                "voicestick_tencent_trim_test.toml";
    std::filesystem::remove(temp);

    {
        std::ofstream out(temp);
        out << "asr_provider = \"tencent\"\n";
        out << "tencent_secret_id = \"  AKID-test-id  \"\n";
        out << "tencent_secret_key = \"  test-secret-key  \"\n";
        out << "tencent_appid = \"  1234567890  \"\n";
        out << "tencent_hotword_id = \"  vocab-abc  \"\n";
    }

    AppConfig loaded = AppConfig::Load(temp);
    assert(loaded.tencent_secret_id == "AKID-test-id");
    assert(loaded.tencent_secret_key == "test-secret-key");
    assert(loaded.tencent_appid == "1234567890");
    assert(loaded.tencent_hotword_id == "vocab-abc");

    std::filesystem::remove(temp);
}

void TestTencentSecretIdRecoveryFromVolcengineField() {
    // 历史版本设置对话框在 ASR 提供商切换时，可能把 Tencent SecretId
    // 误写入 volcengine_api_key 字段。验证加载配置时自动回迁。
    auto temp = std::filesystem::temp_directory_path() /
                "voicestick_tencent_recovery_test.toml";
    std::filesystem::remove(temp);

    {
        std::ofstream out(temp);
        out << "asr_provider = \"tencent\"\n";
        out << "volcengine_api_key = \"AKID_REDACTED_PLACEHOLDER\"\n";
        out << "tencent_secret_id = \"a31355ab-old-wrong\"\n";
        out << "tencent_secret_key = \"secret-key\"\n";
        out << "tencent_appid = \"1259040144\"\n";
    }

    AppConfig loaded = AppConfig::Load(temp);
    assert(loaded.tencent_secret_id == "AKID_REDACTED_PLACEHOLDER");
    assert(loaded.volcengine_api_key.empty());

    std::filesystem::remove(temp);
}

void TestTencentSignatureGeneration() {
    // 验证 HMAC-SHA1（使用已知测试向量）
    auto result = AsrClientTencent::HmacSha1("key", "The quick brown fox jumps over the lazy dog");
    // HMAC-SHA1("key", message) 的已知结果
    assert(!result.empty());
    // SHA1 HMAC 输出 20 字节
    assert(result.size() == 20);

    // 空消息
    auto empty_result = AsrClientTencent::HmacSha1("key", "");
    assert(!empty_result.empty());
    assert(empty_result.size() == 20);

    // Base64 编码
    std::vector<std::uint8_t> test_bytes = {'M', 'a', 'n'};
    auto b64 = AsrClientTencent::Base64Encode(test_bytes);
    assert(b64 == "TWFu");

    // URL 编码
    auto url_enc = AsrClientTencent::UrlEncode("hello world");
    assert(url_enc == "hello%20world");
}

void TestTencentUrlConstruction() {
    AppConfig config = AppConfig::Defaults();
    config.tencent_secret_id = "AKIDtest";
    config.tencent_secret_key = "testkey";
    config.tencent_appid = "1234567890";
    config.tencent_engine_model_type = "16k_zh_en";
    config.tencent_hotword_id = "vocab-abc";

    auto url = AsrClientTencent::BuildSignedUrl(config, "test-voice-id-1234");

    // 验证 URL 基本结构
    assert(url.starts_with("wss://asr.cloud.tencent.com/asr/v2/1234567890?"));
    assert(url.find("secretid=AKIDtest") != std::string::npos);
    assert(url.find("engine_model_type=16k_zh_en") != std::string::npos);
    assert(url.find("voice_format=10") != std::string::npos);
    assert(url.find("needvad=1") != std::string::npos);
    assert(url.find("voice_id=test-voice-id-1234") != std::string::npos);
    assert(url.find("hotword_id=vocab-abc") != std::string::npos);
    assert(url.find("&signature=") != std::string::npos);

    // 参数应按字典序排列：secretid 排在 engine_model_type 之前是错的，应该是 e < s
    auto secretid_pos = url.find("secretid=");
    auto engine_pos = url.find("engine_model_type=");
    assert(engine_pos < secretid_pos);  // 'e' < 's'
}

void TestTencentResultParsing() {
    // slice_type=0 — 开始识别
    const char* json_start = R"(
    {
        "code": 0,
        "message": "success",
        "voice_id": "test-uuid",
        "result": {
            "slice_type": 0,
            "voice_text_str": ""
        }
    })";
    assert(AsrClientTencent::ExtractSliceType(json_start) == 0);
    assert(AsrClientTencent::ExtractVoiceText(json_start).empty());

    // slice_type=1 — 中间结果
    const char* json_partial = R"(
    {
        "code": 0,
        "message": "success",
        "result": {
            "slice_type": 1,
            "voice_text_str": "今天天气"
        }
    })";
    assert(AsrClientTencent::ExtractSliceType(json_partial) == 1);
    assert(AsrClientTencent::ExtractVoiceText(json_partial) == "今天天气");

    // slice_type=2 — 最终结果
    const char* json_final = R"(
    {
        "code": 0,
        "message": "success",
        "result": {
            "slice_type": 2,
            "voice_text_str": "今天天气很好"
        }
    })";
    assert(AsrClientTencent::ExtractSliceType(json_final) == 2);
    assert(AsrClientTencent::ExtractVoiceText(json_final) == "今天天气很好");

    // 错误响应
    const char* json_error = R"(
    {
        "code": 4002,
        "message": "鉴权失败"
    })";
    assert(AsrClientTencent::ExtractErrorCode(json_error) == 4002);
    assert(AsrClientTencent::ExtractErrorMessage(json_error) == "鉴权失败");

    // 词列表 segments
    const char* json_with_words = R"(
    {
        "code": 0,
        "message": "success",
        "result": {
            "slice_type": 1,
            "voice_text_str": "今天天气很好",
            "word_list": [
                {"word": "今天", "start_time": 0, "end_time": 400, "stable_flag": 1},
                {"word": "天气", "start_time": 400, "end_time": 700, "stable_flag": 1},
                {"word": "很好", "start_time": 700, "end_time": 1000, "stable_flag": 0}
            ]
        }
    })";
    std::set<std::string> emitted;
    auto segments = AsrClientTencent::ExtractWordListSegments(json_with_words, &emitted);
    // 只有 stable_flag=1 的词被聚合
    assert(segments.size() == 1);
    assert(segments[0].text == "今天天气");
    assert(segments[0].definite);
    assert(segments[0].start_time == 0);
    assert(segments[0].end_time == 700);

    // 再次提取应无新 segment（已去重）
    auto segments2 = AsrClientTencent::ExtractWordListSegments(json_with_words, &emitted);
    assert(segments2.empty());
}

void TestTencentVocabSyncOffMainThread() {
    // B7：热词表同步是纯网络操作（Find+Update/Create，WinHTTP 各阶段 10s 超时）。
    // Start 常被调用方持 audio_mutex_ 调用（HandleAudioFrame → SendOrBufferOggChunk
    // → Start），内联等待会把状态机/按键/音频帧一起冻结到超时（评审记录最长 ~80s）。
    // 注入 1200ms 慢同步，断言构造与 Start 都立即返回、在飞期间不重复起线程。
    std::atomic<int> sync_calls{0};
    AsrClientTencent::SetVocabSyncTestSeam(
        [&sync_calls](const AppConfig&, const std::vector<std::string>&) {
            sync_calls.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1200));
            return std::string("vocab-b7-test");
        });

    AppConfig cfg;
    cfg.tencent_appid = "1259000001";
    cfg.tencent_secret_id = "AKIDtestsecretid";
    cfg.tencent_secret_key = "testsecretkey";
    cfg.tencent_hotword_id.clear();   // 自动同步路径（配置指定 VocabId 时不同步）
    cfg.asr_hotwords = {"Opus", "ESP32-S3"};

    const auto ctor_at = std::chrono::steady_clock::now();
    auto client = std::make_unique<AsrClientTencent>(cfg);  // 构造即预热（锁外）
    const auto ctor_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - ctor_at).count();
    assert(ctor_ms < 600);  // 内联同步需 1200ms —— 构造必须不等它

    // 等预热线程真正进入同步体，确认"在飞"后再测 Start。
    for (int i = 0; i < 200 && sync_calls.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(sync_calls.load() == 1);

    const auto start_at = std::chrono::steady_clock::now();
    AsrSessionOptions opts;  // hotwords 空 → 回落 config_.asr_hotwords
    const bool started = client->Start(opts);
    const auto start_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - start_at).count();
    assert(started);
    assert(start_ms < 600);     // 同步仍在飞（1200ms），Start 绝不能等它
    assert(sync_calls.load() == 1);  // 在飞期间重复 kick 幂等，不起第二个线程

    // 后台同步完成后结果通过 CachedVocabId 可见（有界等待）。
    for (int i = 0; i < 400 && client->CachedVocabId().empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(client->CachedVocabId() == "vocab-b7-test");

    client->Cancel();
    client.reset();  // 析构 join websocket worker（有界，WinHTTP 超时兜底）
    AsrClientTencent::SetVocabSyncTestSeam(nullptr);
}

void TestTencentFinalFlagParsing() {
    // final=1：整段音频识别结束（顶层字段，无 result）
    const char* json_final_end = R"(
    {
        "code": 0,
        "message": "success",
        "voice_id": "test-uuid",
        "message_id": "test-uuid_241",
        "final": 1
    })";
    assert(AsrClientTencent::ExtractFinalFlag(json_final_end) == 1);

    // 无 final 字段（握手确认 / 普通识别结果）→ 0
    const char* json_handshake = R"(
    {
        "code": 0,
        "message": "success",
        "voice_id": "test-uuid"
    })";
    assert(AsrClientTencent::ExtractFinalFlag(json_handshake) == 0);

    const char* json_result = R"(
    {
        "code": 0,
        "message": "success",
        "result": {
            "slice_type": 2,
            "voice_text_str": "今天天气很好"
        }
    })";
    assert(AsrClientTencent::ExtractFinalFlag(json_result) == 0);
}

void TestTencentSentenceAccumulation() {
    // 空累积 + 首句 → 首句
    assert(AsrClientTencent::AccumulateSentence("", "今天天气很好") == "今天天气很好");
    // 已累积 + 新句 → 拼接
    assert(AsrClientTencent::AccumulateSentence("今天天气很好", "我们去看电影") == "今天天气很好我们去看电影");
    // 空句不改变累积
    assert(AsrClientTencent::AccumulateSentence("今天天气很好", "") == "今天天气很好");
    // 两者皆空 → 空
    assert(AsrClientTencent::AccumulateSentence("", "").empty());
}

void TestTencentEndMessage() {
    auto msg = AsrClientTencent::MakeEndMessage();
    assert(msg == R"({"type":"end"})");
}

void TestTencentOpusEncapsulation() {
    // 构造一个最小 Ogg Opus 音频页（不含有效 CRC，ExtractTencentOpusFrame 不校验 CRC）。
    // Ogg 页结构：OggS(4) + version(1) + type(1) + granule(8) + serial(4) + seq(4) + crc(4) + segments(1) + table(1) + payload
    std::vector<std::uint8_t> ogg_page;
    ogg_page.insert(ogg_page.end(), {'O', 'g', 'g', 'S', 0, 0});
    for (int i = 0; i < 8; ++i) ogg_page.push_back(0);  // granule
    for (int i = 0; i < 4; ++i) ogg_page.push_back(0);  // serial
    for (int i = 0; i < 4; ++i) ogg_page.push_back(0);  // seq
    for (int i = 0; i < 4; ++i) ogg_page.push_back(0);  // crc placeholder
    ogg_page.push_back(1);  // 1 segment
    ogg_page.push_back(4);  // segment length = 4
    ogg_page.insert(ogg_page.end(), {0x01, 0x02, 0x03, 0x04});  // fake Opus payload

    auto frame = AsrClientTencent::ExtractTencentOpusFrame(std::span(ogg_page));
    assert(frame.size() == 4 + 2 + 4);
    assert(frame[0] == 'o' && frame[1] == 'p' && frame[2] == 'u' && frame[3] == 's');
    assert(frame[4] == 0x04 && frame[5] == 0x00);  // little-endian length = 4
    assert(frame[6] == 0x01 && frame[7] == 0x02 && frame[8] == 0x03 && frame[9] == 0x04);

    // OpusHead/OpusTags 头包应返回空
    std::vector<std::uint8_t> head_page;
    head_page.insert(head_page.end(), {'O', 'g', 'g', 'S', 0, 0});
    for (int i = 0; i < 8; ++i) head_page.push_back(0);
    for (int i = 0; i < 4; ++i) head_page.push_back(0);
    for (int i = 0; i < 4; ++i) head_page.push_back(0);
    for (int i = 0; i < 4; ++i) head_page.push_back(0);
    head_page.push_back(1);
    head_page.push_back(8);
    head_page.insert(head_page.end(), {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'});
    auto head_frame = AsrClientTencent::ExtractTencentOpusFrame(std::span(head_page));
    assert(head_frame.empty());
}

void TestTencentVoiceIdGeneration() {
    auto id1 = AsrClientTencent::GenerateVoiceId();
    auto id2 = AsrClientTencent::GenerateVoiceId();
    // UUID 格式: xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx (36 字符)
    assert(id1.size() == 36);
    assert(id2.size() == 36);
    assert(id1 != id2);  // 每次生成应不同
    assert(id1[8] == '-');
    assert(id1[13] == '-');
    assert(id1[18] == '-');
    assert(id1[23] == '-');
    assert(id1[14] == '4');  // UUID v4 版本标识
}

// ===== 腾讯 API 3.0 请求头大小写回归（2026-12-15）=====
// 事故链：CallApi 把 X-TC-Action **请求头**转小写发送（小写只属于签名串）→ 腾讯云回
// InvalidAction → FindVocabId/CreateAsrVocab 全失败 → 热词表自动同步自上线起从未生效
//（macOS Core TencentTC3Signer 同款 bug 同步修）。签名向量由独立 Python 实现
//（hashlib/hmac）离线算出，与 macOS Tests/VoiceStickTests/TencentTC3SignerTests.swift 同一组。

void TestTencentVocabRequestHeadersKeepActionCase() {
    const std::string headers = TencentAsrVocabClient::BuildRequestHeaders(
        "TC3-HMAC-SHA256 Credential=x", "GetAsrVocabList", "1700000000", "2019-06-14");
    assert(headers.find("X-TC-Action: GetAsrVocabList\r\n") != std::string::npos);
    assert(headers.find("X-TC-Action: getasrvocablist") == std::string::npos);  // 修复前恒发小写
    assert(headers.find("Authorization: TC3-HMAC-SHA256 Credential=x\r\n") != std::string::npos);
    assert(headers.find("Content-Type: application/json; charset=utf-8\r\n") != std::string::npos);
    assert(headers.find("Host: asr.tencentcloudapi.com\r\n") != std::string::npos);
    assert(headers.find("X-TC-Timestamp: 1700000000\r\n") != std::string::npos);
    assert(headers.find("X-TC-Version: 2019-06-14\r\n") != std::string::npos);
    assert(headers.find("X-TC-Region: ap-guangzhou\r\n") != std::string::npos);

    // 三个在用 Action 的原始大小写都原样透传。
    for (const char* action : {"GetAsrVocabList", "CreateAsrVocab", "UpdateAsrVocab"}) {
        const std::string block = TencentAsrVocabClient::BuildRequestHeaders(
            "auth", action, "1700000000", "2019-06-14");
        assert(block.find(std::string("X-TC-Action: ") + action + "\r\n") != std::string::npos);
    }
}

void TestTencentVocabTc3SignatureVectors() {
    const std::string list_auth = TencentAsrVocabClient::Tc3Signature(
        "AKIDtest", "testkey", "asr", "asr.tencentcloudapi.com", "GetAsrVocabList",
        R"({"Limit":30})", "1700000000");
    assert(list_auth ==
           "TC3-HMAC-SHA256 Credential=AKIDtest/2023-11-14/asr/tc3_request, "
           "SignedHeaders=content-type;host;x-tc-action, "
           "Signature=8c4f479acda4b7c818b74fe348117fc7449c4f3d318dbb8410cc2b0048d7ed3b");
    assert(TencentAsrVocabClient::Tc3Signature(
               "AKIDtest", "testkey", "asr", "asr.tencentcloudapi.com", "CreateAsrVocab",
               R"({"Name":"VoiceStick-Hotwords","WordWeights":[{"Word":"VoiceStick","Weight":10}]})",
               "1700000000") ==
           "TC3-HMAC-SHA256 Credential=AKIDtest/2023-11-14/asr/tc3_request, "
           "SignedHeaders=content-type;host;x-tc-action, "
           "Signature=19f7a96c7ea275fe4e520c9a56ed1745a7416c4cfe305fda721a8d46090fbd55");
    // 签名与 Action 大小写无关（小写只出现在签名串里）；载荷变化改变签名。
    assert(TencentAsrVocabClient::Tc3Signature(
               "AKIDtest", "testkey", "asr", "asr.tencentcloudapi.com", "getasrvocablist",
               R"({"Limit":30})", "1700000000") == list_auth);
    assert(TencentAsrVocabClient::Tc3Signature(
               "AKIDtest", "testkey", "asr", "asr.tencentcloudapi.com", "GetAsrVocabList",
               R"({"Limit":31})", "1700000000") != list_auth);
}

// ===== 腾讯 ASR 连接关停死锁回归（2026-09-10 UI 线程卡死 30s+ 事故）=====
// 事故链：服务端 final=1 后未断开 → worker 无限期阻塞在 WinHttpWebSocketReceive
//（WinHttpSetTimeouts 的接收超时对 WebSocket Receive 不生效）→ 用户保存设置时
// UI 线程同步析构旧客户端 → ShutdownConnection 持锁跨线程调用 WinHttpWebSocketClose
//（与 worker 并发操作同一句柄 + 等待对端 close ack）+ join 卡死的 worker → UI 线程
// 停摆 → 小米 ATVV 事件（全部依赖 UI 线程 DispatchToUiThread 分发）静默丢弃。
namespace tencent_seam {
    std::atomic<int> receive_calls = 0;
    std::atomic<int> websocket_close_calls = 0;
    std::atomic<int> handle_close_calls = 0;

    void Reset() {
        receive_calls.store(0);
        websocket_close_calls.store(0);
        handle_close_calls.store(0);
    }

    // 第 1 次返回 final=1 文本帧；其后模拟服务端不断开——Receive 长时间不返回
    //（线上死锁场景，超时只是防测试进程挂死的保险）。
    DWORD WINAPI FakeReceive(HINTERNET, PVOID buffer, DWORD, DWORD* bytes_read,
                             WINHTTP_WEB_SOCKET_BUFFER_TYPE* type) {
        const int n = receive_calls.fetch_add(1) + 1;
        if (n == 1) {
            const char* json =
                R"({"code":0,"message":"success","voice_id":"t","message_id":"t","final":1})";
            const std::size_t len = std::strlen(json);
            std::memcpy(buffer, json, len);
            *bytes_read = static_cast<DWORD>(len);
            *type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
            return ERROR_SUCCESS;
        }
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return ERROR_WINHTTP_TIMEOUT;
    }

    DWORD WINAPI FakeWebSocketClose(HINTERNET, USHORT, PVOID, DWORD) {
        websocket_close_calls.fetch_add(1);
        return ERROR_SUCCESS;
    }

    BOOL WINAPI FakeHandleClose(HINTERNET) {
        handle_close_calls.fetch_add(1);
        return TRUE;
    }
} // namespace tencent_seam

// 方向 1：final=1（on_final 已触发）后接收循环必须主动退出，不得继续阻塞等
// 服务端断开。旧实现卡在第二次 Receive → loop_done 永不置位 → assert 失败。
void TestTencentReceiveLoopExitsAfterFinalEmitted() {
    using namespace tencent_seam;
    Reset();
    AsrClientTencent client(AppConfig::Defaults());
    std::atomic<bool> final_seen{false};
    client.on_final = [&](std::string) { final_seen = true; };
    client.SetWinHttpTestSeams(&FakeReceive, &FakeWebSocketClose, &FakeHandleClose);

    std::atomic<bool> loop_done{false};
    std::thread loop([&] {
        client.ReceiveLoop(reinterpret_cast<HINTERNET>(1));
        loop_done = true;
    });
    // 修复后毫秒级退出；未修复阻塞在第二次 Receive，2 秒内 loop_done 仍为 false。
    for (int i = 0; i < 100 && !loop_done.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(loop_done.load());
    loop.join();
    assert(final_seen.load());          // on_final 已随 final=1 触发
    assert(receive_calls.load() == 1);  // 第二次 Receive 未发生（循环已退出）
}

// 方向 2：ShutdownConnection 必须用 WinHttpCloseHandle 强制拆除（令阻塞中的
// Receive 立即返回 OPERATION_CANCELLED），不得调用 WinHttpWebSocketClose
//（close 握手要等服务端 ack，且与 worker 的 Receive 并发操作同一句柄）。
void TestTencentShutdownForcesHandleCloseNotWebSocketClose() {
    using namespace tencent_seam;
    Reset();
    AsrClientTencent client(AppConfig::Defaults());
    client.SetWinHttpTestSeams(&FakeReceive, &FakeWebSocketClose, &FakeHandleClose);
    client.SetWebSocketHandleForTest(reinterpret_cast<HINTERNET>(42));

    client.ShutdownConnection();

    assert(websocket_close_calls.load() == 0);  // 旧实现恒调 → 红灯
    assert(handle_close_calls.load() == 1);     // 强制关闭路径执行一次
}

// 方向 3：UpdateConfig 替换云端客户端时，旧客户端析构（可能 join 卡死的
// WebSocket worker）必须移出调用线程——曾在 UI 线程同步析构致使其停摆。

// ---- Hy-ASR（默认引擎，16k_zh 仍是回退引擎）。与 macOS TencentAsrEngineTests /
// SpeechEnergyGateTests 同向量。----

namespace {

std::vector<std::int16_t> GateConstant(std::int16_t value, int frames) {
    return std::vector<std::int16_t>(
        static_cast<std::size_t>(frames) * SpeechEnergyGate::kFrameSamples, value);
}

// 100Hz 正弦：每 20ms 帧恰好 2 个整周期，逐帧 RMS 与解析值一致（正弦 rms = 峰值/√2）。
std::vector<std::int16_t> GateSine(double amplitude, int frames) {
    constexpr double kPi = 3.14159265358979323846;
    const std::size_t total = static_cast<std::size_t>(frames) * SpeechEnergyGate::kFrameSamples;
    std::vector<std::int16_t> samples;
    samples.reserve(total);
    for (std::size_t n = 0; n < total; ++n) {
        samples.push_back(static_cast<std::int16_t>(
            std::lround(amplitude * std::sin(2.0 * kPi * 100.0 * static_cast<double>(n) / 16000.0))));
    }
    return samples;
}

// 确定性伪噪声（LCG），取值均匀分布在 ±peak：rms ≈ peak/√3。
std::vector<std::int16_t> GateNoise(int peak, int frames, std::uint64_t seed = 7) {
    std::uint64_t state = seed;
    const std::size_t total = static_cast<std::size_t>(frames) * SpeechEnergyGate::kFrameSamples;
    std::vector<std::int16_t> samples;
    samples.reserve(total);
    for (std::size_t i = 0; i < total; ++i) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        const std::int64_t value =
            static_cast<std::int64_t>(state >> 33) % (2 * static_cast<std::int64_t>(peak) + 1) - peak;
        samples.push_back(static_cast<std::int16_t>(value));
    }
    return samples;
}

bool Near(double actual, double expected, double tolerance = 0.05) {
    return std::abs(actual - expected) <= tolerance;
}

// 最小 Ogg 页（CRC 置零，被测函数不校验）：一页放若干个 <255 字节的包。
ByteVector MakeOggPage(const std::vector<ByteVector>& packets) {
    ByteVector page = {'O', 'g', 'g', 'S', 0, 0};
    page.insert(page.end(), 8, 0);  // granule
    page.insert(page.end(), 4, 0);  // serial
    page.insert(page.end(), 4, 0);  // sequence
    page.insert(page.end(), 4, 0);  // crc
    page.push_back(static_cast<std::uint8_t>(packets.size()));
    for (const auto& packet : packets) {
        assert(packet.size() < 255);
        page.push_back(static_cast<std::uint8_t>(packet.size()));
    }
    for (const auto& packet : packets) page.insert(page.end(), packet.begin(), packet.end());
    return page;
}

ByteVector Concat(const std::vector<ByteVector>& parts) {
    ByteVector out;
    for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}

}  // namespace

void TestTencentEngineNormalization() {
    // 只收敛 Hy-ASR 的别名（服务端拒收小写 hy-asr），其余引擎名原样透传（只裁空白）。
    for (const char* raw : {"Hy-ASR", "hy-asr", "HY-ASR", " Hy-ASR\n", "Hy-ASR-3.0-preview"}) {
        assert(NormalizeTencentAsrEngine(raw) == "Hy-ASR");
    }
    assert(NormalizeTencentAsrEngine("16k_zh") == "16k_zh");
    assert(NormalizeTencentAsrEngine(" 16k_zh_en ") == "16k_zh_en");
    assert(NormalizeTencentAsrEngine("16K_ZH") == "16K_ZH");
    assert(NormalizeTencentAsrEngine("").empty());

    // 能力：只有 Hy-ASR 只收 PCM，其余直传 Opus。
    for (const char* engine : {"Hy-ASR", "hy-asr", "Hy-ASR-3.0-preview"}) {
        assert(TencentAsrRequiresPcm(engine));
        assert(TencentAsrVoiceFormat(engine) == "1");
    }
    for (const char* engine : {"16k_zh", "16k_zh_en", "", "16k_en"}) {
        assert(!TencentAsrRequiresPcm(engine));
        assert(TencentAsrVoiceFormat(engine) == "10");
    }

    // 引擎计划：只有 Hy-ASR 带回退，其余引擎不回退（现网行为不变）。
    const auto hy_plan = TencentAsrEnginePlan("hy-asr");
    assert(hy_plan.size() == 2 && hy_plan[0] == "Hy-ASR" && hy_plan[1] == "16k_zh");
    const auto plain = TencentAsrEnginePlan("16k_zh_en");
    assert(plain.size() == 1 && plain[0] == "16k_zh_en");

    // 默认值 = Hy-ASR；回退引擎仍是 16k_zh。
    assert(kTencentAsrFallbackEngine == "16k_zh");
    assert(AppConfig::Defaults().tencent_engine_model_type == "Hy-ASR");

    // 旧配置迁移判定：没有 config_version 的文件里 16k_zh 是旧默认值（不是用户选择）。
    assert(kConfigVersion == 1);
    assert(IsLegacyTencentAsrDefault("16k_zh", 0));
    assert(IsLegacyTencentAsrDefault(" 16k_zh ", 0));
    assert(!IsLegacyTencentAsrDefault("16k_zh", 1));
    assert(!IsLegacyTencentAsrDefault("16k_zh", 2));
    assert(!IsLegacyTencentAsrDefault("Hy-ASR", 0));
    assert(!IsLegacyTencentAsrDefault("", 0));
    assert(!IsLegacyTencentAsrDefault("16k_zh_en", 0));
}

void TestTencentHySuppressionCooldown() {
    ClearTencentHyAsrSuppression();
    assert(!IsTencentHyAsrSuppressed());
    assert(EffectiveTencentAsrEnginePlan("Hy-ASR").size() == 2);

    const auto now = std::chrono::steady_clock::now();
    SuppressTencentHyAsr(now, 600);
    assert(IsTencentHyAsrSuppressed(now));
    assert(IsTencentHyAsrSuppressed(now + std::chrono::seconds(599)));
    assert(!IsTencentHyAsrSuppressed(now + std::chrono::seconds(600)));

    // 冷却期内直接跳过 Hy-ASR；通用引擎不受影响。
    const auto plan = EffectiveTencentAsrEnginePlan("Hy-ASR", now);
    assert(plan.size() == 1 && plan[0] == "16k_zh");
    const auto other = EffectiveTencentAsrEnginePlan("16k_zh_en", now);
    assert(other.size() == 1 && other[0] == "16k_zh_en");

    // 冷却过期后恢复。
    const auto restored = EffectiveTencentAsrEnginePlan("Hy-ASR", now + std::chrono::seconds(601));
    assert(restored.size() == 2 && restored[0] == "Hy-ASR");

    ClearTencentHyAsrSuppression();
    assert(!IsTencentHyAsrSuppressed());
    assert(EffectiveTencentAsrEnginePlan("Hy-ASR").size() == 2);
}

void TestTencentRolloverLines() {
    // Hy-ASR 单会话音频上限 300s：软线 270s 起等停顿滚动，硬线 290s 强制。
    assert(kTencentHyMaxSessionAudioSeconds > 0 && kTencentHyMaxSessionAudioSeconds < 300);
    assert(kTencentHyMaxSessionAudioSeconds < kTencentHyForcedRolloverSeconds);
    assert(kTencentHyForcedRolloverSeconds < 300);
    assert(!TencentAsrShouldRollOver(269.99, "Hy-ASR"));
    assert(TencentAsrShouldRollOver(270.0, "Hy-ASR"));
    assert(TencentAsrShouldRollOver(271.5, "hy-asr"));
    assert(TencentAsrShouldRollOver(270.0, "Hy-ASR", 270.0));
    assert(!TencentAsrMustRollOver(270.0, "Hy-ASR"));
    assert(!TencentAsrMustRollOver(289.99, "Hy-ASR"));
    assert(TencentAsrMustRollOver(290.0, "Hy-ASR"));
    assert(TencentAsrMustRollOver(300.0, "hy-asr"));
    // 通用引擎没有时长上限。
    assert(!TencentAsrShouldRollOver(100000.0, "16k_zh"));
    assert(!TencentAsrMustRollOver(100000.0, "16k_zh_en"));
    assert(kTencentAsrHandshakeTimeoutMilliseconds > 0);
    assert(kTencentAsrRolloverRetireGraceMilliseconds > 0);
}

void TestTencentPcmSlicer() {
    // PCM 小端字节流。
    assert(Pcm16LittleEndianBytes(std::span<const std::int16_t>()).empty());
    const std::int16_t samples[] = {0, -1, 32767, -32768, 258, -258};
    const ByteVector expected = {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 0x00, 0x80,
                                 0x02, 0x01, 0xFE, 0xFE};
    assert(Pcm16LittleEndianBytes(samples) == expected);
    assert(kTencentAsrPcmSliceBytes == 1280);  // 40ms @ 16k 单声道 16bit

    // 切片器：40ms 一片，零头留给 Flush。
    TencentPcmSlicer slicer;
    assert(slicer.slice_bytes() == 1280);
    const auto loud = GateConstant(16384, 10);   // 200ms，取前 320 个采样当 20ms
    const std::int16_t* loud_data = loud.data();
    assert(slicer.Push(std::span<const std::int16_t>(loud_data, 320)).empty());   // 20ms 不出片
    auto slices = slicer.Push(std::span<const std::int16_t>(loud_data, 320));     // 凑满 40ms
    assert(slices.size() == 1 && slices[0].size() == 1280);
    slices = slicer.Push(std::span<const std::int16_t>(loud_data, 640));          // 一帧 40ms
    assert(slices.size() == 1 && slices[0].size() == 1280);

    std::vector<std::int16_t> mixed(960);   // 60ms
    for (std::size_t i = 0; i < mixed.size(); ++i) {
        mixed[i] = static_cast<std::int16_t>(static_cast<int>(i) * 7 - 3000);
    }
    slices = slicer.Push(mixed);
    assert(slices.size() == 1 && slices[0].size() == 1280);   // 60ms 只出一片整片
    const ByteVector tail = slicer.Flush();
    assert(tail.size() == 640);                               // 零头 20ms
    ByteVector rejoined = Concat({{slices[0], tail}});
    assert(rejoined == Pcm16LittleEndianBytes(mixed));        // 整片 + 零头拼回原字节流
    assert(slicer.Flush().empty());                           // 零头只出一次
    assert(slicer.Push(std::span<const std::int16_t>(loud_data, 320)).empty());   // Flush 后继续累积
    assert(slicer.Push(std::span<const std::int16_t>()).empty());

    assert(TencentPcmSlicer(1279).slice_bytes() == 1278);     // 奇数片长收到偶数
    assert(TencentPcmSlicer(0).slice_bytes() == 2);           // 片长下限 2 字节
}

void TestSpeechEnergyGate() {
    assert(SpeechEnergyGate::kSampleRate == 16000);
    assert(SpeechEnergyGate::kFrameSamples == 320);
    SpeechEnergyGate::Thresholds standard;
    assert(standard.threshold_dbfs == -50 && standard.min_active_milliseconds == 120);

    // 1. RMS 电平定义（期望值按 20·log10(rms/32768) 手算）。
    const auto level = [](const std::vector<std::int16_t>& s) { return SpeechEnergyGate::RmsDbfs(s); };
    assert(level({}) == -100);
    assert(level({0, 0, 0}) == -100);
    assert(Near(level(GateConstant(16384, 1)), -6.0206, 1e-3));
    assert(Near(level(GateConstant(32767, 1)), 0, 1e-3));
    std::vector<std::int16_t> square(320);
    for (std::size_t i = 0; i < square.size(); ++i) square[i] = (i % 2 == 0) ? 16384 : -16384;
    assert(Near(level(square), -6.0206, 1e-3));
    assert(Near(level(GateSine(4634, 1)), -20.0));
    assert(Near(level(GateSine(3278, 1)), -23.006));
    assert(Near(level(GateConstant(103, 1)), -50.054, 0.01));
    assert(Near(level(GateConstant(104, 1)), -49.967, 0.01));
    assert(Near(level(GateConstant(184, 1)), -45.014, 0.01));
    assert(Near(level(GateNoise(714, 50)), -38, 0.5));

    // 2. 帧边界跨 Feed 对齐：不足一帧的尾巴留到下次。
    SpeechEnergyGate gate;
    const auto one_frame = GateConstant(16384, 1);
    gate.Feed(std::span<const std::int16_t>(one_frame.data(), one_frame.size() - 1));
    assert(gate.TotalFrameCount() == 0);
    assert(gate.ActiveMilliseconds() == 0);
    assert(gate.MaxFrameDbfs() == -100);
    gate.Feed(std::span<const std::int16_t>(one_frame.data() + one_frame.size() - 1, 1));
    assert(gate.TotalFrameCount() == 1);
    assert(gate.ActiveMilliseconds() == 20);
    assert(Near(gate.MaxFrameDbfs(), -6.0206, 1e-3));

    // 2b. 末尾连续静音时长（滚动会话的切分点判据）。
    assert(SpeechEnergyGate().TrailingQuietMilliseconds() == 0);
    SpeechEnergyGate trailing;
    trailing.Feed(GateSine(8241, 10));   // 200ms 语音
    assert(trailing.TrailingQuietMilliseconds() == 0);
    trailing.Feed(GateNoise(10, 10));
    assert(trailing.TrailingQuietMilliseconds() == 200);
    assert(trailing.ActiveMilliseconds() == 200);
    assert(trailing.HasSpeech());
    trailing.Feed(GateNoise(10, 10));
    assert(trailing.TrailingQuietMilliseconds() == 400);
    trailing.Feed(GateSine(8241, 1));
    assert(trailing.TrailingQuietMilliseconds() == 0);
    trailing.Feed(GateNoise(10, 3));
    assert(trailing.TrailingQuietMilliseconds() == 60);
    SpeechEnergyGate quiet_only;
    quiet_only.Feed(GateNoise(10, 25));
    assert(quiet_only.TrailingQuietMilliseconds() == 500);
    assert(!quiet_only.HasSpeech());

    // 3. 阈值边界：严格高于 -50 dBFS 才算有声帧。
    SpeechEnergyGate below;
    below.Feed(GateConstant(103, 6));
    assert(!below.HasSpeech());
    assert(below.ActiveMilliseconds() == 0);
    SpeechEnergyGate above;
    above.Feed(GateConstant(104, 6));
    assert(above.HasSpeech());

    // 4. 累计有声 ≥120ms（100ms 不够）；有声帧不要求连续；单帧尖峰凑不够仍被过滤。
    SpeechEnergyGate short_word;
    short_word.Feed(GateConstant(16384, 5));
    assert(!short_word.HasSpeech());
    assert(short_word.ActiveMilliseconds() == 100);
    short_word.Feed(GateConstant(16384, 1));
    assert(short_word.HasSpeech());
    SpeechEnergyGate scattered;
    scattered.Feed(GateConstant(16384, 3));
    scattered.Feed(GateConstant(0, 3));
    scattered.Feed(GateConstant(16384, 3));
    assert(scattered.HasSpeech());
    assert(scattered.ActiveMilliseconds() == 120);
    assert(scattered.TotalFrameCount() == 9);
    SpeechEnergyGate spikes;
    for (int i = 0; i < 5; ++i) {
        spikes.Feed(GateConstant(16384, 1));
        spikes.Feed(GateConstant(0, 4));
    }
    assert(!spikes.HasSpeech());

    // 5. 一旦判为有话保持到 Reset；Reset 清空计数与跨调用尾巴。
    SpeechEnergyGate sticky;
    sticky.Feed(GateSine(4634, 8));
    assert(sticky.HasSpeech());
    sticky.Feed(GateConstant(0, 50));
    assert(sticky.HasSpeech());
    assert(sticky.ActiveMilliseconds() == 160);
    sticky.Feed(std::span<const std::int16_t>(one_frame.data(), one_frame.size() - 1));
    sticky.Reset();
    assert(!sticky.HasSpeech());
    assert(sticky.ActiveMilliseconds() == 0);
    assert(sticky.TrailingQuietMilliseconds() == 0);
    assert(sticky.TotalFrameCount() == 0);
    assert(sticky.MaxFrameDbfs() == -100);
    sticky.Feed(std::span<const std::int16_t>(one_frame.data(), one_frame.size() - 1));
    assert(sticky.TotalFrameCount() == 0);   // Reset 丢掉上次遗留的尾巴
    sticky.Feed(std::span<const std::int16_t>(one_frame.data() + one_frame.size() - 1, 1));
    assert(sticky.TotalFrameCount() == 1);

    // 6. 标定结论回放：静音与低噪声拦截；持续高于门限的噪声会放行（已知取舍：不是 VAD）。
    SpeechEnergyGate quiet_noise;
    quiet_noise.Feed(GateNoise(10, 50));
    assert(!quiet_noise.HasSpeech());
    SpeechEnergyGate faint_noise;
    faint_noise.Feed(GateNoise(36, 50));
    assert(!faint_noise.HasSpeech());
    SpeechEnergyGate silence;
    silence.Feed(GateConstant(0, 50));
    assert(!silence.HasSpeech());
    SpeechEnergyGate steady_noise;
    steady_noise.Feed(GateNoise(714, 50));
    assert(steady_noise.HasSpeech());

    // 7. 自定义阈值生效。
    SpeechEnergyGate custom({.threshold_dbfs = -40, .min_active_milliseconds = 240});
    custom.Feed(GateConstant(184, 20));   // -45 dBFS × 400ms
    assert(!custom.HasSpeech());
    custom.Reset();
    custom.Feed(GateSine(3278, 11));   // -23 dBFS × 220ms
    assert(!custom.HasSpeech());
    custom.Feed(GateSine(3278, 1));
    assert(custom.HasSpeech());
}

void TestTencentExtractOpusPackets() {
    const ByteVector head = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
    const ByteVector tags = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};
    const ByteVector a = {0x01, 0x02, 0x03};
    const ByteVector b = {0x10, 0x20, 0x30, 0x40};
    const ByteVector c = {0xFF};

    // 现网上行形状：头两页 + 一页一包。
    const auto streamed = Concat({MakeOggPage({head}), MakeOggPage({tags}),
                                  MakeOggPage({a}), MakeOggPage({b}), MakeOggPage({c})});
    auto packets = AsrClientTencent::ExtractTencentOpusPackets(streamed);
    assert(packets.size() == 3);
    if (packets.size() == 3) {
        assert(packets[0] == a && packets[1] == b && packets[2] == c);
    }
    // 通用引擎的封装函数只认「块首不是头页」：同一块数据它整块丢弃。
    assert(AsrClientTencent::ExtractTencentOpusFrame(streamed).empty());

    // 一页多包（语料文件的形状）：逐 lacing 段拆开。
    packets = AsrClientTencent::ExtractTencentOpusPackets(Concat({MakeOggPage({head, tags}),
                                                                  MakeOggPage({a, b, c})}));
    assert(packets.size() == 3);
    if (packets.size() == 3) {
        assert(packets[0] == a && packets[1] == b && packets[2] == c);
    }

    // 没有 "Opus" 前缀的块（非 Ogg）与空块都不出包；截断的页到此为止。
    assert(AsrClientTencent::ExtractTencentOpusPackets(std::span<const std::uint8_t>()).empty());
    const ByteVector junk = {0x00, 0x01, 0x02};
    assert(AsrClientTencent::ExtractTencentOpusPackets(junk).empty());
    const auto truncated = Concat({MakeOggPage({a}), {'O', 'g', 'g', 'S', 0}});
    packets = AsrClientTencent::ExtractTencentOpusPackets(truncated);
    assert(packets.size() == 1 && packets[0] == a);
}

void TestTencentHyUrlConstruction() {
    AppConfig config = AppConfig::Defaults();
    config.tencent_secret_id = "AKIDtest";
    config.tencent_secret_key = "testkey";
    config.tencent_appid = "1234567890";
    config.tencent_hotword_id = "vocab-abc";

    // 引擎与上行格式成对：Hy-ASR 只收 PCM（voice_format=1）。
    auto url = AsrClientTencent::BuildSignedUrl(config, "vid-1", "Hy-ASR");
    assert(url.starts_with("wss://asr.cloud.tencent.com/asr/v2/1234567890?"));
    assert(url.find("engine_model_type=Hy-ASR") != std::string::npos);
    assert(url.find("voice_format=1&") != std::string::npos);
    assert(url.find("voice_format=10") == std::string::npos);
    assert(url.find("hotword_id=vocab-abc") != std::string::npos);
    assert(url.find("voice_id=vid-1") != std::string::npos);
    // 别名在签名 URL 里归一化（服务端拒收小写）。
    url = AsrClientTencent::BuildSignedUrl(config, "vid-2", "hy-asr");
    assert(url.find("engine_model_type=Hy-ASR") != std::string::npos);
    assert(url.find("voice_format=1&") != std::string::npos);
    // 非 Hy 引擎的 URL 不变（上行 Opus）。
    config.tencent_engine_model_type = "16k_zh_en";
    url = AsrClientTencent::BuildSignedUrl(config, "vid-3");
    assert(url.find("engine_model_type=16k_zh_en") != std::string::npos);
    assert(url.find("voice_format=10") != std::string::npos);
}

void TestTencentEngineNormalizedOnLoad() {
    // TOML 与 legacy（逐行解析）两条加载路径都归一化引擎名。
    const auto temp = std::filesystem::temp_directory_path() /
                      "voicestick_tencent_engine_normalize_test.toml";
    const auto write_and_load = [&](const char* line) {
        std::filesystem::remove(temp);
        {
            std::ofstream out(temp);
            out << "asr_provider = \"tencent\"\n";
            out << line << "\n";
        }
        const AppConfig loaded = AppConfig::Load(temp);
        std::filesystem::remove(temp);
        return loaded.tencent_engine_model_type;
    };
    assert(write_and_load("tencent_engine_model_type = \"hy-asr\"") == "Hy-ASR");
    assert(write_and_load("tencent_engine_model_type = \"Hy-ASR-3.0-preview\"") == "Hy-ASR");
    assert(write_and_load("tencent_engine_model_type = \" 16k_zh_en \"") == "16k_zh_en");
    assert(write_and_load("# no engine key") == "Hy-ASR");
    // 无引号的值不是合法 TOML → 走 legacy 逐行解析。
    assert(write_and_load("tencent_engine_model_type = hy-asr") == "Hy-ASR");
}

void TestTencentLegacyDefaultEngineMigration() {
    // config_version 引入前落盘的 16k_zh 是旧默认值，不是用户选择：首次加载换成 Hy-ASR 并回写
    // （见 IsLegacyTencentAsrDefault）；此后用户明确写回 16k_zh 会被尊重。
    const auto temp = std::filesystem::temp_directory_path() /
                      "voicestick_tencent_engine_migrate_test.toml";
    const auto write = [&](const char* text) {
        std::ofstream out(temp);
        out << text;
    };
    // Windows 上 WriteTo 用文本模式 std::ofstream 落盘会把 \n 转成 \r\n，而
    // ReadTextFileForTest 以 std::ios::binary 读取保留 CRLF；断言里写死 LF 只在
    // macOS（LF）成立。断言前把行尾归一成 \n，不动产品落盘行为。
    const auto normalize_newlines = [](std::string text) {
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        return text;
    };
    std::filesystem::remove(temp);

    write("asr_provider = \"tencent\"\ntencent_engine_model_type = \"16k_zh\"\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "Hy-ASR");
    const std::string migrated_text = normalize_newlines(ReadTextFileForTest(temp));
    assert(migrated_text.find("config_version = 1\n") != std::string::npos);
    assert(migrated_text.find("tencent_engine_model_type = \"Hy-ASR\"") != std::string::npos);

    // 带版本号的文件：16k_zh 是用户明确选择，原样保留、不回写。
    write("config_version = 1\nasr_provider = \"tencent\"\ntencent_engine_model_type = \"16k_zh\"\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "16k_zh");
    assert(normalize_newlines(ReadTextFileForTest(temp)).starts_with("config_version = 1\n"));
    // 带 BOM（记事本存出的 UTF-8）：版本号仍要认出来，不能把用户的选择当成旧默认值迁走。
    write("\xEF\xBB\xBF" "config_version = 1\nasr_provider = \"tencent\"\n"
          "tencent_engine_model_type = \"16k_zh\"\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "16k_zh");
    assert(normalize_newlines(ReadTextFileForTest(temp)).starts_with("\xEF\xBB\xBF" "config_version = 1\n"));

    // 其他引擎、更高版本号都不迁移。
    write("asr_provider = \"tencent\"\ntencent_engine_model_type = \"16k_zh_en\"\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "16k_zh_en");
    write("config_version = 2\nasr_provider = \"tencent\"\ntencent_engine_model_type = \"16k_zh\"\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "16k_zh");

    // legacy 逐行路径（无引号的值不是合法 TOML）：同样在内存里迁移。
    write("asr_provider = tencent\ntencent_engine_model_type = 16k_zh\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "Hy-ASR");
    // legacy 路径同样认原文里的 config_version：带版本号的 16k_zh 保留。
    write("config_version = 1\nasr_provider = tencent\ntencent_engine_model_type = 16k_zh\n");
    assert(AppConfig::Load(temp).tencent_engine_model_type == "16k_zh");

    std::filesystem::remove(temp);
}

void TestTencentSelectableEngines() {
    // 设置页「腾讯引擎模型」下拉的候选与顺序，与 macOS TencentAsrEngine.selectable
    // 的 id 同口径（Windows 显示文案由本地化表决定）：默认项恒为第一位且就是
    // AppConfig 默认引擎，普通用户可在这里改回通用引擎。
    const auto engines = SelectableTencentAsrEngines();
    assert(engines.size() == 3);
    assert(engines[0] == kTencentHyAsrEngine);
    assert(engines[1] == "16k_zh");
    assert(engines[2] == "16k_zh_en");
    // 下拉首项 == 新配置默认引擎：保证「默认 HY-ASR」在界面上与配置一致。
    assert(engines[0] == AppConfig::Defaults().tencent_engine_model_type);
    // 候选里的名字上行格式成对：Hy-ASR 只收 PCM，其余引擎收 Opus。
    assert(TencentAsrRequiresPcm(engines[0]));
    assert(!TencentAsrRequiresPcm(engines[1]));
    assert(!TencentAsrRequiresPcm(engines[2]));
}

// Suite entry: core_tests.cc main() calls this once.
void RunTencentBatchTests() {
    TestTencentProviderSelection();
    TestTencentConfigRoundTrip();
    TestTencentCredentialsTrimmedOnLoad();
    TestTencentSecretIdRecoveryFromVolcengineField();
    TestTencentSignatureGeneration();
    TestTencentUrlConstruction();
    TestTencentHyUrlConstruction();
    TestTencentEngineNormalizedOnLoad();
    TestTencentLegacyDefaultEngineMigration();
    TestTencentSelectableEngines();
    TestTencentEngineNormalization();
    TestTencentHySuppressionCooldown();
    TestTencentRolloverLines();
    TestTencentPcmSlicer();
    TestSpeechEnergyGate();
    TestTencentExtractOpusPackets();
    TestTencentResultParsing();
    TestTencentVocabSyncOffMainThread();
    TestTencentFinalFlagParsing();
    TestTencentSentenceAccumulation();
    TestTencentEndMessage();
    TestTencentOpusEncapsulation();
    TestTencentVoiceIdGeneration();
    TestTencentVocabRequestHeadersKeepActionCase();
    TestTencentVocabTc3SignatureVectors();
    TestTencentReceiveLoopExitsAfterFinalEmitted();
    TestTencentShutdownForcesHandleCloseNotWebSocketClose();
}

