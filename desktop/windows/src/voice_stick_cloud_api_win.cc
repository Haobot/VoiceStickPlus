#include "voice_stick_cloud_api_win.h"

#include "cJSON.h"

#include <Windows.h>
#include <Winhttp.h>
#include <combaseapi.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace voicestick {

namespace {

std::string Trim(std::string value) {
    auto is_space = [](unsigned char ch) { return std::isspace(ch) != 0; };
    value.erase(value.begin(), std::find_if_not(value.begin(), value.end(), is_space));
    value.erase(std::find_if_not(value.rbegin(), value.rend(), is_space).base(), value.end());
    return value;
}

bool StartsWithScheme(std::string_view text, std::string_view scheme) {
    return text.size() >= scheme.size() &&
           std::equal(scheme.begin(), scheme.end(), text.begin(), [](char lhs, char rhs) {
               return std::tolower(static_cast<unsigned char>(lhs)) ==
                      std::tolower(static_cast<unsigned char>(rhs));
           });
}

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

std::optional<std::wstring> ApplyUrlFromWebSocketUrl(const std::string& websocket_url) {
    // C7：申请 api_key 的请求只允许 TLS——原实现把 ws:// 映射成 http:// 并放行
    // http://，device_id 与下发的 api_key 会在明文链路上传输，可被中间人窃取/伪造。
    const auto trimmed = Trim(websocket_url);
    const auto http_url = SecureHttpUrlFromWebSocketUrl(trimmed);
    if (!http_url) return std::nullopt;

    auto wide = Utf16FromUtf8(*http_url);
    if (wide.empty()) return std::nullopt;

    URL_COMPONENTSW components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &components)) return std::nullopt;

    std::wstring apply_url;
    apply_url.assign(components.lpszScheme, components.dwSchemeLength);
    apply_url += L"://";
    apply_url.append(components.lpszHostName, components.dwHostNameLength);
    if ((components.nScheme == INTERNET_SCHEME_HTTP && components.nPort != INTERNET_DEFAULT_HTTP_PORT) ||
        (components.nScheme == INTERNET_SCHEME_HTTPS && components.nPort != INTERNET_DEFAULT_HTTPS_PORT)) {
        apply_url += L":";
        apply_url += std::to_wstring(components.nPort);
    }
    apply_url += L"/voicestick/api-key/apply";
    return apply_url;
}

void AddHeader(HINTERNET request, std::string_view header) {
    const auto wide = Utf16FromUtf8(std::string(header) + "\r\n");
    WinHttpAddRequestHeaders(request, wide.c_str(), static_cast<DWORD>(wide.size()),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
}

std::string LastErrorText() {
    return "WinHTTP error " + std::to_string(GetLastError());
}

DWORD QueryStatusCode(HINTERNET request) {
    DWORD status_code = 0;
    DWORD size = sizeof(status_code);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code,
                             &size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return 0;
    }
    return status_code;
}

std::string ReadResponseBody(HINTERNET request) {
    std::string body;
    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
        chunk.resize(read);
        body += chunk;
    }
    return body;
}

std::string JsonString(cJSON* object, const char* key) {
    auto* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(item) || item->valuestring == nullptr) return {};
    return item->valuestring;
}

std::string JsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char ch : text) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

struct CloudHttpResponse {
    DWORD status_code = 0;
    std::string body;
    std::string error;
};

CloudHttpResponse PostJson(const std::wstring& url, const std::string& payload,
                           const std::string& api_key) {
    CloudHttpResponse response;
    URL_COMPONENTSW components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components)) {
        response.error = "Invalid VoiceStick Cloud URL.";
        return response;
    }

    HINTERNET session = WinHttpOpen(L"VoiceStick/Windows",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS,
                                    0);
    if (!session) {
        response.error = "Failed to start VoiceStick Cloud request: " + LastErrorText();
        return response;
    }
    WinHttpSetTimeouts(session, 5000, 5000, 5000, 10000);

    std::wstring host(components.lpszHostName, components.dwHostNameLength);
    HINTERNET connect = WinHttpConnect(session, host.c_str(), components.nPort, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        response.error = "Failed to connect VoiceStick Cloud: " + LastErrorText();
        return response;
    }

    std::wstring path(components.lpszUrlPath, components.dwUrlPathLength);
    if (components.dwExtraInfoLength > 0) {
        path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }
    const DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"POST", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        response.error = "Failed to create VoiceStick Cloud request: " + LastErrorText();
        return response;
    }
    WinHttpSetTimeouts(request, 5000, 5000, 5000, 10000);
    AddHeader(request, "Content-Type: application/json; charset=utf-8");
    AddHeader(request, "Accept: application/json");
    if (!api_key.empty()) AddHeader(request, "Authorization: Bearer " + api_key);

    const BOOL sent = WinHttpSendRequest(
        request,
        WINHTTP_NO_ADDITIONAL_HEADERS,
        0,
        const_cast<char*>(payload.data()),
        static_cast<DWORD>(payload.size()),
        static_cast<DWORD>(payload.size()),
        0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        response.error = "VoiceStick Cloud request failed: " + LastErrorText();
        return response;
    }

    response.status_code = QueryStatusCode(request);
    response.body = ReadResponseBody(request);
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return response;
}

} // namespace

