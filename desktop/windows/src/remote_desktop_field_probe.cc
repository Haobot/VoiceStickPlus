#include "remote_desktop_field_probe.h"

#include "key_spec.h"
#include "remote_desktop_clipboard.h"
#include "voice_stick_coordinator.h"

#include <Windows.h>

#include <string>
#include <string_view>

namespace voicestick {
namespace {

constexpr DWORD kSelectionCopyTimeoutMs = 100;
constexpr DWORD kFieldCopyTimeoutMs = 600;
constexpr DWORD kClipboardPollMs = 10;

std::string Utf8FromWide(const wchar_t* text, std::size_t length) {
    if (text == nullptr || length == 0) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length),
                                           nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), bytes,
                        nullptr, nullptr);
    return out;
}

std::optional<std::string> ReadClipboardTextUtf8() {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(kClipboardPollMs);
            continue;
        }
        HANDLE handle = GetClipboardData(CF_UNICODETEXT);
        if (handle == nullptr) {
            CloseClipboard();
            return std::nullopt;
        }
        const auto* text = static_cast<const wchar_t*>(GlobalLock(handle));
        if (text == nullptr) {
            CloseClipboard();
            return std::nullopt;
        }
        const std::string out = Utf8FromWide(text, wcslen(text));
        GlobalUnlock(handle);
        CloseClipboard();
        return out;
    }
    return std::nullopt;
}

std::optional<std::string> WaitForClipboardTextChange(DWORD sequence_before,
                                                       DWORD timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        if (GetClipboardSequenceNumber() != sequence_before) {
            if (auto text = ReadClipboardTextUtf8()) return text;
        }
        Sleep(kClipboardPollMs);
    }
    return std::nullopt;
}

class RemoteDesktopFieldProbeWin final : public IRemoteDesktopFieldProbe {
public:
    explicit RemoteDesktopFieldProbeWin(InputInjector* input_injector)
        : input_injector_(input_injector) {}

    std::optional<VoiceEditFieldState> ProbeState() override {
        if (input_injector_ == nullptr) return std::nullopt;
        const auto copy = ParseKeySpec("ctrl+c");
        const auto select_all = ParseKeySpec("ctrl+a");
        const auto caret_end = ParseKeySpec("ctrl+end");
        if (!copy.has_value() || !select_all.has_value() || !caret_end.has_value()) {
            return std::nullopt;
        }

        // 1) 先只按 Ctrl+C 探测已有选区：有选区 → 立即返回 selected state，
        //    让上游的「删选区」分支先命中，不 Ctrl+A 毁掉用户的选区。
        const DWORD sequence_before_selection = GetClipboardSequenceNumber();
        input_injector_->SendKeyCombo(*copy);
        const auto selected =
            WaitForClipboardTextChange(sequence_before_selection, kSelectionCopyTimeoutMs);
        if (selected.has_value() && !selected->empty()) {
            return RemoteDesktopSelectedFieldState(*selected);
        }

        // 2) 无选区：Ctrl+A → Ctrl+C 读全文 → Ctrl+End 折叠选区并把光标置于文末。
        //    与 macOS 的探测时序同口径：Ctrl+A 后 50ms，Ctrl+C 后最多等 600ms。
        const DWORD sequence_before_field = GetClipboardSequenceNumber();
        input_injector_->SendKeyCombo(*select_all);
        Sleep(50);
        input_injector_->SendKeyCombo(*copy);
        const auto field_text =
            WaitForClipboardTextChange(sequence_before_field, kFieldCopyTimeoutMs);
        input_injector_->SendKeyCombo(*caret_end);
        Sleep(20);
        if (!field_text.has_value()) return std::nullopt;
        return RemoteDesktopProbedFieldState(*field_text);
    }

    void SelectAll() override {
        if (input_injector_ == nullptr) return;
        if (const auto select_all = ParseKeySpec("ctrl+a"); select_all.has_value()) {
            input_injector_->SendKeyCombo(*select_all);
        }
    }

private:
    InputInjector* input_injector_ = nullptr;
};

}  // namespace

std::unique_ptr<IRemoteDesktopFieldProbe> CreateRemoteDesktopFieldProbe(
    InputInjector* input_injector) {
    return std::make_unique<RemoteDesktopFieldProbeWin>(input_injector);
}

}  // namespace voicestick
