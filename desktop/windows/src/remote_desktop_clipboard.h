#pragma once

#include "voice_edit_command.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace voicestick {

// 远控主控端（ToDesk / AnyDesk / RustDesk / …）的剪贴板同步是异步的：
// 本机写完剪贴板后，客户端还要经网络把内容送到被控端，再由被控端写入其剪贴板。
// 与 macOS VoiceStickCore/RemoteDesktopClipboard.swift 同口径（2026-12-23 实测）。
// 这里只放纯决策；计时执行在 InputInjectorWin。
inline constexpr int kRemoteDesktopSettleDelayMs = 500;
inline constexpr int kRemoteDesktopRestoreDelayMs = 1000;
inline constexpr int kRemoteDesktopPairSymbolCaretBaseDelayMs = 150;

// Windows 进程名（可带路径）小写子串判据。含 macOS 同族 + Windows 常见远控可执行名。
bool IsRemoteDesktopViewerProcess(std::string_view process_name);
// 本地写剪贴板 → 发 Ctrl+V 的额外等待；非远控为 0（返回 0 = 原路径不变）。
int RemoteDesktopSettleDelayMs(std::string_view process_name);
int RemoteDesktopRestoreDelayMs(std::string_view process_name);
// 裸词成对符号粘贴后 Left 回移的延迟（基准 150ms + settle）。
int RemoteDesktopPairSymbolCaretDelayMs(std::string_view process_name);

// 远控字段探针（Ctrl+C → 读剪贴板）合成 state：
//   probed：全字段文本，光标在 UTF-16 末尾、选区折叠；
//   selected：选中文字，selectionLength>0（用 selection_collapsed=false 表达），
//             让 VoiceEditSelectionDeleteEligible 先走删选区分支。
VoiceEditFieldState RemoteDesktopProbedFieldState(std::string_view text);
VoiceEditFieldState RemoteDesktopSelectedFieldState(std::string_view text);

}  // namespace voicestick
