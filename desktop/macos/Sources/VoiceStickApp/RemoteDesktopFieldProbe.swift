import AppKit
import Foundation
import VoiceStickCore

/// 2026-12-23 远控窗口字段探针（ToDesk 等）。
///
/// macOS AX 只能看到 ToDesk 主控窗口，读不到被控端字段/光标（voice_edit
/// verify_unavailable 的来源）。远控支持双向剪贴板（实测 ToDesk），于是用最朴素的
/// 三段键盘 + 剪贴板：Cmd+A 全选 → Cmd+C 把字段全文同步回本机剪贴板 → 读字符串 →
/// Cmd+End 折叠选区并落到文末。返回的 FocusedFieldState 光标=UTF-16 长度、sel=0。
/// 只给语音编辑指令轮调用（coordinator allowRemoteProbe），每次粘贴路径不碰。
///
/// 性能/可靠性（2026-12-23 二轮）：
/// - 2026-12-23 早上日志：targeted 替换 2.2s+、失败重试再 4.3s，且偶发「回滚到几分钟
///   前的字段文本」。根因之一是探针每次 restore 用户旧剪贴板——ToDesk 会把这份
///   旧文本同步回被控端，紧接的整字段重写 Cmd+V 可能反而粘旧内容。**探针不再还原
///   剪贴板**（留在字段全文，后续 InputInjector.paste 自会覆盖）；也省掉一次剪贴板
///   变更与它的同步竞态。
/// - Cmd+A 后必须让被控端先建立选区（实测 0ms 来不及；50ms 已够；旧 100ms → 50ms）。
///   Cmd+C 的剪贴板回落实测 ~27ms（轮询 20ms → 10ms）。Cmd+End 后的 150ms 等待也
///   去掉（事件保序，随后的事件会排在它之后）。总探针从 ~370ms 压到 ~150ms。
final class RemoteDesktopFieldProbe {
    private let injector: any VoiceStickInputServing
    private let pasteboard = NSPasteboard.general
    private let clipboardWaitTimeout: TimeInterval = 0.6
    /// Cmd+A 后留出一个被控端建立选区的窗口；0ms 实测 Cmd+C 仍拿到旧剪贴板，50ms 过。
    private let selectionSettle: TimeInterval = 0.05
    /// Cmd+End 后小留一帧，让折叠选区先于后续事件落地（事件保序，余量为零也通常行）。
    private let caretSettle: TimeInterval = 0.02

    init(injector: any VoiceStickInputServing) { self.injector = injector }

    func probeState() -> FocusedFieldState? {
        let t0 = Date()
        // 0) 选区优先（2026-12-23 三轮）——绝不先 Cmd+A，那会毁掉用户鼠标选中的内容。
        //    只发一次 Cmd+C：有选区 → 被控端复制 → 本机剪贴板 changeCount 变（实测
        //    ~27ms）；无选区 → Windows 记事本 Ctrl+C 无动作（不改剪贴板）。命中即返回
        //    selection state；上层 selectionDeleteEligible 先走「删选区」分支。
        //    普通文本输入不走 probe（选区留给 Cmd+V 自然替换）。
        if let selected = copyCurrentSelection() {
            let units = selected.utf16.count
            NSLog("RemoteDesktopFieldProbe selection ok sel_len=%d ms=%d",
                  units, Int(Date().timeIntervalSince(t0) * 1000))
            return RemoteDesktopClipboard.selectedFieldState(text: selected)
        }
        guard let selectAll = KeySpec.parse("win+a"),
              let copy = KeySpec.parse("win+c"),
              let toEnd = KeySpec.parse("win+end") else { return nil }

        let changeBefore = pasteboard.changeCount
        injector.sendKeyCombo(selectAll)
        Thread.sleep(forTimeInterval: selectionSettle)
        injector.sendKeyCombo(copy)
        guard let text = waitForClipboardText(changeBefore: changeBefore) else {
            // 选不到/复制没回来：发 Cmd+End 至少把选区折叠，别把全选留在被控端。
            injector.sendKeyCombo(toEnd)
            NSLog("RemoteDesktopFieldProbe probe failed ms=%d", Int(Date().timeIntervalSince(t0) * 1000))
            return nil
        }
        injector.sendKeyCombo(toEnd)
        Thread.sleep(forTimeInterval: caretSettle)
        NSLog("RemoteDesktopFieldProbe probe ok field_len=%d ms=%d",
              text.utf16.count, Int(Date().timeIntervalSince(t0) * 1000))
        return RemoteDesktopClipboard.probedFieldState(text: text)
    }

    /// targeted 远控整字段重写前全选（依 InputInjector.sendKeyCombo 的真实 modifier 键序列）。
    func selectAll() {
        if let spec = KeySpec.parse("win+a") { injector.sendKeyCombo(spec) }
    }

    /// 选区探针等待：实测有选区时 Cmd+C → 剪贴板 ~27ms 回来；给 0.1s 余量。
    /// 无选区时每次语音编辑命令会多等这 0.1s（换来不破坏选区的正确性）。
    private let selectionCopyWait: TimeInterval = 0.1

    /// 只发 Cmd+C（不 Cmd+A）：有选区才返回选中文本，无选区返回 nil。
    private func copyCurrentSelection() -> String? {
        guard let copy = KeySpec.parse("win+c") else { return nil }
        let before = pasteboard.changeCount
        injector.sendKeyCombo(copy)
        let deadline = Date().addingTimeInterval(selectionCopyWait)
        while Date() < deadline {
            if pasteboard.changeCount != before,
               let text = pasteboard.string(forType: .string), !text.isEmpty {
                return text
            }
            Thread.sleep(forTimeInterval: 0.01)
        }
        return nil
    }

    private func waitForClipboardText(changeBefore: Int) -> String? {
        let deadline = Date().addingTimeInterval(clipboardWaitTimeout)
        while Date() < deadline {
            if pasteboard.changeCount != changeBefore,
               let text = pasteboard.string(forType: .string) {
                return text
            }
            Thread.sleep(forTimeInterval: 0.01)
        }
        return nil
    }
}
