import Foundation
import VoiceStickCore

// 远控窗口（ToDesk 等）剪贴板异步同款策略（2026-12-23）。实测判据见
// Doc/Expe/todesk-remote-clipboard-async-paste-2026-12-23.md。
func runRemoteDesktopClipboardTests() {
    // 本次实测的 ToDesk 主控端 bundle id（日志 bundle=com.youqu.todesk.mac）
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.youqu.todesk.mac"),
          "远控判据：ToDesk")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("COM.YOUQU.TODESK.MAC"),
          "远控判据：大小写不敏感")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.philandro.anydesk"),
          "远控判据：AnyDesk")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.carriez.rustdesk"),
          "远控判据：RustDesk")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.teamviewer.TeamViewer"),
          "远控判据：TeamViewer")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.microsoft.rdc.macos"),
          "远控判据：Microsoft Remote Desktop")
    check(RemoteDesktopClipboard.isRemoteDesktopViewer("com.apple.ScreenSharing"),
          "远控判据：屏幕共享")
    check(!RemoteDesktopClipboard.isRemoteDesktopViewer("com.apple.TextEdit"),
          "远控判据：普通 app 不命中")
    check(!RemoteDesktopClipboard.isRemoteDesktopViewer("com.apple.Safari"),
          "远控判据：浏览器不命中")
    check(!RemoteDesktopClipboard.isRemoteDesktopViewer(nil),
          "远控判据：nil 不命中")
    check(!RemoteDesktopClipboard.isRemoteDesktopViewer(""),
          "远控判据：空串不命中")

    // 延时策略：远控窗口先等 0.5s 再 Cmd+V，剪贴板留 1.0s 后才还原；
    // 普通 app 保持原路径（settle=0、restore=0.2s），零行为变化。
    checkEqual(RemoteDesktopClipboard.settleDelay(for: "com.youqu.todesk.mac"), 0.5,
               "远控：Cmd+V 前置等待 0.5s")
    checkEqual(RemoteDesktopClipboard.restoreDelay(for: "com.youqu.todesk.mac"), 1.0,
               "远控：还原剪贴板等待 1.0s")
    checkEqual(RemoteDesktopClipboard.settleDelay(for: "com.apple.TextEdit"), 0,
               "普通 app：无额外等待")
    checkEqual(RemoteDesktopClipboard.restoreDelay(for: "com.apple.TextEdit"), 0.2,
               "普通 app：原 0.2s 还原")
    checkEqual(RemoteDesktopClipboard.settleDelay(for: nil), 0,
               "nil：无额外等待")
    // settle + restore 的合计不得小于「settle 后立刻 Cmd+V」还来得及粘贴。
    check(RemoteDesktopClipboard.restoreDelay(for: "com.youqu.todesk.mac")
          >= RemoteDesktopClipboard.settleDelay(for: "com.youqu.todesk.mac"),
          "远控：还原晚于 Cmd+V")
    checkEqual(RemoteDesktopClipboard.pairSymbolCaretDelay(for: "com.youqu.todesk.mac"), 0.65,
               "远控：成对符号光标回移叠 settle")
    checkEqual(RemoteDesktopClipboard.pairSymbolCaretDelay(for: "com.apple.TextEdit"), 0.15,
               "普通 app：成对符号光标回移保持 0.15s")

    // 2026-12-23 远控字段探针：读回全文后合成「文末光标、无选区」的 state。
    let probed = RemoteDesktopClipboard.probedFieldState(text: "一二三四。")
    checkEqual(probed.text, "一二三四。", "探针 state：字段全文")
    checkEqual(probed.caretUTF16, 5, "探针 state：光标在 UTF-16 文末")
    checkEqual(probed.selectionLength, 0, "探针 state：选区折叠")
    let probedEmoji = RemoteDesktopClipboard.probedFieldState(text: "a😀b")
    checkEqual(probedEmoji.caretUTF16, 4, "探针 state：代理对按 UTF-16 计长")

    // 回归：ToDesk 的 verify_unavailable 场景——AX 读不到 → 探针 state（文末光标）
    // 交给 VoiceEditPlanner 后应出 verified 计划（不再拒绝）。
    let field = "一二三四。"
    let state = RemoteDesktopClipboard.probedFieldState(text: field)
    if let caret = state.caretUTF16, let selection = state.selectionLength,
       case .plan(let plan) = VoiceEditPlanner.plan(
           remainingText: field, pressedEnter: false, action: .deleteLastChars(1),
           fieldText: state.text, caretUTF16: caret, selectionLength: selection,
           maxChars: 20, verifyMode: .auto, unverifiedWindowOpen: false,
           fieldScopeEnabled: true) {
        checkEqual(plan.count, 1, "探针 state 回归：删 1 字出 1 次退格")
        checkEqual(plan.verification, .verified, "探针 state 回归：verified 计划")
        check(!plan.needsCaretMove, "探针 state 回归：文末光标无需移光标")
        checkEqual(plan.newRemainingText, "一二三四", "探针 state 回归：剩余文本更新")
    } else {
        check(false, "探针 state 回归：应出 plan 而非 verify_unavailable")
    }

    // 2026-12-23 三轮：远控选区（只 Cmd+C 拿到选中文字）→ selection state
    let selState = RemoteDesktopClipboard.selectedFieldState(text: "北京")
    checkEqual(selState.selectionLength, 2, "选区 state：selectionLength=选中长度")
    checkEqual(selState.caretUTF16, 2, "选区 state：caret=选区尾")
    check(VoiceEditPlanner.selectionDeleteEligible(selState), "选区 state：命中删选区资格")
    check(!VoiceEditPlanner.selectionDeleteEligible(RemoteDesktopClipboard.probedFieldState(text: "北京")),
          "全文探针 state：非选区")
    // 选区删除短语（自然说法）→ 与裸删除同 action（有选区时上游先走删选区分支）
    for phrase in ["删除选中内容。", "选中删除内容。", "删除选中的内容", "删掉选中的文字",
                   "把选中的内容删掉。", "删除选中", "删掉所选内容"] {
        checkEqual(VoiceEditParser.parse(phrase)?.action, .deleteLastChars(1),
                   "选区删除短语 → 删除动作: \(phrase)")
    }
    checkEqual(VoiceEditParser.parse("删除")?.action, .deleteLastChars(1), "裸删除仍识别")
}
