#pragma once

#include "voice_edit_command.h"

#include <memory>
#include <optional>
#include <string>

namespace voicestick {

class InputInjector;

// 2026-12-24：ToDesk 等远控窗口字段探针（Windows 对齐 macOS
// App/RemoteDesktopFieldProbe.swift）。UIA 读不到被控端字段时，用 Ctrl+C / Ctrl+A /
// Ctrl+C / Ctrl+End + 剪贴板读回字段全文或当前选区。只应在语音编辑指令轮的读链
// 显式启用——普通正文注入不得调用（会毁掉用户选区）。
class IRemoteDesktopFieldProbe {
public:
    virtual ~IRemoteDesktopFieldProbe() = default;
    // 先 Ctrl+C 探测当前选区（有选区 → selected state）；无选区则 Ctrl+A、Ctrl+C 读
    // 字段全文并 Ctrl+End 折叠光标到文末，返回 probed state。失败/无文本返回 nullopt。
    virtual std::optional<VoiceEditFieldState> ProbeState() = 0;
    // 全选当前焦点字段（远控 targeted 整字段重写用；Ctrl+A）。
    virtual void SelectAll() = 0;
};

// 生产实现：Win32 剪贴板 + SendInput 组合键。须在 UI 线程调用。
std::unique_ptr<IRemoteDesktopFieldProbe> CreateRemoteDesktopFieldProbe(InputInjector* input_injector);

}  // namespace voicestick
