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
  语音删除/编辑（当日晚已另修：见下「追加」节）；Windows 端当时未改（2026-12-24 已同步，见「追加六」）。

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

---

## 追加二（2026-12-23 08:2x）：效率低 + 偶发「回滚到旧文本」——剪贴板还原竞态 / 多处固定等待

用户反馈：「可以实现基本的删除、替换，但是执行效率低，且执行效果不如本地输入框」。

### 日志（08:14–08:17，PID 35450）

- 成功 targeted：08:15:47.492 `voice_targeted remote_rewrite=1` → .646 `InputInjector paste` → 49.718 `voice_edit remote_probe=1` + `voice_targeted result=ok`，rewrite→ok **2.07s**（按钮松手起 ~2.6s）。组成 = .15 selectAll 等待 + .5 settle + 1.0 restore + .2 + 探针 ~.37。
- 失败 targeted 2 次，各烧 4.3s：6 次终验探针（每次 .3–1.3s）后才 `voice_targeted verify unconfirmed`：
  - 08:14:56 「把北京改成上海。」（初文「我要去北京吃炸鸡。」）：6 次 field_len=9 都是旧文 → `still_old=1` → `code=result_unconfirmed`（字段没变）。
  - 08:17:21 「把南京改成北京。」：field 34 字 → 6 次 field_len=19 → `actual_len=57` 字节 `still_old=0` → result_unconfirmed；**字段从 34 字变回 19 字**（08:16:51 时的旧内容，回滚）。
  - 失败例的第一个终验 probe 出现在 `InputInjector paste` 后 3.93s（正常 2.07s），多出的 ~1.8s 疑似 `finalizeTargetedEdit` 里 `writeTargetedSelection` 的 AX 调用对 ToDesk 主控窗口超时；随后还要等 [0.1,0.2,0.4,0.8,1.0] 重试节拍 + 每次 probe。
- 探针固定等待：Cmd+A 后 .1s、Cmd+End 后 .15s、poll 20ms、timeout 1s。

### 根因

1. **偶发回滚 = 探针 restore 旧剪贴板与 ToDesk 异步同步的竞态**：每轮 probe 结束 `restore(saved)` 把旧剪贴板写回本地 → ToDesk 异步把旧值同步到被控端 → 紧接着整字段重写 `set clipboard=expected` 后隔 .5s 才 Cmd+V，可能被前一个旧值覆盖 → 粘回旧文本（19 字正是之前某轮 probe Cmd+C 读过的字段全文）。成功为主、偶发失败。
2. **慢 = 固定等待 + 等 restore 完成 + 终验 AX 超时 + 6 次长节拍重试**。

### 修（2026-12-23 二轮）

- `RemoteDesktopFieldProbe`：不再 snapshot/restore 剪贴板（探针结束剪贴板留字段全文）；Cmd+A 后 .1→.05s（实测 0ms 复制还是旧剪贴板、50ms 成功）；Cmd+C 轮询 20→10ms、timeout 1→0.6s（实测跨机剪贴板回落 ~27ms）；Cmd+End 后 .15→.02s（事件保序）。日志 `RemoteDesktopFieldProbe probe ok field_len=… ms=…`；探针 ~370→~150ms。
- `executeRemoteVoiceTargetedEdit`：selectAll 后不再等 .15s 直接 `inputInjector.paste(expectedFinalText)`；verifyDelay 1.7→`settle(0.5)+0.15`；新增 `finalizeRemoteTargetedEdit` **不再调用 `writeTargetedSelection` 的 AX**，只以探针读回 text==expected 判成功；重试节拍 `[0.1,0.2,0.4]`（旧 [0.1,…,1.0]）。成功后的 record maintenance / undo record / toast / 失败分类与原 finalize 相同。
- 验证提前后，探针 Cmd+C 改 changeCount，InputInjector 原定 1.5s 的剪贴板 restore 被守卫跳过（不会再把旧内容写回）。
- 结果（单测 harness）：remote targeted `remote_rewrite`→`result=ok` 1.88s→0.68s；预计真机 targeted 2.6s→~0.9s；删除命令探针 ~.15s。

