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
}
