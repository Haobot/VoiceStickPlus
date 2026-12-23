import Foundation
import VoiceStickCore

// 托盘菜单重建闸门：菜单打开/关闭期间不得直接改 NSMenu item 树（AppKit 会把
// 正在跟踪的子菜单留在屏幕上且不再响应点击）。用例钉死打开期延迟、关闭期
// （menuDidClose 先于 action）延迟，以及 flush 的合并与一次性。
func runMenuRebuildGateTests() {
    var gate = MenuRebuildGate()
    check(gate.requestRebuild(), "菜单闸门：未打开菜单时立即重建")

    gate.menuWillOpen()
    check(!gate.requestRebuild(), "菜单闸门：菜单打开期间请求被延迟")
    check(!gate.requestRebuild(), "菜单闸门：打开期多次请求继续延迟")
    gate.menuDidClose()
    check(gate.flushAfterMenuClose(), "菜单闸门：关闭后的主队列回合执行合并重建")
    check(!gate.flushAfterMenuClose(), "菜单闸门：延迟重建只执行一次")
    check(gate.requestRebuild(), "菜单闸门：flush 后恢复立即重建")

    // 关键时序：AppKit 在 menuDidClose 之后才调用被选中项的 action，
    // 该 action 内的重建请求同样不能立刻执行。
    gate.menuWillOpen()
    gate.menuDidClose()
    check(!gate.requestRebuild(), "菜单闸门：menuDidClose 后 action 的重建请求被延迟")
    check(gate.flushAfterMenuClose(), "菜单闸门：action 结束后主队列回合执行延迟重建")

    // 无 pending 的关闭不应触发多余重建。
    gate.menuWillOpen()
    gate.menuDidClose()
    check(!gate.flushAfterMenuClose(), "菜单闸门：无 pending 关闭不重建")
    check(gate.requestRebuild(), "菜单闸门：空闲后仍立即重建")

    // 关闭后、flush 前菜单又打开：flush 不得在打开期重建，关后补做。
    gate.menuWillOpen()
    _ = gate.requestRebuild()
    gate.menuDidClose()
    gate.menuWillOpen()
    check(!gate.flushAfterMenuClose(), "菜单闸门：重开菜单时 flush 不重建")
    gate.menuDidClose()
    check(gate.flushAfterMenuClose(), "菜单闸门：重开再关后补做 pending 重建")
    check(!gate.flushAfterMenuClose(), "菜单闸门：补做后 pending 清空")

    // 空闲状态下的请求不产生额外状态，连续请求都立即重建（现有行为）。
    check(gate.requestRebuild(), "菜单闸门：连续空闲请求均立即重建")
    check(gate.requestRebuild(), "菜单闸门：连续空闲请求均立即重建（第二次）")
}
