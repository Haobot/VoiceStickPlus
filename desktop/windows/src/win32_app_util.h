#pragma once
// N7 cut3：win32_app.cc 拆分共享层——尾段（设备偏好/覆盖层/托盘域）方法所用
// 的文件级助手迁入本头（匿名 ns 每 TU 内部链接零 ODR）；preamble 逐字沿用原文件。
#include "win32_app.h"

#include "asr_client_win.h"
#include "asr_client_tencent.h"
#include "ble_central_win.h"
#include "hotword_extractor.h"
#include "hotword_selector.h"  // ValidateHotword（B14 统一口径）
#include "license_runtime.h"
#include "local_asr_client_win.h"
#include "machine_guid_win.h"
#ifdef VOICESTICK_LOCAL_REFINE_ENABLED
#include "llama_cpp_engine.h"
#include "local_refinement_client.h"
#endif
#include "localization.h"
#include "log.h"
#include "mic_mode_hotkey.h"
#include "push_to_talk_key.h"
#include "resource.h"
#include "wasapi_mic_capture.h"

#include <Shellapi.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <winsparkle.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace voicestick {
namespace {
constexpr UINT kTrayIconId = 1;

void LogLine(std::string_view message) {
    voicestick::LogApp(message);
}

std::wstring Utf16FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

std::string Utf8FromUtf16(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length, nullptr, nullptr);
    return out;
}

std::string FormatUtf8(std::string text, std::initializer_list<std::string> values) {
    for (const auto& value : values) {
        const auto pos = text.find("%s");
        if (pos == std::string::npos) break;
        text.replace(pos, 2, value);
    }
    return text;
}

// 拉起 VoiceStickFlash.exe（COM 口固件烧录工具）：与 VoiceStick.exe 同级目录，
// 开发构建在 build-x64，MSI 安装在 INSTALLFOLDER。未安装时给出明确提示。
void LaunchFlashToolExe(HWND owner) {
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    if (length == 0) return;
    path.resize(length);
    const auto flash_exe = std::filesystem::path(path).parent_path() / L"VoiceStickFlash.exe";
    std::error_code ec;
    if (!std::filesystem::exists(flash_exe, ec)) {
        MessageBoxW(owner,
                    L"未找到 VoiceStickFlash.exe（应与 VoiceStick.exe 同目录）。\n"
                    L"MSI 安装版自带该工具；便携版暂不包含。",
                    L"VoiceStick", MB_OK | MB_ICONWARNING);
        return;
    }
    ShellExecuteW(owner, L"open", flash_exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// JS 字符串字面量转义（JSON 兼容：反斜杠/引号/控制字符；路径按 UTF-8 写出）
std::string JsEscape(std::wstring_view text) {
    std::string utf8 = Utf8FromUtf16(text);
    std::string out;
    out.reserve(utf8.size() + 8);
    for (const char c : utf8) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out += c;
            }
        }
    }
    return out;
}

// 打开语料标记工具：内嵌 RCDATA 页面释放到 %LOCALAPPDATA%\VoiceStick 后经默认浏览器打开。
// 音频不打包：每次打开时递归扫描调试音频目录生成 corpus_marker_data.js 清单
// （文件名 -> file:// URL），页面按核对好的映射（AUDIO_MAP）从清单解析语音，
// 文件缺失时对应句子的麦克风按钮自动隐藏。
void LaunchCorpusTool(HWND owner, const std::filesystem::path& debug_audio_dir) {
    HMODULE module = GetModuleHandleW(nullptr);
    // 工程未定义 UNICODE，RT_RCDATA 是 ANSI 宏；RCDATA 类型 ID 恒为 10，用宽版宏。
    const HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(IDR_CORPUS_MARKER_HTML), MAKEINTRESOURCEW(10));
    const HGLOBAL handle = res ? LoadResource(module, res) : nullptr;
    const void* data = handle ? LockResource(handle) : nullptr;
    const DWORD size = handle ? SizeofResource(module, res) : 0;
    if (data == nullptr || size == 0) {
        MessageBoxW(owner, L"未找到内嵌的语料标记工具页面资源。", L"VoiceStick",
                    MB_OK | MB_ICONWARNING);
        return;
    }

    wchar_t local_appdata[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_appdata, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    const std::filesystem::path tool_dir = std::filesystem::path(local_appdata) / L"VoiceStick";
    std::error_code ec;
    std::filesystem::create_directories(tool_dir, ec);
    if (ec) return;
    const auto html_path = tool_dir / L"corpus_marker.html";
    {
        std::ofstream out(html_path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return;
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    // 递归扫描调试音频目录（调试音频按分类落在子目录里，如 <dir>\None\xxx.ogg）
    std::map<std::wstring, std::wstring> audio_by_name;
    if (!debug_audio_dir.empty()) {
        for (std::filesystem::recursive_directory_iterator it(debug_audio_dir,
                 std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec) || ec) { ec.clear(); continue; }
            if (_wcsicmp(it->path().extension().c_str(), L".ogg") != 0) continue;
            std::wstring url = it->path().wstring();
            std::replace(url.begin(), url.end(), L'\\', L'/');
            audio_by_name.emplace(it->path().filename().wstring(), L"file:///" + url);
        }
        ec.clear();
    }
    std::string manifest = "// 由 VoiceStick 自动生成：调试音频目录文件清单（勿手改）\nwindow.CORPUS_AUDIO = {\n";
    for (const auto& [name, url] : audio_by_name) {
        manifest += "  \"" + JsEscape(name) + "\": \"" + JsEscape(url) + "\",\n";
    }
    manifest += "};\n";
    {
        std::ofstream out(tool_dir / L"corpus_marker_data.js", std::ios::binary | std::ios::trunc);
        if (out.is_open()) out.write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
    }

    LogLine("corpus marker tool opened: html=" + Utf8FromUtf16(html_path.wstring())
            + " audio_files=" + std::to_string(audio_by_name.size()));
    ShellExecuteW(owner, L"open", html_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

}
} // namespace voicestick
