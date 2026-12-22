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
final class RemoteDesktopFieldProbe {
    private let injector: any VoiceStickInputServing
    private let pasteboard = NSPasteboard.general
    private let clipboardWaitTimeout: TimeInterval = 1.0

    init(injector: any VoiceStickInputServing) { self.injector = injector }

    func probeState() -> FocusedFieldState? {
        guard let selectAll = KeySpec.parse("win+a"),
              let copy = KeySpec.parse("win+c"),
              let toEnd = KeySpec.parse("win+end") else { return nil }

        let saved = snapshot()
        let changeBefore = pasteboard.changeCount
        injector.sendKeyCombo(selectAll)
        Thread.sleep(forTimeInterval: 0.1)
        injector.sendKeyCombo(copy)
        guard let text = waitForClipboardText(changeBefore: changeBefore) else {
            restore(saved)
            return nil
        }
        injector.sendKeyCombo(toEnd)
        Thread.sleep(forTimeInterval: 0.15)
        restore(saved)
        return RemoteDesktopClipboard.probedFieldState(text: text)
    }

    /// targeted 远控整字段重写前全选（补发真实 modifier 键序列，见 InputInjector.sendKeyCombo）。
    func selectAll() {
        if let spec = KeySpec.parse("win+a") { injector.sendKeyCombo(spec) }
    }

    private func waitForClipboardText(changeBefore: Int) -> String? {
        let deadline = Date().addingTimeInterval(clipboardWaitTimeout)
        while Date() < deadline {
            if pasteboard.changeCount != changeBefore,
               let text = pasteboard.string(forType: .string) {
                return text
            }
            Thread.sleep(forTimeInterval: 0.02)
        }
        return nil
    }

    // ---- 剪贴板快照/还原（保留原类型；避免探针覆盖用户剪贴板）----

    private struct Snapshot {
        let contents: [[NSPasteboard.PasteboardType: Data]]
    }

    private func snapshot() -> Snapshot {
        let items = (pasteboard.pasteboardItems ?? []).map { item -> [NSPasteboard.PasteboardType: Data] in
            var dict: [NSPasteboard.PasteboardType: Data] = [:]
            for type in item.types {
                if let data = item.data(forType: type) { dict[type] = data }
            }
            return dict
        }
        return Snapshot(contents: items)
    }

    private func restore(_ snapshot: Snapshot) {
        pasteboard.prepareForNewContents(with: .currentHostOnly)
        let items: [NSPasteboardItem] = snapshot.contents.map { dict in
            let item = NSPasteboardItem()
            for (type, data) in dict { item.setData(data, forType: type) }
            return item
        }
        if !items.isEmpty { pasteboard.writeObjects(items) }
    }
}
