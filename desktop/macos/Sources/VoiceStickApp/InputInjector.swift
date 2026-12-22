import AppKit
import Foundation
import VoiceStickCore

final class InputInjector {
    /// 无辅助功能权限时的回调（CGEvent 键盘注入会被系统静默丢弃；由协调器接 UI 提示）。
    /// 注意：独立 .app 的 TCC 身份与终端不同——从终端跑裸二进制会寄生终端的授权，
    /// 掩盖权限缺失，验收注入类功能必须用最终 .app 形态。
    var onAccessibilityPermissionMissing: (() -> Void)?
    /// 每次 paste 自增；延迟发键前校验，防止上一次的定时器打进新一轮剪贴板内容。
    private var pasteGeneration = 0

    func paste(text: String, pressEnter: Bool) {
        guard !text.isEmpty else { return }
        guard requireAccessibility("paste") else { return }

        let pasteboard = NSPasteboard.general
        let previousItems = pasteboard.pasteboardItems?.map(PasteboardItemSnapshot.init)

        pasteboard.prepareForNewContents(with: .currentHostOnly)
        pasteboard.setString(text, forType: .string)
        let temporaryChangeCount = pasteboard.changeCount
        // 远控窗口（ToDesk 等）的剪贴板经网络异步同步到被控端：立即 Cmd+V 会
        // 粘到上一份旧剪贴板（2026-12-23 ToDesk 实测：0s 延迟粘旧 URL，0.2s 起
        // 粘到本次文本）。先等 settle 再发 Cmd+V，并延后还原剪贴板覆盖这个窗口。
        // 非远控窗口 settle=0、restore=0.2s，与既有行为逐毫秒一致。
        let bundleID = NSWorkspace.shared.frontmostApplication?.bundleIdentifier
        let settleDelay = RemoteDesktopClipboard.settleDelay(for: bundleID)
        let restoreDelay = RemoteDesktopClipboard.restoreDelay(for: bundleID)
        pasteGeneration += 1
        let generation = pasteGeneration

        let sendPaste = { [weak self] in
            guard let self, generation == self.pasteGeneration else { return }
            self.sendCommandV()
            if pressEnter {
                NSLog("InputInjector auto_enter")
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.12) { [weak self] in
                    guard let self, generation == self.pasteGeneration else { return }
                    self.releaseCommandKey()
                    self.sendReturn()
                }
            }
        }

        if settleDelay > 0 {
            NSLog("InputInjector paste remote_desktop bundle=%@ settle_ms=%d restore_ms=%d",
                  bundleID ?? "nil", Int(settleDelay * 1000), Int(restoreDelay * 1000))
            DispatchQueue.main.asyncAfter(deadline: .now() + settleDelay, execute: sendPaste)
        } else {
            sendPaste()
        }

