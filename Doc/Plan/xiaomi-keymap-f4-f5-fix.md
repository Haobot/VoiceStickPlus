# 按键映射 F4/F5 修复设计（物理键盘污染与扩展键注入）

> 关联：[用户反馈台账](user-feedback-backlog.md) F4（P0）/F5（P0）；消费端模型 [xiaomi-keymap-consumer.md](xiaomi-keymap-consumer.md)。
> 状态：已实现（Windows 端），**真机验收未做**。代码行号以本提交时点为准。

## 1. 问题与根因

### F5：映射方向键产出小键盘数字

`XiaomiKeymapHook::InjectVks` / `InputInjectorWin::SendKey` / `SendKeyCombo`
注入合成键时只发 `wVk` + `MAPVK_VK_TO_VSC` 扫描码，无 `KEYEVENTF_EXTENDEDKEY`。
方向键/Home/End/PageUp/PageDown/Insert/Delete 是扩展键，缺标志时被 Windows
解释为小键盘等价键（NumLock 开：数字 8/2/4/6；关：导航键）。

### F4：配置映射后物理键盘方向键/回车失去长按连发

原「keyup 后置决策」模型（2026-09-07 定案）的已知取舍走到极端：keydown 一律
吞 → 按住期间系统内**没有 down 状态**（OS auto-repeat 的 keydown 也被吞）→
keyup 放行后 BREAK 判定物理键才补偿一次 down+up（合成键不触发 OS 连发）→
「按住 ← 光标只左移一次，且在松手后」。

**核心约束**：keydown 时刻用户态拿不到任何设备证据（LL 钩子结构无 hDevice；
物理键与遥控器键的 VK/扫描码/LLKHF_EXTENDED 全同），纯用户态无法在按下瞬间
区分归属。

## 2. 修复设计（三层递进）

### F5：`IsExtendedKeyVk` 静态集合 + 三处注入原语统一补标志

- `key_spec.h/cc` 新增 `IsExtendedKeyVk(UINT vk)`：静态扩展键集合（方向/导航/
  右修饰/数字键盘除号/媒体音量/浏览器/启动键；`VK_NUMLOCK` 有 0x45/0xE045
  歧义，保守按非扩展）。
- `XiaomiKeymapHook::InjectVks`、`InputInjectorWin::SendKey` 统一加标志；
  `SendKey` 同时补 `wScan`（第三方输入法依赖）；`SendKeyCombo` 主键 down/up
  改走 `SendKey`（消除重复）。
- **证伪记录**：最初用 `MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX)` 返回值高位
  0x0100 判定（文档语义），本机实测（Win11 26300，2026-11-08）对 VK_UP 返回
  0x48 **不带高位**，文档语义落空——改静态集合，测试钉死 34 个键。

### F4-a：恒等映射放行

`XiaomiKeymapInterceptor::OnKeyDown` 开头：映射 spec 无修饰键且目标 VK ==
原生翻译 VK（如遥控器「up」→`up`、「ok」→`enter`）→ keydown 直接放行、不登记
pending。原生翻译即映射语义（扩展键标志/OS 连发/组合键全原生正确），拦截无
收益且误吞物理键盘同名键。**恒等映射场景 F4/F5 同时消失**（连发与组合键由 OS
原生路径接管）。带修饰键的同 VK 映射不放行（会漏出无修饰原生键）。

### F4-b：repeat 直通 + MAKE 回撤

- `Pending` 增加 `RepeatState {kNone, kPassthrough, kWithdrawn}`。
- **repeat 直通**：pending 中的 OS auto-repeat keydown（同键第二次 down）到达
  → 放行 + 置 `kPassthrough`，后续 repeat 持续放行到 keyup。驱动层对真实按住
  状态产生 repeat，合成键不触发 OS 连发——放行真实 repeat 流是恢复物理键盘
  长按连发的唯一途径。节拍 = OS 原生（InitialDelay ~500ms 后连续）。
- **防重**：直通后松手，BREAK 物理判定与兜底超时**不再补偿**（系统已有完整
  down…up 流，补偿会多触发一次），仅清 pending。
- **回撤**：放行的 repeat 产生 MAKE raw（带 hDevice）。Raw Input 线程把 MAKE
  沿也转主线程（`kMsgMakeEvidence`），`OnMakeEvidence` 判定直通中的键若来自
  遥控器 → 注入原生 up 终止漏出 + 转 `kWithdrawn`（后续 repeat 继续吞），松手
  后 BREAK 判定仍注入映射。物理键 MAKE → 忽略（直通继续）。

## 3. 已知取舍（真机验收重点）

| 场景 | 行为 |
|---|---|
| 物理键长按（>500ms） | 首格延迟到 repeat 起始（~500ms）才动，之后 OS 原生节拍连发 |
| 物理键单击（<500ms） | 不变（keyup 后 ~3ms 补偿 down+up） |
| 遥控器单击非恒等映射 | 不变（keydown 吞、keyup 后注入映射） |
| 恒等映射（方向键→方向键等） | 完全放行：连发/组合键原生，物理键盘零影响 |
| 遥控器长按非恒等映射 | **若遥控器长按产生 OS repeat**（未真机验证）：先漏一格原生键（~20ms 后 MAKE 判定回撤），松手注入映射；若不产生则行为与之前完全一致 |
| 遥控器长按恒等映射 | 完全放行：连发恢复（原生节拍），优于原「松手触发一次」 |
| MAKE 消息量 | 特征表命中键的每个放行 MAKE 一条 PostMessage，主线程 O(1) 忽略；普通字符键不命中不产生 |

## 4. 真机验收清单

1. **F5**：NumLock 开/关两种状态，映射方向键 → 光标移动（非数字）；映射
   Home/End/PgUp/PgDn 同验；Ctrl+方向组合正常。
2. **F4-a**：映射「up→up」后，物理键盘按住方向键连发正常、遥控器方向键正常
   （恒等放行路径）；物理键盘其余按键零影响。
3. **F4-b**：映射「home→ctrl+shift+v」（非恒等）后，物理键盘按住方向键连发
   （节拍与系统一致）；遥控器单击 home 触发 Ctrl+Shift+V；遥控器**长按**
   home 观察是否漏出原生 Home（MAKE 回撤是否生效，回撤后映射仍触发一次）。
4. **回归**：遥控器单击/长按映射（含 tap 直触发三键 back/音量）、BREAK 丢失
   兜底、组合键映射（win+down）、映射热更。
5. 观察日志：`swallow-down`/`break-physical-compensate`/`make-remote-withdraw`
   标签的时序与频率。

## 5. 测试

- `core_tests_device_misc.cc` `TestKeySpecExtendedKeyFlag`：扩展键判定 34 键钉死。
- `core_tests_xiaomi_usage_tap.cc` 状态机批：恒等放行（含带修饰键不放行）、
  repeat 直通、直通防重（BREAK/兜底）、遥控器回撤（up 终止 + 回撤吞 + BREAK
  映射）、物理 MAKE 忽略、无 pending MAKE 忽略。
