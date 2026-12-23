import Foundation

/// 托盘菜单重建闸门（macOS NSMenu 跟踪期安全）。
///
/// 菜单（含子菜单）被打开期间由 AppKit 的 NSMenuDelegate 回调标记；这时调用
/// `NSMenu.removeAllItems()` 会把正在跟踪的菜单/子菜单从 item 树上摘掉，窗口
/// 留在屏幕上但不再响应点击。另据 AppKit 行为，`menuDidClose` 先于被选中项
/// 的 action 回调，所以 close 之后还要等一轮主队列再执行延迟的重建。
///
/// 纯状态机：`requestRebuild()` 返回 true 时调用方立刻重建；返回 false 表示已
/// 合并进 pending，等 close 后的主队列回合 `flushAfterMenuClose()` 才重建。
public struct MenuRebuildGate {
    private enum State {
        case idle
        case open
        /// menuDidClose 已回调，但主队列的 flush 还没跑（被选中项的 action 就在这之间）。
        case closing
    }

    private var state: State = .idle
    private var pending = false

    public init() {}

    /// 菜单（或其子菜单）即将显示：这期间禁止重建 item 树。
    public mutating func menuWillOpen() { state = .open }

    /// 菜单已关闭：重建须等 `flushAfterMenuClose()` 的主队列回合。
    public mutating func menuDidClose() { state = .closing }

    /// 状态更新请求重建；true → 调用方立即重建，false → 已记入 pending。
    public mutating func requestRebuild() -> Bool {
        guard state == .idle else {
            pending = true
            return false
        }
        return true
    }

    /// menuDidClose 之后的主队列回合：true → 执行被延迟且已合并的重建。
    public mutating func flushAfterMenuClose() -> Bool {
        guard state == .closing else { return false }
        state = .idle
        guard pending else { return false }
        pending = false
        return true
    }
}
