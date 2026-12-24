#include "remote_desktop_clipboard.h"

#include "utf8_grapheme.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>

namespace voicestick {
namespace {

std::string AsciiLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char ch : text) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

bool ContainsAny(std::string_view lowered, std::initializer_list<std::string_view> fragments) {
    return std::any_of(fragments.begin(), fragments.end(), [&](std::string_view fragment) {
        return lowered.find(fragment) != std::string_view::npos;
    });
}

}  // namespace

bool IsRemoteDesktopViewerProcess(std::string_view process_name) {
    if (process_name.empty()) return false;
    const std::string lowered = AsciiLower(process_name);
    // 与 macOS 同源词表 + Windows 实际可执行名（mstsc/sunlogin/splashtop/...）。
    return ContainsAny(lowered, {"todesk", "anydesk", "rustdesk", "teamviewer",
                                "sunlogin", "mstsc", "rdclient", "splashtop",
                                "vncviewer", "winvnc", "vmware", "virtualbox",
                                "parallels"});
}

int RemoteDesktopSettleDelayMs(std::string_view process_name) {
    return IsRemoteDesktopViewerProcess(process_name) ? kRemoteDesktopSettleDelayMs : 0;
}

int RemoteDesktopRestoreDelayMs(std::string_view process_name) {
    return IsRemoteDesktopViewerProcess(process_name) ? kRemoteDesktopRestoreDelayMs : 200;
}

int RemoteDesktopPairSymbolCaretDelayMs(std::string_view process_name) {
    return kRemoteDesktopPairSymbolCaretBaseDelayMs + RemoteDesktopSettleDelayMs(process_name);
}

namespace {

VoiceEditFieldState BaseProbedState(std::string_view text) {
    const std::string normalized = NormalizeVoiceEditLineBreaks(text);
    VoiceEditFieldState state;
    state.readable = true;
    state.selection_collapsed = true;
    state.caret_at_end = true;
    state.tail_text = normalized;
    state.tail_utf16_length = utf8::Utf16Length(normalized);
    state.full_text = normalized;
    state.full_utf16_length = state.tail_utf16_length;
    state.caret_tail_utf16 = state.tail_utf16_length;
    state.caret_abs_utf16 = state.full_utf16_length;
    return state;
}

}  // namespace

VoiceEditFieldState RemoteDesktopProbedFieldState(std::string_view text) {
    return BaseProbedState(text);
}

VoiceEditFieldState RemoteDesktopSelectedFieldState(std::string_view text) {
    VoiceEditFieldState state = BaseProbedState(text);
    state.selection_collapsed = false;  // Windows state 只有 bool；false = 有选区。
    return state;
}

}  // namespace voicestick
