# ToDesk 远控窗口里 VoiceStick 粘贴不生效：远端剪贴板异步同步还没完成

- 日期：2026-12-23
- 现场：macOS 本机 VoiceStick（2.6.0）→ ToDesk Mac 主控端（bundle `com.youqu.todesk.mac`，会话 GT37）→ Windows 被控端 → 记事本
- 相关文件：`desktop/macos/Sources/VoiceStickCore/RemoteDesktopClipboard.swift`、`desktop/macos/Sources/VoiceStickApp/InputInjector.swift`、`desktop/macos/Sources/VoiceStickCore/VoiceStickCoordinator.swift`（成对符号回移）、`desktop/macos/Tests/VoiceStickTests/RemoteDesktopClipboardTests.swift`
- 相关反馈：`Doc/Plan/user-feedback-backlog.md` F3
- 修复 commit：`64056023`

## 症状

VoiceStick 在本机 macOS 上对着 ToDesk 远控窗口（被控端 Windows 记事本有光标）按语音键：
ASR/浮窗确认正常，日志有 `Complete pending paste text_len=… accessibility_trusted=1`、
`voice_edit record: len=9 app=com.youqu.todesk.mac`——但被控端记事本 0 个字。

这条日志是 2026-12-23 01:54 现场反馈里留下的：`voice_edit record: len=9 app=com.youqu.todesk.mac`，
`edited_text_status=EXTRACTED attempts=2`（19s 后才读到状态）。

## 根因：剪贴板同步是异步的，VoiceStick 立即 Cmd+V 粘到的是上一份剪贴板

ToDesk 的「共享剪贴板」要把本机 NSPasteboard 的内容经网络送到被控端，再写到被控端剪贴板，**不是瞬时的**。
原实现（macOS `InputInjector.paste`）：`setString(text)` → 立刻 `sendCommandV()` → 0.2s 后还原剪贴板。
同窗口对照实验（ToDesk 5~10ms，Windows 11 记事本）：

| 本地写剪贴板 → Cmd+V 的间隔 | 远端粘贴结果 |
|---|---|
| 0s（原实现） | 上一份旧剪贴板（旧 URL）；本次文本未到 |
| 0.2s / 0.3s / 0.5s | 本次文本 ✅ |

另一次「0.2s 就还原剪贴板」的时序还会把尚未同步的本次文本盖回旧内容—— `changeCount` 守卫只防外部改写，不防『对端还没读完』。

**不是 ToDesk 过滤合成键、也不是修饰键问题**：
- 我们的 CGEvent 鼠标点击（打开了记事本菜单/对话框）、滚轮、普通字符键都能到达被控端；
- ToDesk「键鼠设置」当时映射：`Command→Ctrl`、`Control→Win`、`Option→Alt`、`Delete→Backspace`；
  实测发 Control+V 打开的是 Windows 的 **Win+V 剪贴板历史**，反向证明 Command→Ctrl 映射成立。
  VoiceStick 原本发的 Cmd+V 是正确的，**不要改成 Ctrl+V**。

### 观察项（未确证）：重连前 settle 也不成功

第一次会话里 0.5s 延迟 + 1.5s 保留也没成功；关主窗口→设备列表「远程控制」重连 GT37 后，0.2s 起就成功。
疑似会话级「共享剪贴板」状态或首会话的握手问题，未能确证是哪一项。
若用户反馈仍不生效：先确认 ToDesk 会话工具栏的「共享剪贴板」开启，必要时断开重连。

## 修复（macOS，2026-12-23）

纯决策放进 Core `RemoteDesktopClipboard`：

- `isRemoteDesktopViewer(bundleID)`：小写子串命中 `todesk / anydesk / rustdesk / teamviewer / sunlogin / rdc.macos / rdc.osx / screensharing / parallels.desktop / vmware.fusion`（ToDesk 命中 `com.youqu.todesk.mac`）。
- 远控窗口前台：`settleDelay = 0.5s`（本地写剪贴板 → 发 Cmd+V）；`restoreDelay = 1.0s`（发 Cmd+V → 还原原剪贴板）。
- 普通 app：`settleDelay = 0`、`restoreDelay = 0.2s`，与既有行为逐毫秒一致。
- `pairSymbolCaretDelay = 0.15s + settleDelay`：成对符号（书名号/引号/括号…）粘贴后的 Left 回移必须排队在真正 Cmd+V 之后，否则会先于粘贴发出去。

`InputInjector.paste` 按前台 `NSWorkspace.frontmostApplication.bundleIdentifier` 取这两个延迟；
`DispatchQueue.main.asyncAfter` 延迟 `sendCommandV()`，到点还原的计时改为 `settleDelay + restoreDelay`；
加 `pasteGeneration` 守卫（延迟期间又发生一次 paste 就丢弃旧的 timer）；auto_enter 的 0.12s 延迟也套 generation 守卫，
相对实际 Cmd+V 计时。日志：

```
InputInjector paste remote_desktop bundle=com.youqu.todesk.mac settle_ms=500 restore_ms=1000
```

## 验证

- 纯逻辑：`cd desktop/macos && swift run --arch arm64 --scratch-path .build-arm64 VoiceStickTests` → **PASSED 2653/2653**（新增 22 条 `RemoteDesktopClipboardTests`：判据、大小写、延时数值、普通 app 零变化、成对符号顺延）。
- 构建：`swift build --product VoiceStickApp -c release --arch arm64 --scratch-path .build-arm64` → Build complete；
  手工装配时注意补 `install_name_tool -add_rpath '@loader_path/../Frameworks'`（build-macos.sh 原来会做，漏掉会 dyld 报 Sparkle.framework missing 崩）。
  重签用原 `VoiceStick Local Code Signing`（保持 TCC），安装 `/Applications/VoiceStick.app` 后 `open` 启动。
