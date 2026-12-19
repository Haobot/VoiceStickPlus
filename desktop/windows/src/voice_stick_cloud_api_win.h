#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace voicestick {

// C7：云/ASR 链路 URL **只接受 TLS**——wss:// 映射为 https://、https:// 原样接受；
// ws:// 与 http://（明文）以及其余 scheme 一律拒绝（返回 nullopt）。api_key 与试用
// 凭据经此链路传输，明文等于把凭据放到网络上。配套的「设备证明」仍是待办（backlog C7b）。
// 头文件内联实现：core 单测可直接覆盖该策略，无需链接外壳层 .cc。
inline std::optional<std::string> SecureHttpUrlFromWebSocketUrl(const std::string& url) {
    if (url.compare(0, 6, "wss://") == 0) return "https://" + url.substr(6);
    if (url.compare(0, 8, "https://") == 0) return url;
    return std::nullopt;
}

// C7：响应里的结果链接随后被 ShellExecute 打开——只放行 https://，
// 防止明文链接或非 http scheme（file:// 等）在响应被篡改时被执行。
inline bool IsHttpsUrl(const std::string& url) {
    return url.compare(0, 8, "https://") == 0;
}

struct VoiceStickCloudApplyResult {
    std::string api_key;
    std::string url;
    std::string error;

    bool ok() const { return !api_key.empty() || !url.empty(); }
};

// 云端业务接口统一位于源站根路径，丢弃 ASR WebSocket 的路径与查询部分。
inline std::optional<std::string> VoiceStickCloudApiUrl(
    const std::string& cloud_websocket_url, std::string_view api_path) {
    const auto https_url = SecureHttpUrlFromWebSocketUrl(cloud_websocket_url);
    if (!https_url || api_path.empty() || api_path.front() != '/') return std::nullopt;
    constexpr std::string_view scheme_separator = "://";
    const auto authority = https_url->find(scheme_separator);
    if (authority == std::string::npos) return std::nullopt;
    const auto path = https_url->find('/', authority + scheme_separator.size());
    return https_url->substr(0, path) + std::string(api_path);
}

VoiceStickCloudApplyResult ApplyVoiceStickCloudTrialApiKey(
    const std::string& cloud_websocket_url,
    const std::string& device_id);

struct VoiceStickFeedback {
    std::string content;
    std::string device_id;
    std::string app_version;
    std::string firmware_version;
};

struct VoiceStickFeedbackResult {
    bool accepted = false;
    std::string feedback_id;
    std::string error;
};

VoiceStickFeedbackResult SubmitVoiceStickCloudFeedback(
    const std::string& cloud_websocket_url,
    const std::string& api_key,
    const VoiceStickFeedback& feedback);

} // namespace voicestick