VoiceStickCloudApplyResult ApplyVoiceStickCloudTrialApiKey(
    const std::string& cloud_websocket_url,
    const std::string& device_id) {
    VoiceStickCloudApplyResult result;
    const auto apply_url = ApplyUrlFromWebSocketUrl(cloud_websocket_url);
    if (!apply_url.has_value()) {
        result.error = "Invalid VoiceStick Cloud URL.";
        return result;
    }

    const std::string payload = device_id.empty()
                                    ? "{}"
                                    : "{\"device_id\":\"" + JsonEscape(device_id) + "\"}";
    auto response = PostJson(*apply_url, payload, {});
    if (!response.error.empty()) {
        result.error = std::move(response.error);
        return result;
    }

    const DWORD status_code = response.status_code;
    const auto& body = response.body;
    auto* root = cJSON_ParseWithLength(body.data(), body.size());
    if (root) {
        result.api_key = JsonString(root, "api_key");
        result.url = JsonString(root, "url");
        // C7：结果链接随后由调用方 ShellExecute 打开，只放行 https://——
        // 明文或非 http scheme（file:// 等）在响应被篡改时会被直接执行。
        if (!result.url.empty() && !IsHttpsUrl(result.url)) {
            result.error = "VoiceStick Cloud returned a non-https url; refused.";
            result.url.clear();
        }
        const auto message = JsonString(root, "message");
        const auto error = JsonString(root, "error");
        cJSON_Delete(root);
        if (result.ok()) return result;
        if (!message.empty()) result.error = message;
        if (result.error.empty() && !error.empty()) result.error = error;
    }

    if (result.error.empty()) {
        result.error = status_code >= 400
                           ? "VoiceStick Cloud request failed: HTTP " + std::to_string(status_code)
                           : "VoiceStick Cloud returned an invalid response.";
    }
    return result;
}

VoiceStickFeedbackResult SubmitVoiceStickCloudFeedback(
    const std::string& cloud_websocket_url,
    const std::string& api_key,
    const VoiceStickFeedback& feedback) {
    VoiceStickFeedbackResult result;
    const std::string content = Trim(feedback.content);
    if (content.empty()) {
        result.error = "Feedback content is empty.";
        return result;
    }
    const auto endpoint = VoiceStickCloudApiUrl(cloud_websocket_url, "/voicestick/feedback");
    if (!endpoint) {
        result.error = "Invalid VoiceStick Cloud URL.";
        return result;
    }
    const auto wide_url = Utf16FromUtf8(*endpoint);
    if (wide_url.empty()) {
        result.error = "Invalid VoiceStick Cloud URL.";
        return result;
    }

    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        result.error = "Failed to create feedback request ID.";
        return result;
    }
    char request_id[37]{};
    std::snprintf(request_id, sizeof(request_id),
                  "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  guid.Data1, guid.Data2, guid.Data3,
                  guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
                  guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);

    std::time_t now = std::time(nullptr);
    std::tm utc{};
    char client_time[32]{};
    if (gmtime_s(&utc, &now) == 0) {
        std::strftime(client_time, sizeof(client_time), "%Y-%m-%dT%H:%M:%SZ", &utc);
    }

    cJSON* root = cJSON_CreateObject();
    if (!root) {
        result.error = "Failed to build feedback request.";
        return result;
    }
    cJSON_AddNumberToObject(root, "schema_version", 1);
    cJSON_AddStringToObject(root, "request_id", request_id);
    cJSON_AddStringToObject(root, "content", content.c_str());
    cJSON_AddStringToObject(root, "device_id", feedback.device_id.c_str());
    cJSON_AddStringToObject(root, "app_version", feedback.app_version.c_str());
    cJSON_AddStringToObject(root, "firmware_version", feedback.firmware_version.c_str());
    cJSON_AddStringToObject(root, "platform", "windows");
    cJSON_AddStringToObject(root, "client_time", client_time);
    char* printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        result.error = "Failed to build feedback request.";
        return result;
    }
    const std::string payload(printed);
    cJSON_free(printed);

    auto response = PostJson(wide_url, payload, api_key);
    if (!response.error.empty()) {
        result.error = std::move(response.error);
        return result;
    }

    cJSON* response_json = response.body.empty()
                               ? nullptr
                               : cJSON_ParseWithLength(response.body.data(), response.body.size());
    if (response.status_code >= 200 && response.status_code < 300) {
        result.accepted = true;
        if (response_json) result.feedback_id = JsonString(response_json, "id");
        cJSON_Delete(response_json);
        return result;
    }
    if (response_json) {
        result.error = JsonString(response_json, "message");
        if (result.error.empty()) result.error = JsonString(response_json, "error");
        cJSON_Delete(response_json);
    }
    if (result.error.empty()) {
        result.error = "VoiceStick Cloud request failed: HTTP " +
                       std::to_string(response.status_code);
    }
    return result;
}

} // namespace voicestick
