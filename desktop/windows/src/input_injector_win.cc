#include "input_injector_win.h"

#include "clipboard_vault.h"
#include "log.h"
#include "remote_desktop_clipboard.h"

#include <optional>
#include <vector>

namespace voicestick {

namespace {

// 远控窗口（ToDesk 等）的剪贴板经网络异步同步到被控端：立即 Ctrl+V 会粘到上一份
// 旧剪贴板（macOS 2026-12-23 同款实测）。用前台窗口进程名判据（对齐 mac
// NSWorkspace.frontmostApplication.bundleIdentifier 的用途）。
std::string ForegroundProcessPathUtf8() {
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    if (pid == 0) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
    }
    if (process == nullptr) return {};
    std::vector<wchar_t> buffer(32768);
    DWORD length = static_cast<DWORD>(buffer.size());
    const BOOL ok = QueryFullProcessImageNameW(process, 0, buffer.data(), &length);
    CloseHandle(process);
    if (!ok || length == 0) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, buffer.data(),
                                          static_cast<int>(length), nullptr, 0,
                                          nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string path(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buffer.data(), static_cast<int>(length),
                        path.data(), bytes, nullptr, nullptr);
    return path;
}

bool ForegroundIsRemoteDesktopViewer() {
    return IsRemoteDesktopViewerProcess(ForegroundProcessPathUtf8());
}

}  // namespace

void InputInjectorWin::Paste(const std::string& text, bool press_enter) {
    if (text.empty()) return;
    const std::wstring wide = Utf16FromUtf8(text);
    if (wide.empty()) return;
    const bool remote_desktop = ForegroundIsRemoteDesktopViewer();
    if (remote_desktop) {
        LogApp("InputInjector paste remote_desktop settle_ms=" +
               std::to_string(kRemoteDesktopSettleDelayMs) + " restore_ms=" +
               std::to_string(kRemoteDesktopRestoreDelayMs));
    }

    // 注入借道剪贴板，粘贴后须完整还原用户原内容（文本以外的格式不做恢复会被
    // 永久覆盖，P1 clipboard_vault 真机验证语义）。快照拿不到就不恢复——不能
    // 因恢复失败误清用户剪贴板。
    std::optional<ClipboardSnapshot> clipboard_snapshot;
    try {
        clipboard_snapshot = ClipboardVault().Save();
    } catch (const std::runtime_error& e) {
        LogApp(std::string("clipboard snapshot failed, skip restore: ") + e.what());
    }

    // 剪贴板写入必须确认成功：旧实现忽略 OpenClipboard/SetClipboardData 返回值，
    // 失败仍发 Ctrl+V 会把用户上一次复制的内容粘进前台应用。
    if (!WriteClipboard(wide)) {
        // 未写入成功就不粘贴（避免注入旧内容）；EmptyClipboard 已清空时尽量还原快照。
        if (clipboard_snapshot) {
            ClipboardVault().Restore(*clipboard_snapshot);
        }
        LogApp("paste aborted: clipboard not updated");
        return;
    }

    Sleep(remote_desktop ? kRemoteDesktopSettleDelayMs : 40);
    SendCtrlV();
    if (press_enter) {
        Sleep(120);
        SendEnter();
    }

    if (clipboard_snapshot) {
        // 目标应用异步读剪贴板，立即恢复会粘贴出旧内容（P1 restore_delay=150ms）。
        Sleep(remote_desktop ? kRemoteDesktopRestoreDelayMs : 150);
        ClipboardVault().Restore(*clipboard_snapshot);
    }
}

void InputInjectorWin::ReplaceAllWithPaste(const std::string& text) {
    if (text.empty()) {
        // 删空（结构化删除整段 / 批量清空）：Ctrl+A 全选 + Backspace。
        // 不用 Ctrl+V 粘贴空串：ZCode/记事本上空剪贴板粘贴无动作（字段不变），
        // 终验必然 result_unconfirmed（2026-11-05 真机实锤）。
        SendCtrlA();
        Sleep(40);
        SendKey(VK_BACK, true);
        SendKey(VK_BACK, false);
        return;
    }
    const std::wstring wide = Utf16FromUtf8(text);
    if (wide.empty()) return;
    const bool remote_desktop = ForegroundIsRemoteDesktopViewer();

    std::optional<ClipboardSnapshot> clipboard_snapshot;
    try {
        clipboard_snapshot = ClipboardVault().Save();
    } catch (const std::runtime_error& e) {
        LogApp(std::string("clipboard snapshot failed, skip restore: ") + e.what());
    }
    if (!WriteClipboard(wide)) {
        if (clipboard_snapshot) {
            ClipboardVault().Restore(*clipboard_snapshot);
        }
        LogApp("replace-all aborted: clipboard not updated");
        return;
    }
    // Ctrl+A 全选（语义固定=当前焦点可编辑区全文，无光标算术）→ Ctrl+V 覆盖。
    Sleep(40);
    SendCtrlA();
    Sleep(40);
    // 远控：从写剪贴板起累计等满 settle（已 40+40），再发 Ctrl+V。
    if (remote_desktop) Sleep(kRemoteDesktopSettleDelayMs - 80);
    SendCtrlV();
    if (clipboard_snapshot) {
        // 与 Paste 同款 restore_delay：目标应用异步读剪贴板。
        Sleep(remote_desktop ? kRemoteDesktopRestoreDelayMs : 150);
        ClipboardVault().Restore(*clipboard_snapshot);
    }
}