- 真机：02:21:43 用户按主键说「一二三四。」→ 日志
  `InputInjector paste remote_desktop bundle=com.youqu.todesk.mac settle_ms=500 restore_ms=1000`
  → `voice_edit record: len=5 app=com.youqu.todesk.mac` → 被控端记事本出现「一二三四。」（截图/日志均留存）。
- 未验证：其它远控 app（AnyDesk/RustDesk/TeamViewer/RDP/屏幕共享等已在判据里，但未实测）；
  语音删除/编辑（当日晚已另修：见下「追加」节）；Windows 端 `input_injector_win.cc` 未改。

## 长期技术记忆

- 判据：**远控窗口里「有 ASR、有注入记录、剪贴板是新的，但目标框没字/粘的是上次内容」= 先怀疑剪贴板同步延迟**，不是按键被过滤。
- 对照实验只需变一个量：本地写剪贴板 → 延迟 d → 发 Cmd+V → d=0 粘旧、0.2 起粘新，直接钉死是同步竞态。
- 远控主控端的键盘映射先看设置：ToDesk Mac→Windows 是 Command→Ctrl（Control→Win！），别想当然把 Cmd+V 改成 Ctrl+V。
- 「剪贴板 + 粘贴」注入依赖两个时长：写入→发键的 settle 与发键→还原的 restore；远控窗口不能再沿用 0.2s。
- 延迟注入必须同时检查所有以 0.15s 假设排队的后续动作（如成对符号的 Left 回移）。

---

## 追加（2026-12-23 晚）：语音「删除/替换」也报光标位置不对 —— 远控窗口 AX 读不到被控端字段

- 症状：粘贴修好后，在 ToDesk 被控记事本说「删除」「把 X 换成 Y」都弹出「当前应用无法确认光标位置，未删除」（L10n key `voiceEditVerifyUnavailable`）。日志：
  `voice_edit command=deleteLastChars(1) result=failure code=verify_unavailable`、
  `voice_edit fail_stage=focused_element bundle=com.youqu.todesk.mac code=verify_unavailable`、
  `voice_targeted result=failure code=verify_unavailable`。
- 根因：语音编辑需要 `readFocusedFieldStateForVoiceEdit()`（macOS AX）拿字段全文 + 光标/选区；ToDesk 的 AX 只暴露主控窗口，读不到被控端（`voice_edit ax_manual=0 bundle=com.youqu.todesk.mac`）→ state=nil → auto + unverified_seconds=0 → verify_unavailable；targeted 还需要 AX 写选区。不是「光标真的错了」，是读不到/不能写。
- 实测可用的远控替代（ToDesk 双向剪贴板）：Cmd+A → 被控端全选（蓝底 共 N 个）→ Cmd+C → 本机 NSPasteboard 在 ≤0.25s 内出现全文（changeCount 变）→ Cmd+End → 折叠选区并到文末（UTF-16 count）；Backspace 可删。**仅给主键设 flags 的旧 `InputInjector.sendKeyCombo` 在 ToDesk 里 Cmd+A 不选中**（flags-only 失败；真实 modifier keyDown→主键→modifier keyUp 才成，与 sendCommandV 同形）；方向键未验证到可用。
- 修复（macOS）：
  1. 新 App 层 `RemoteDesktopFieldProbe`：快照本机剪贴板 → Cmd+A → 0.1s → Cmd+C → 轮询 changeCount（≤1s）读全文 → Cmd+End → 0.15s → 还原剪贴板 → 返回 `RemoteDesktopClipboard.probedFieldState(text:)`（caret=utf16.count、sel=0）。
  2. `VoiceStickCoordinator` 新增闭包 `probeRemoteFocusedFieldState` / `selectAllRemoteFocusedField`（AppDelegate 装配）；`readFocusedFieldStateForVoiceEdit(allowRemoteProbe: Bool = false)` 仅在语音编辑指令字段读点传 true（删除、targeted 门控/evaluate、追问应答、targeted 终验），`applyMidlinePeriodStrip`（每次粘贴都跑）不传，防粘贴前乱动字段。成功日志 `voice_edit remote_probe=1 field_len=… caret=… sel=0`。
  3. 普通删除/删字/删句/删整段：探针 state 走原 planner → 原 Backspace 链。
  4. targeted 替换：`executeRemoteVoiceTargetedEdit` 走整字段重写——由 context+plan 算 `expectedFinalText` → `selectAllRemoteFocusedField()` → 0.15s → `inputInjector.paste(expectedFinalText)`（0.5s settle）→ 等 settle+restore+0.2s → 原 `finalizeTargetedEdit` 复验（探针再读）。日志 `voice_targeted remote_rewrite=1 expected_len=…`。
  5. `InputInjector.sendKeyCombo` 补真实 modifier keyDown→主键→modifier keyUp（修饰键：control 0x3B / option 0x3A / shift 0x38 / command 0x37）。
- 验证：`swift run --arch arm64 --scratch-path .build-arm64 VoiceStickTests` → **2669/2669**（新增 probedFieldState/planner 回归 + CoordinatorFsmTests 两条：远控删除出 `voiceEditDeletedChars`；远控 targeted 替换「我去北京上班」→「我去上海上班」并弹 `voiceTargetedReplaced`，均不再 verify_unavailable）。release 构建 142.66s，自签安装 `/Applications/VoiceStick.app` 并重启（02:43 PID 28914，已重连 VS-53A8）。**真机语音复测待用户确认。**
- 边界：探针用 Cmd+End 把光标视为文末（用户把光标移到中间后再下语音编辑命令会被挪到末尾）；「撤回/撤销」的既有 AX 选区链未适配；其它远控 app 未测。
