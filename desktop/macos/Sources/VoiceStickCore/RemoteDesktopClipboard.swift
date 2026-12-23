import Foundation

/// 远控主控端（ToDesk / AnyDesk / RustDesk / …）的剪贴板同步是异步的：
/// 本机写完剪贴板后，客户端还要经网络把内容送到被控端，再由被控端写入其剪贴板。
/// 立即发 Cmd+V 会粘到上一份旧剪贴板；本地写完后只等几毫秒就还原剪贴板，
/// 还会把尚未同步的本次文本再覆盖回旧内容。
///
/// 2026-12-23 本机 ToDesk（com.youqu.todesk.mac）实测：0s 延迟 Cmd+V 粘到旧 URL；
/// 0.2s 起延迟即可粘到本次文本（0.2/0.3/0.5s 都过）。这里只放可单测的纯决策，
/// 计时执行在 App 层 InputInjector（Core 不引入 AppKit）。
public enum RemoteDesktopClipboard {
    /// 本地写入剪贴板后，等远控客户端同步到对端再发 Cmd+V。
    /// 实测 0.2s 已够，取 0.5s 留网络/调度余量。
    public static let remoteDesktopSettleDelay: TimeInterval = 0.5
    /// 发出 Cmd+V 之后，本次剪贴板还要保留多久再还原（不能被 0.2s 的本地
    /// 还原节奏提前覆盖；给对端同步留出完整窗口）。
    public static let remoteDesktopRestoreDelay: TimeInterval = 1.0
    /// 普通本机 app 的还原延迟：与既有行为一致，零变化。
    public static let localRestoreDelay: TimeInterval = 0.2
    /// 成对符号粘贴后光标回移的基准延迟（原逻辑）。远控窗口须再叠 settle。
    public static let pairSymbolCaretBaseDelay: TimeInterval = 0.15

    /// 远控主控端 bundle id 判据（小写子串，兼容厂商变体/大小写变化）。
    /// 只收确实把本地剪贴板异步转发到对端的查看端 app。
    private static let viewerIDFragments: [String] = [
        "todesk",            // ToDesk: com.youqu.todesk.mac（本机实测）
        "anydesk",           // AnyDesk: com.philandro.anydesk / com.anydesk.AnyDesk
        "rustdesk",          // RustDesk: com.carriez.rustdesk
        "teamviewer",        // TeamViewer: com.teamviewer.TeamViewer
        "sunlogin",          // 向日葵: 多个 bundle 变体
        "rdc.macos",         // Microsoft Remote Desktop: com.microsoft.rdc.macos
        "rdc.osx",           // 旧版 Microsoft Remote Desktop
        "screensharing",     // macOS Screen Sharing: com.apple.ScreenSharing
        "parallels.desktop", // Parallels Desktop 虚拟机窗口（共享剪贴板异步）
        "vmware.fusion",     // VMware Fusion 虚拟机窗口
    ]

    public static func isRemoteDesktopViewer(_ bundleIdentifier: String?) -> Bool {
        guard let bundleIdentifier = bundleIdentifier?.lowercased(), !bundleIdentifier.isEmpty else {
            return false
        }
        return viewerIDFragments.contains { bundleIdentifier.contains($0) }
    }

    /// 本地写剪贴板 → 发 Cmd+V 的等待。非远控窗口为 0（原路径完全不变）。
    public static func settleDelay(for bundleIdentifier: String?) -> TimeInterval {
        isRemoteDesktopViewer(bundleIdentifier) ? remoteDesktopSettleDelay : 0
    }

    /// 本地写剪贴板 → 还原用户原剪贴板的等待（含 settle）。
    public static func restoreDelay(for bundleIdentifier: String?) -> TimeInterval {
        isRemoteDesktopViewer(bundleIdentifier) ? remoteDesktopRestoreDelay : localRestoreDelay
    }

    /// 裸词成对符号（书名号/引号/括号…）粘贴后光标回移延迟。
    /// 必须排在真正发 Cmd+V 之后，否则回移会先执行、文字还没落进对端。
    public static func pairSymbolCaretDelay(for bundleIdentifier: String?) -> TimeInterval {
        pairSymbolCaretBaseDelay + settleDelay(for: bundleIdentifier)
    }

    /// 远控字段探针（App 层 Cmd+A → Cmd+C → 读剪贴板 → Cmd+End）读到全文后的
    /// 合成字段状态：选区已折叠，光标在字段 UTF-16 末尾。语音编辑命令的读链在
    /// 普通 AX 读不到 + 前台是远控窗口时用这个 state 继续走 planner（与 AX 读到
    /// 「文末光标」的状态完全同形）。
    public static func probedFieldState(text: String) -> FocusedFieldState {
        FocusedFieldState(text: text, caretUTF16: text.utf16.count, selectionLength: 0)
    }

    /// 远控选区探针（只 Cmd+C 拿回选中文字）合成的 state：selectionLength>0，
    /// 让 VoiceEditPlanner.selectionDeleteEligible 命中 → 走既有「删选区」分支；
    /// 此时不要打扰原选区（Cmd+C 本身不取消选中）。text=选中片段，caret=选区尾。
    public static func selectedFieldState(text: String) -> FocusedFieldState {
        let units = text.utf16.count
        return FocusedFieldState(text: text, caretUTF16: units, selectionLength: units)
    }
}