### 验证 / 代价

- `swift run --arch arm64 --scratch-path .build-arm64 VoiceStickTests` → 2669/2669 通过；release 134.66s；自签安装 `/Applications/VoiceStick.app` 并重启（08:30 PID 8828，已重连 VS-53A8）。**真机复测待用户确认。**
- 代价：远控语音编辑后本机剪贴板变成字段全文（不再还原；普通输入粘贴的 0.5s/1.0s 逻辑没变）。
- 仍：只有 ToDesk 实测；「撤回/撤销」未适配；探针把光标视为文末。

---

## 追加三（2026-12-23 09:1x）：鼠标选区 → 说「删除」删选区 / 输入新文本直接替换

用户：「如果我鼠标选中了某一个字符或者那一句话，我输入新内容要直接替换，如果我说删除，就要把选中内容给删掉。」

- 原状：`selectionDeleteEligible(state)` 的本地选区删分支早已存在（state.selectionLength>0 → 走一次 Backspace）；但远控 `probeState()` 一上来就 Cmd+A 全选再 Cmd+C → 用户鼠标选区被毁、selectionLength 恒 0 → 「删除」走尾删/失败。日志 08:48:04「选中删除内容。」/ 08:48:12「删除选中内容。」两句 parser 也都不认（被当普通文本 / targeted align）。
- 实测：**先 Cmd+C（不 Cmd+A）**——有选区 → 被控端复制 → 本机 NSPasteboard changeCount 变，实测 ~27ms（57 bytes / 19 字）；无选区（先 click 清空选区）→ Ctrl+C 无动作，剪贴板保持 sentinel 17B 不变。所以可以非破坏性地判选区。
- 修：
  1. `RemoteDesktopFieldProbe.probeState()` 第一步 `copyCurrentSelection()`：sendKeyCombo(win+c) → poll changeCount（10ms、0.1s timeout）→ 非空 string → `RemoteDesktopClipboard.selectedFieldState(text:)`（text=选区，caret=utf16 count，selectionLength=count）→ `selectionDeleteEligible` 命中 → 原「删选区」分支 → 1 次 Backspace 删掉整段选区。不碰远控 AX。
  2. 没有选区：timeout 后照旧 Cmd+A→Cmd+C→Cmd+End probe 全字段（每次语音编辑命令多花 ~0.1s）。
  3. 「输入新内容直接替换」：普通文本路径本来就不会调任何 remote probe（`handleVoiceEdit...` parse nil 就 return false，不读 state；`applyMidlinePeriodStrip` 的 state 读也不带 allowRemoteProbe）。新增测试锁住：普通文本输入时 probe 调用 0 次，选区留给 Cmd+V 自然覆盖。无需额外改。
  4. Parser 新增 `selectionDeleteForms` 白名单（删除选中内容 / 选中删除内容 / 删掉选中的文字 / 把选中的内容删掉… → 同裸删除 action `.deleteLastChars(defaultCount)`）：有选区 → 上游 selectionDeleteEligible 先命中；无选区 → 依旧默认尾删。用户 08:48 说过的两条现可识别。
- 验证：`cd desktop/macos && swift run --arch arm64 --scratch-path .build VoiceStickTests` → **2715/2715**（新增 `selectedFieldState` 资格、选区短语解析；CoordinatorFsmTests 远控选区 → `voiceEditDeletedSelection` + 1 Backspace、普通文本 0 probe）。release 132.52s，自签安装并重启（09:19 PID 63285，已重连 VS-53A8）。**真机等用户复测。**
- 边界：只 ToDesk 实测；若目标应用 Ctrl+C 无选区会复制别的东西，可能误判为选区（Windows 记事本没有）；无选区命令多 ~100ms。