        DispatchQueue.main.asyncAfter(deadline: .now() + settleDelay + restoreDelay) { [weak self] in
            guard let self, self.pasteGeneration == generation else { return }
            guard pasteboard.changeCount == temporaryChangeCount else { return }

            pasteboard.prepareForNewContents(with: .currentHostOnly)
            let restoredItems = previousItems?.map(\.pasteboardItem) ?? []
            if !restoredItems.isEmpty {
                pasteboard.writeObjects(restoredItems)
            }
        }
    }

    /// CGEvent 键盘注入需要 macOS 辅助功能权限（Windows SendInput 无对应要求）；
    /// 无权限时事件被系统静默丢弃——记日志并上报，不做任何注入动作。
    private func requireAccessibility(_ action: String) -> Bool {
        guard !AXIsProcessTrusted() else { return true }
        NSLog("InputInjector \(action) blocked: Accessibility permission not granted")
        onAccessibilityPermissionMissing?()
        return false
    }

    private func sendCommandV() {
        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        let commandDown = CGEvent(keyboardEventSource: source, virtualKey: 0x37, keyDown: true)
        let keyDown = CGEvent(keyboardEventSource: source, virtualKey: 0x09, keyDown: true)
        let keyUp = CGEvent(keyboardEventSource: source, virtualKey: 0x09, keyDown: false)
        let commandUp = CGEvent(keyboardEventSource: source, virtualKey: 0x37, keyDown: false)
        commandDown?.flags = .maskCommand
        keyDown?.flags = .maskCommand
        keyUp?.flags = .maskCommand
        commandUp?.flags = []
        commandDown?.post(tap: .cghidEventTap)
        keyDown?.post(tap: .cghidEventTap)
        keyUp?.post(tap: .cghidEventTap)
        commandUp?.post(tap: .cghidEventTap)
    }

    private func releaseCommandKey() {
        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        let commandUp = CGEvent(keyboardEventSource: source, virtualKey: 0x37, keyDown: false)
        commandUp?.flags = []
        commandUp?.post(tap: .cghidEventTap)
    }

    func sendEnter() {
        guard requireAccessibility("enter") else { return }
        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        let keyDown = CGEvent(keyboardEventSource: source, virtualKey: 0x24, keyDown: true)
        let keyUp = CGEvent(keyboardEventSource: source, virtualKey: 0x24, keyDown: false)
        keyDown?.flags = []
        keyUp?.flags = []
        keyDown?.post(tap: .cghidEventTap)
        keyUp?.post(tap: .cghidEventTap)
    }

    /// 注入一组按键（对齐 Windows InputInjector::SendKeyCombo）：修饰键 + 主键一次点按。
    /// 音量键走 NX_SYSDEFINED 媒体键事件；f21-f24 无 macOS 键码，忽略注入。
    func sendKeyCombo(_ spec: KeySpec) {
        if let mediaKey = spec.mediaKey {
            sendMediaKey(mediaKey)
            return
        }
        guard requireAccessibility("key \(spec.displayText)") else { return }
        guard let keyCode = spec.keyCode else {
            NSLog("InputInjector key without macOS keycode ignored: \(spec.displayText)")
            return
        }

        var flags = CGEventFlags()
        if spec.control { flags.insert(.maskControl) }
        if spec.option { flags.insert(.maskAlternate) }
        if spec.shift { flags.insert(.maskShift) }
        if spec.command { flags.insert(.maskCommand) }

        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        // 2026-12-23：ToDesk 等远控窗口只认「真实修饰键按下序列」——只给主键设 flags
        // 的 CGEvent（原实现）在 ToDesk 里 Cmd+A 不选中、Cmd+C 不复制；补上显式
        // modifier keyDown → 主键 → modifier keyUp（对齐 sendCommandV 的事件形态）
        // 后，全选/复制/语音编辑用的组合键才在远控窗口生效。普通 app 等价于真键盘。
        var modifierKeys: [(CGKeyCode, CGEventFlags)] = []
        if spec.control { modifierKeys.append((0x3B, .maskControl)) }
        if spec.option { modifierKeys.append((0x3A, .maskAlternate)) }
        if spec.shift { modifierKeys.append((0x38, .maskShift)) }
        if spec.command { modifierKeys.append((0x37, .maskCommand)) }

        var held = CGEventFlags()
        for (code, flag) in modifierKeys {
            held.insert(flag)
            let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true)
            down?.flags = held
            down?.post(tap: .cghidEventTap)
        }
        let keyDown = CGEvent(keyboardEventSource: source, virtualKey: keyCode, keyDown: true)
        let keyUp = CGEvent(keyboardEventSource: source, virtualKey: keyCode, keyDown: false)
        keyDown?.flags = flags
        keyUp?.flags = flags
        keyDown?.post(tap: .cghidEventTap)
        keyUp?.post(tap: .cghidEventTap)
        for (code, flag) in modifierKeys.reversed() {
            held.remove(flag)
            let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false)
            up?.flags = held
            up?.post(tap: .cghidEventTap)
        }
    }

    func sendArrowUp() {
        sendKeyCombo(KeySpec(keyCode: 126, mediaKey: nil, displayText: "Up"))
    }

    func sendArrowDown() {
        sendKeyCombo(KeySpec(keyCode: 125, mediaKey: nil, displayText: "Down"))
    }

    // ---- 体感鼠标注入（对齐 Windows MoveMouse/ClickLeftButton）----

    /// 相对移动光标（像素）。Windows dy 正值向下；CGEventDeltaY 正值向上，注入前取反。
    /// delta 字段注入保留原始相对位移（不经过系统指针加速），手感与 Windows 一致；
    /// .mouseMoved 事件的位置参数被 HID 系统忽略，以 delta 合成当前位置的相对移动。
    func moveMouse(dx: Int, dy: Int) {
        guard dx != 0 || dy != 0 else { return }
        guard requireAccessibility("mouse move") else { return }
        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        guard let event = CGEvent(
            mouseEventSource: source,
            mouseType: .mouseMoved,
            mouseCursorPosition: .zero,
            mouseButton: .center
        ) else { return }
        event.setIntegerValueField(.mouseEventDeltaX, value: Int64(dx))
        event.setIntegerValueField(.mouseEventDeltaY, value: Int64(-dy))
        event.post(tap: .cghidEventTap)
    }

    /// 在当前光标位置点按鼠标左键（体感态主键语义）。NSEvent.mouseLocation 为
    /// AppKit 全局坐标（主屏左下原点），CG 事件坐标为主屏左上原点，翻转 Y。
    func clickLeftButton() {
        guard requireAccessibility("mouse click") else { return }
        guard let source = CGEventSource(stateID: .hidSystemState) else { return }
        let mouseLocation = NSEvent.mouseLocation
        let mainHeight = CGDisplayBounds(CGMainDisplayID()).height
        let position = CGPoint(x: mouseLocation.x, y: mainHeight - mouseLocation.y)
        let down = CGEvent(
            mouseEventSource: source,
            mouseType: .leftMouseDown,
            mouseCursorPosition: position,
            mouseButton: .left
        )
        let up = CGEvent(
            mouseEventSource: source,
            mouseType: .leftMouseUp,
            mouseCursorPosition: position,
            mouseButton: .left
        )
        down?.post(tap: .cghidEventTap)
        up?.post(tap: .cghidEventTap)
    }

    /// 媒体键（音量增/减/静音）：NSEvent systemDefined，subtype 8，data1 = keyCode<<16 | down<<8。
    /// keyCode：0=音量增，1=音量减，7=静音。
    private func sendMediaKey(_ key: KeySpec.MediaKey) {
        let rawCode: Int
        switch key {
        case .volumeUp: rawCode = 0
        case .volumeDown: rawCode = 1
        case .volumeMute: rawCode = 7
        }
        for keyDown in [true, false] {
            let data1 = (rawCode << 16) | ((keyDown ? 0x0A : 0x0B) << 8)
            if let event = NSEvent.otherEvent(
                with: .systemDefined,
                location: .zero,
                modifierFlags: [],
                timestamp: 0,
                windowNumber: 0,
                context: nil,
                subtype: 8,
                data1: data1,
                data2: -1
            ) {
                event.cgEvent?.post(tap: .cghidEventTap)
            }
        }
    }

    private func sendReturn() {
        sendEnter()
    }
}

private struct PasteboardItemSnapshot {
    private let contents: [(type: NSPasteboard.PasteboardType, data: Data)]

    init(item: NSPasteboardItem) {
        contents = item.types.compactMap { type in
            guard let data = item.data(forType: type) else { return nil }
            return (type, data)
        }
    }

    var pasteboardItem: NSPasteboardItem {
        let item = NSPasteboardItem()
        for content in contents {
            item.setData(content.data, forType: content.type)
        }
        return item
    }
}