bool InputInjectorWin::WriteClipboard(const std::wstring& wide) {
    if (!OpenClipboard(nullptr)) {
        LogApp("clipboard OpenClipboard failed err=" + std::to_string(GetLastError()));
        return false;
    }
    bool updated = false;
    EmptyClipboard();
    const SIZE_T bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory != nullptr) {
        void* target = GlobalLock(memory);
        if (target != nullptr) {
            memcpy(target, wide.c_str(), bytes);
            GlobalUnlock(memory);
            if (SetClipboardData(CF_UNICODETEXT, memory) != nullptr) {
                updated = true;
                memory = nullptr;  // 所有权已移交系统
            } else {
                LogApp("clipboard SetClipboardData failed err=" +
                       std::to_string(GetLastError()));
            }
        }
        if (memory != nullptr) GlobalFree(memory);
    } else {
        LogApp("clipboard GlobalAlloc failed err=" + std::to_string(GetLastError()));
    }
    CloseClipboard();
    return updated;
}

std::wstring InputInjectorWin::Utf16FromUtf8(const std::string& text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

void InputInjectorWin::SendKey(WORD virtual_key, bool key_down, DWORD flags) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = virtual_key;
    // wScan 补齐（仅 wVk 时第三方输入法不响应，见 wechat_input_method_hotkey.cc）；
    // 扩展键（方向键/Home/End 等）须带 KEYEVENTF_EXTENDEDKEY，否则被解释为
    // 小键盘数字/导航键（F5）。
    input.ki.wScan =
        static_cast<WORD>(MapVirtualKeyW(virtual_key, MAPVK_VK_TO_VSC));
    if (IsExtendedKeyVk(virtual_key)) flags |= KEYEVENTF_EXTENDEDKEY;
    input.ki.dwFlags = flags | (key_down ? 0 : KEYEVENTF_KEYUP);
    SendInput(1, &input, sizeof(INPUT));
}

void InputInjectorWin::SendCtrlV() {
    SendKey(VK_CONTROL, true);
    SendKey('V', true);
    SendKey('V', false);
    SendKey(VK_CONTROL, false);
}

void InputInjectorWin::SendCtrlA() {
    SendKey(VK_CONTROL, true);
    SendKey('A', true);
    SendKey('A', false);
    SendKey(VK_CONTROL, false);
}

void InputInjectorWin::SendEnter() {
    SendKey(VK_RETURN, true);
    SendKey(VK_RETURN, false);
}

void InputInjectorWin::SendArrowDown() {
    SendKey(VK_DOWN, true);
    SendKey(VK_DOWN, false);
}

void InputInjectorWin::SendArrowUp() {
    SendKey(VK_UP, true);
    SendKey(VK_UP, false);
}

void InputInjectorWin::SendKeyCombo(const KeySpec& spec) {
    if (spec.vk == 0) return;
    // 修饰键按下。
    for (UINT mod : spec.modifiers) {
        SendKey(static_cast<WORD>(mod), true);
    }
    // 主键 down/up 走 SendKey：扩展键标志与 wScan 由其统一处理。
    SendKey(static_cast<WORD>(spec.vk), true);
    SendKey(static_cast<WORD>(spec.vk), false);
    // 修饰键逆序释放。
    for (auto it = spec.modifiers.rbegin(); it != spec.modifiers.rend(); ++it) {
        SendKey(static_cast<WORD>(*it), false);
    }
}

void InputInjectorWin::MoveMouse(int dx, int dy) {
    if (dx == 0 && dy == 0) return;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = dx;
    input.mi.dy = dy;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;  // 相对移动
    SendInput(1, &input, sizeof(INPUT));
}

void InputInjectorWin::ClickLeftButton() {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, inputs, sizeof(INPUT));
}

} // namespace voicestick