---

## 追加四（2026-12-23 11:2x）：键盘平替——字段级删除 / 删除全部需确认 / 100 字 / 前面 N 句

用户：「想要继续来删除的时候，会提示没有可删除的语音输入…当作键盘的平替…说删除全部就删掉输入框全部内容，但多一个提示，说确认之后再删除。还可以删除100个字、删除前面三句话」。

- 日志证据：11:05 连续「删除/删掉句子」可删到 field_len=23；11:05:45 `voice_edit command=deleteLastChars(1) result=failure code=no_injection`（lastInjection.remainingText 用完后旧 L0 记录闸直接拒）。
- 根因：`evaluateVoiceEditCommand` 第一条 guard 要 lastInjection.remainingText 非空；field_scope 只做「锚定失败」的 caretFallback，上次被 invalidate 后不会拿字段全文来删。`max_chars` 默认 20 还把「100 个字」解析拒了；parser 只有「最后/末尾/后面」没有「前面」。
- 修（macOS）：
  1. 新 `VoiceEditFieldScopePlanner.plan(action:fieldText:caretUTF16:maxChars:)`：不依赖 lastInjection，按整字段 + 光标算计划。尾删字/句 → backspaceCount（在光标前）；`deleteFirstSentences` → 从文首数句（新 `leadingSentenceGraphemeCount`）→ backspaceCount=0，走整框重写。
  2. `handleVoiceEditCommandIfMatched`：field_scope 开启且字段可读/无选区时，若 `deleteFirstSentences`、`deleteLastChars(n)` 的 n>maxChars 或 n>remainingText.count、lastInjection 为空/remaining 空、或 evaluate 返回 noInjection/fieldMismatch/anchorAmbiguous/verifyUnavailable → 用 field-scope 计划。field_scope 下 parse 的 maxChars 提到 999（「删除100个字」）；成功清 lastInjection，下一次「删除」仍走 field state 可续删。
  3. 「删除全部」：新 `wholeFieldClearForms`（删除全部/清空全部/删除所有内容…，parse → deleteAll）+ coordinator `pendingFieldClear`（20s、同应用、同 generation）：先 toast「将删除输入框里的全部内容，请说确认」；「确认」→ Cmd+A→0.05s→Backspace；「取消」→取消；其它话→清挂起放行。`删除刚才的` 不算整框清除。
  4. `deleteFirstSentences` 的整框重写：selectAll → 0.05s → inputInjector.paste(newFieldText) → settle+0.15s → 探针读回 == newFieldText（重试 [0.1,0.2,0.4]）。tail field-scope 直接 injectVoiceEditBackspaces(n)（100 字 = 100×12ms ≈1.2s）。
  5. 新 L10n：voiceEditDeletedLeadingSentence(s), voiceEditFieldClearConfirm/Cleared/Cancelled。
- 验证：`swift run --arch arm64 --scratch-path .build VoiceStickTests` → **2742/2742**（新增 runVoiceEditFieldScopeKeyboardTests：parser 100字/前面3句、field planner 边界、无记录连续删除、100字、前面3句、删除全部→确认/取消）。release 149.63s；11:28 安装 PID 28354 已重连 VS-53A8。**真机待用户复测。**
- 边界：当时 Windows 端未改（2026-12-24 已同步，见「追加六」）；只测 macOS；「删除全部」以外的 deleteAll 短语（删除刚才的等）保持旧语义。

---

## 追加五（2026-12-23 11:3x）：短句/短语不带尾随标点

用户：「当我在说短句或者短语的时候，不要后面带标点符号。例如我单独说，上海，单独的词语、短语和字后面就不应该再出现标点。」

- 证据：11:07:19 说「上海」→ DebugAudio sidecar finalText=「上海。」（9 bytes）→ `Enter pending confirmation text_len=9` → 注入「上海。」。ASR final 自带标点；旧逻辑只在 <12 字跳过 LLM 精修，没处理尾标点。
- 修：新 `VoiceStickCore/ShortUtterancePunctuation.swift`（≤12 grapheme 去掉末尾 。．.！!？?；;，,、：:…～~ 的连续标点；整串标点/「句号」独词不剥；长句不动）。`finishWithFinalText(_ rawText:)` 入口先 `let text = ...strippingTrailingPunctuation(rawText)` 再走 voice edit/精修/翻译/粘贴；日志 `short utterance punctuation stripped raw_len=… out_len=…`。阈值与既有 `kRefineMinChars=12` 一致。
- 验证：`swift run ... VoiceStickTests` → **2752/2752**（新增短句标点测试；既有 midline/align 用例的短文本改为 >12 字并关精修，保持原测试意图）。release 128.63s；11:41 安装 PID 39202 已重连 VS-53A8。真机待测。

---

## 追加六（2026-12-24）：Windows 端同步 ToDesk 远控窗口探针（v2.7.0 前置）

用户：「ToDesk 远控窗口探针需要同步给Windows，验收无误后可以发布v2.7.0」。

- 新增 `desktop/windows/src/remote_desktop_clipboard.{h,cc}`：Windows 进程名小写子串判据（todesk / anydesk / rustdesk / teamviewer / sunlogin / mstsc / rdclient / splashtop / vncviewer / winvnc / vmware / virtualbox / parallels）；settle 500ms、restore 1000ms、成对符号 150+settle=650ms；probed/selected state（`selection_collapsed=false` 表示有选区）；剪贴板文本先 CRLF→LF 归一。
- 新增 `desktop/windows/src/remote_desktop_field_probe.{h,cc}`：`ProbeState()` 先 Ctrl+C 读选区（100ms 窗，有文本即返回 selected state）；无选区 Ctrl+A → 50ms → Ctrl+C → 最多 600ms 读全文 → Ctrl+End；`SelectAll()`。不 snapshot/restore 剪贴板（对齐 macOS 二轮修复的异步同步竞态语义）。仅语音编辑指令轮调用，普通正文不调。
- 协调器接线：主语音编辑读链、field_scope 全文读、targeted 门控与全文读、clarify 读链、`ReadFieldFullTextWithFallback` 的 UIA 失败后、targeted 尾窗终验等，在前台命中远控词表时走 probe；`ExecuteVoiceTargetedEdit` 命中远控时改走 `TryWholeFieldPasteRewrite`（Ctrl+A → ReplaceAllWithPaste 终态全文 → 探针读回终验）。
- `input_injector_win.cc`：读前台窗口 exe 名（QueryFullProcessImageName）判远控 → Paste pre-CtrlV 等待 40→500ms、restore 150→1000ms；ReplaceAllWithPaste 累计等满 500ms 再 Ctrl+V；成对符号 Left 回移 150→650ms。日志 `InputInjector paste remote_desktop settle_ms=500 restore_ms=1000`。
- 解析器补齐 `kSelectionDeleteForms`（与 macOS `selectionDeleteForms` 逐字一致，27 条）；Win32App 装配 `SetRemoteDesktopFieldProbe(CreateRemoteDesktopFieldProbe(&input_injector_))`。
- 验证：GitHub Actions CI run `51495740479` → Windows build + ctest **success**（`voicestick_windows_tests` Passed 154.79s；`100% tests passed out of 2`，integration 无 key SKIP）；新增单测覆盖远控全字段删除、远控选区删除、普通正文 0 probe、远控 targeted 整字段重写（不走 UIA select）、词表/延时/state/选区短语。**尚无 Windows 真机 ToDesk 复测**。
- CI 门禁：`macos-14` hosted runner 已不可用（`The configuration 'macos-14-arm64-us-default' is not supported`，macOS job 0s 被取消）；改 `runs-on: macos-latest`（commit `61982136`）。
