# 小米网关后续实施计划（2026-09-18 拟定）
> 状态：部分实施（实证：gateway_target@main.c + control_cmd_contract_test；余项分散跟踪于 backlog。核销 2026-10-08/N10）
> **2026-12-23 更新：P1 目标切换器已移除**（用户实测无使用场景；键鼠跨主机穿越与远控有 myKVM、ToDesk 等成熟替代，不在 StickS3 上做切换）。本文 P1 条目及设计稿均为历史记录，见 `Doc/Plan/xiaomi-gateway-p1-switcher.md` §0。

> 上游：`Doc/Plan/xiaomi-remote-stick-gateway.md`（方案 + §6.3 问题链 + §8 分期）、
> `Doc/Plan/windows-app-os-pairing.md`（桌面端配对口径）、
> `Doc/Expe/xiaomi-gateway-voice-key-and-hid-passthrough-2026-09-18.md`（经验）。
> 工期数字是经验量级判断，非承诺；每阶段开工前应先 spike 掉该阶段最大的未知。

## 0. 已验收的基线（不要重做）

| 能力 | 状态 | 取证 |
|---|---|---|
| Windows：遥控器语音端到端出字 + 全部按键直通 | ✅ 2026-09-18 | 方案 §8.1、app 日志 `button_down/up source=xiaomi` |
| Windows：app 配对自动完成系统蓝牙配对（解绑自动清除） | ✅ 2026-09-18 | `os unpair: removing` ⇒ `VS os pairing bonded` ⇒ `stage=ready` |
| 失效恢复补回系统配对（HOGP 不再静默失效） | ✅ `e0db7c63` | 构建 + CTest 2/2 |
| 僵尸会话可识别并提示用户 | ✅ `e0db7c63` | 真机日志已触发 |

## 1. 排序原则

1. **先消除会反复咬人的稳定性问题** —— 今天的排查成本几乎全来自「静默失效 + 复现路径不确定」。
   不先收敛它，后面每做一次联调都要重付一次代价。
2. **再做用户明确要的 Phase 3 切换器**（StickS3 作为唯一枢纽切目标）。
3. **补验收** —— 已交付但没真机验收的功能不算完成（P1 按键映射、macOS）。
4. **最后技术债与发布**。

## 2. 阶段

### P0 — 僵尸会话自愈（约 1-2 天）★ 最高优先

> **✅ 已交付（2026-09-19，commit `1557276e`）**：设计 `Doc/Plan/xiaomi-gateway-p0-zombie-self-heal.md`、
> 经验 `Doc/Expe/ble-zombie-self-heal-2026-09-19.md`。
> 真机结果：连续 4 次重启**全部自动回到 `stage=ready`**（最快 10.4s），全程零人工干预、
> 零系统设置改动；A/B 梯度均未被触发（轻量路径就够）。
> **决策点 1（§3）已定案并修正**：采用 C，但**B 从「unpair + radio reset + PairAsync」改为
> 「只重置 Bluetooth radio」** —— 真机实测 unpair 会删掉 HOGP HID 节点、而 `PairAsync` 在设备
> 已被 app 连上时必失败（status=19 Failed，12/12 复现），首版这样把按键直通弄死了。
> 附带发现：`device_info` 是本连接第一个通知、常被 BTHLE 吞掉（约半数连接收不到），
> 活性证明补发 `battery_status_request` 主动索要回包。
>
> **✅ 未闭环部分已定案并修复（2026-09-19 12:00，commit `d05f1676`）**：根因不是加密上下文，
> 而是 **Windows 缓存了 CCCD 值**——要写的值与缓存相同就不发空口包，设备侧永远收不到订阅。
> 修复=订阅前先写 `None` 再写 `Notify`（缓存击穿）。真机验证：连续失败 3 小时 11 分的状态
> 换上新构建后 696ms 恢复。详见 `Doc/Expe/ble-cccd-cache-subscription-not-delivered-2026-09-19.md`。
> 下面这段保留的是当时的推断过程（已被上述结论取代）：
>
> **⚠️ 当时的未闭环记录（2026-09-19 真机补充）**：`OS 已配对 + 设备重启后被系统 HID 宿主抢占`
> 的窗口内，app 的一切重连（含 B 级 radio reset）都落在 Windows 本地缓存上「假成功」
> （判据：`polls=0` + 订阅毫秒级完成 + 零入站），梯度无法恢复；实测两次都是设备
> **3.5 分钟后自己重新广播**、app 1 秒即恢复（另一次是用户手动重新添加设备）。
> 也就是说：**快速重启场景已自愈（4/4 通过），HID 宿主抢占场景仍做不到「无需用户干预」**。
> 完整轨迹与下一步方向见 `Doc/Expe/ble-zombie-self-heal-2026-09-19.md`「观察 E」。
> 另：自愈全程不删系统配对，按键直通始终完好（本次已核对 `Enum\BTHLE` 节点与 HID 键盘节点）。

**问题**：设备重启 → LTK 轮换 → WinRT 缓存的加密上下文失效 → CCCD 订阅与写入全部「假成功」
（设备侧 `state_sub=0`）⇒ `voice_ble_is_ready()` 恒假、录音被拒 ⇒ 语音静默失效；
且此时设备已被系统 HID 宿主连上并停止广播，app 重扫永远等不到。

**现状**：能识别 + 弹气泡指引，但**仍需用户手动到系统设置重配一次**。

**目标**：无需用户干预即可恢复；**且自愈失败时不得破坏当前可用的 HOGP 按键直通**。

**候选动作序列（待定案，见 §3.1）**：
- A. 仅回收 WinRT 侧对象（`Close BluetoothLEDevice` + `GattSession`）后重连 —— 最轻，未知能否清掉 OS 层缓存
- B. 复用现有恢复路径全量（unpair + radio reset + `PairAsync` 重建）—— 最彻底，代价是一次全链路中断且失败会弄坏按键
- C. 先 A，A 无效再退 B（**倾向推荐**，需真机验证 A 是否够）

**验收**：设备重启后，不改任何系统设置，app 在约定时限内自行回到 `stage=ready` 且 `state notify` 恢复流动；
连续 N 次重启无人工干预。**注意**：设备重启本身仍会产生新 LTK，这是 BLE 加密的固有行为，
本阶段只解决「app 能否自愈」，不解决「LTK 为何轮换」。

**风险**：A 无效 → 回到 B 的全链路中断代价；需在真机上量出 A 的成功率再决定默认策略。

### P1 — Phase 3 切换器（约 3-5 天）

> **基本完成（2026-09-20）**：设计稿 `Doc/Plan/xiaomi-gateway-p1-switcher.md` +
> `Doc/Plan/xiaomi-gateway-direct-atvv-suppression.md`（用户已按推荐项批准）。
> 1→5 步代码全部落地并真机验证：`gateway_status` 小帧 + 目标表（NVS）+ 桌面端主机名上报 + `gateway_switcher`
> 纯逻辑状态机 + NimBLE 接线 + **侧键切换器**（短按预览浮窗 / 再按轮流切换；编码器恢复旋转+录音）。
> **已真机验证**：切换 ≤2s（avg 690ms）、小米链路零断开、目标机恢复 2.5s、侧键预览/超时、无 crash；
> **网关模式 BLE OTA 100% 通过**（三个根因修复，见下）。**未验证**（需人手/第二台机器）：非目标拒绝、多目标来回。
> 全天复盘见 `Doc/Expe/gateway-p1-ota-session-2026-09-20.md`。

**目标**：StickS3 作为唯一枢纽，遥控器只与它配对，由它在多个目标（Win / Mac）之间切换按键与语音的去向。

**现状核实**：`gateway_switcher` **零实现**；但底座已就位 —— `MAX_BONDS=6` / `MAX_CONNECTIONS=3` 已按 §5.1 调整。

**交付物**：
1. 目标表（NVS 持久化 {名称, 主机地址, 类型}，上限 4）
2. `gateway_switcher` 纯逻辑状态机（host 单测，沿用 §7 TDD 纪律）
3. 侧键切换器（短按预览 / 再按轮流切换）
4. 屏幕状态显示（「已连接：<目标>」）

**已由今天真机结论澄清的机制**（避免重新踩）：
- 切换 = 断开当前目标 → `s_connected=false` → 现有看门狗自动重开广播 → 新目标凭心跳/扫描重连。**不需要新造广播机制**。
- **小米链路（central 侧）与目标链路（peripheral 侧）互不干扰**，切换期间保持不断。
- 切换后目标侧 app 存在僵尸风险 → **依赖 P0**。这是 P0 排在前面的直接原因。

**验收**：切换 ≤2s（§5.5 预算）；切换后新目标上语音与按键均可用；切换期间小米链路零断开；
多目标来回切换 ≥10 次稳定。

### P2 — macOS 端网关适配（约 2-4 天，可与 P1 并行）

> **设计稿已产出（2026-09-20）**：`Doc/Plan/xiaomi-gateway-p2-macos.md`（现状核实带行号证据、
> 交付物设计、HOGP 系统配对的 spike 三问、分步验收）。
> **✅ 代码已交付（2026-09-22，含前置的 macOS 构建修复）**：此前 macOS 端自 2026-09-08 起
> 无法编译（`bffa235` 只提交了使用方、定义方在未合并的 feat/add-MiRemote 分支）——已合并
> 该分支并重建缺失类型，`swift build` + 测试 runner 467/467 全绿（见 P2 设计稿 §8）。
> 网关适配三项代码交付完成：`gateway_key` 解析与注入、`gateway_target_info` 主机名上报、
> `gateway_keymap_set` 路由表下发（设计稿 §1 交付物 1/4/5；`gateway_status` 信息性日志）。
> **未完成（需真机）**：HOGP 系统配对 spike 三问（设计稿 §3.2/§5）、配对引导文案（依赖
> spike 结论）、语音/按键/软件路由键真机验收（含 P3 §5.6 时延口径）。

**现状核实**：`desktop/macos` 里**网关相关代码为零** —— 麦克风音频归一化在固件侧完成，
所以理论上音频/状态通道零改动，但下面两项缺失。

**交付物**：
1. `gateway_key` 事件解析（软件路由键）—— ✅ 2026-09-22 交付
2. HOGP 按键直通的系统配对引导 —— **macOS 无 Windows 式 `PairAsync`**，
   需先 spike：能否用 CoreBluetooth 访问受保护特征拉起配对，还是只能引导用户在系统设置里添加为键盘
3. 语音链路真机验证（预期零改动，但必须实测）
4. `gateway_target_info` 主机名上报 —— ✅ 2026-09-22 交付（设计稿 2026-09-22 补列）
5. `gateway_keymap_set` 路由表下发 —— ✅ 2026-09-22 交付（设计稿 2026-09-22 补列）

**验收**：Mac 上语音、按键直通、软件路由键三项均可用；配对引导不给用户制造「配两遍」的新负担。

### P3 — 验收补齐（约 1-2 天）

| 项 | 现状 | 验收口径 |
|---|---|---|
| P1 按键自定义 | 代码已交付（Windows 有 `kMenuXiaomiKeymap` 对话框 + `gateway_keymap_set/get` 协议，固件侧已接线） | 对话框配动作 → 软件路由 → 桌面端注入，逐键实测 |
| macOS 语音端到端 | 未测 | 与 Windows 同口径 |
| 时延增量 | 未测 | §5.6：总增量 ≤80ms（分段实测：小米→Stick、固件处理、Stick→目标） |

### P4 — 技术债与发布（约 1-2 天）

| 项 | 说明 |
|---|---|
| **✅ 已修复（2026-09-20）：`device_info` 首帧在 MTU 协商完成前被截断** | 根因：订阅回调里立刻推初始状态帧串，而连接时自己发起的 MTU 交换还没回来（`att_mtu=23` ⇒ 20B 预算 ⇒ 235B device_info 截断）。桌面端解析失败 → 订阅存活证明超时 → 僵尸重连风暴（网关切换后目标机 14–26s 才恢复）。修复：MTU≤23 时挂起帧串，`BLE_GAP_EVENT_MTU` 到达后再推（+1.2s 兜底定时器）。实测：截断告警归零，切换后 app 恢复 2.53s（原 14–26s）。详见 `Doc/Plan/xiaomi-gateway-p1-switcher.md` §4.3 |
| `CONFIG_BT_NIMBLE_LOG_LEVEL` | 现为 DEBUG，是 2026-06-28 `81c37c6b` 的既有设置（非本次调试引入）；是否回 WARNING 待定 |
| `start_ext` 失败步骤标签 | 失败点位于 `"opus"` 赋值之前，屏幕显示 `Audio wait:…` 有误导；一行改 |
| 网关模式下 BLE OTA 断链 | 实测在 ~197KB 处断链（本次已改走 COM19）。**OTA 是发布路径**：要么定位，要么明确网关模式只支持串口升级并写进文档。**2026-09-20 补第二个样本**：一次 **0% 即失败** —— `0x80650008 属性需要身份验证`，而固件 `ota_rx` 并未要求加密（`voice_ble.c:711`）⇒ 是 **Windows 对已配对设备的写入策略**在未加密链路上拦截。两例可能同族（链路安全状态 vs Windows 缓存认知不一致），建议合并定位。**2026-09-20 06:3x 复现失败**：设备刚被串口复位、app 处于重连中时触发 `--ota`，app 因 `connected_devices_` 为空**静默放弃**（日志无任何 OTA 行，只有气泡提示）——复现前必须先确认 app 日志 `stage=ready`，否则白跑一轮 | **2026-09-20 三次修复与现状**：①`ota_state` 订阅曾是**裸 `co_await` 无超时**（state/audio 都套了 `WriteCccdBestEffortAsync`+`when_any(kSubscribeTimeout)`，唯独 OTA 路径漏了）——设备侧日志 `subscribe attr=37 notify=1` 证明写已到达并登记，只是 Windows 的完成回调没来 ⇒ OTA 永远卡 0%（P4 记账的 `0x80650008 属性需要身份验证` 是同一处另一种表现）；已改成同款两步 + 超时不中止流程，**修复后 OTA 立刻开始传输**（`chunk_size=232 max_pdu=247 write_without_response=true`，实测到 393KB/25%）。②但**传输中途仍会停**（一次停在 393KB 后不再前进，设备同时仍在发 battery 通知），原因未定。③**本机存在数小时级整机冻结**（12:19→15:37 日志时间戳跳变 3h18m），冻结期间的「停住」观测一律不可信——**下一步复现必须同时采设备串口 + 用时间戳先排除冻结**（本次没采到设备日志，是方法论失误）。详见 `Doc/Expe/ble-cccd-cache-subscription-not-delivered-2026-09-19.md` 追加节。 **2026-09-20 15:4x 代码层分析与加固**：桌面侧 OTA 数据通道原先**两处无上限等待**——①每个分块 `WriteValueAsync` 是裸 `co_await`；②流控门（`offset > device_confirmed_written + 48KB` 时 20ms 空转等设备确认）没有停更检测。实测「传输中途停住且**没有任何日志**」正与①一致（app 卡在写等待上，用户只看到进度条不动）。已加两道保险：`kOtaWriteTimeout{5s}`（分块写超时即失败并报 offset）与 `kOtaConfirmStallTimeout{15s}`（设备进度停更即失败并报 sent/confirmed）。**固件侧嫌疑（待证）**：`esp_ota_write()` 是在 **NimBLE GATT 写回调里同步执行**的（`voice_ble.c:260`），flash 擦写在 BLE host 任务上下文会长时间关 cache、饿死协议栈——与实测吞吐仅 ~9KB/s（MTU 247 + WriteWithoutResponse 应有 50–150KB/s）、以及设备一旦进入长擦写就完全不再 drain 相符。**下一步实验**：固件加埋点（每 32KB 记录 `esp_ota_write` 单次耗时与最大耗时、回调返回间隔），同一窗口内采设备串口 + 看桌面侧是否触发新加的写入超时；若确认，则把 OTA 数据搬离回调（队列 + 独立任务）再测。 **2026-09-20 16:0x 真机带埋点复现（关键证据）**：在固件侧加了 OTA 吞吐/停摆埋点后重跑，结论有三条： **2026-09-20 16:3x ✅ 定位并修复（真机 OTA 100% 通过）**：
①**真根因**：桌面端「已配对设备广播 ⇒ 旧链路已死」的陈旧会话守卫——Windows 的广告 watcher
会在扫描进行中**送来延迟/复用的广播报告**，守卫据此拆掉**正在高速传输、每秒都有业务通知**的会话
（两次复现都在开始后 ~30s、16–17%；与 firmware availability 日志同刻是巧合——那是断连的后果不是原因）。
设备侧证据：看门狗在断连后仍持续打印 OTA stalled written=298352 两分钟、ota_clear_state 从未被调用 ⇒
设备一直以为连接还在、数据也一直在写——是 app 自己把活会话拆了。
②**修复**（ble_central_win.cc HandleAdvertisement）：加「会话仍活着」否决——有固件升级在跑，或 1s 内仍有
入站数据，就不拆会话（真重启的设备 1s 内发不出数据，不影响原僵尸恢复）。真机：16:31:18 命中一次
ignoring advertisement for VS-53A8 (session still active: ota_in_progress)，随后 OTA 100% 完成、
设备重启回连 778ms。
③附带收紧流控（8KB 回传间隔 + 24KB 在途窗口，原 32/48），**非根因修复**，是上一轮降突发实验的保留项，
与 veto 同一次运行一起验证通过，但未单独证明其必要性。
④侧结论：桌面单元测试 TestClipboardVaultMultiFormatRoundTrip 本轮两次失败（VaultGetBytes 断言），
失败点随剪贴板内容漂移——是剪贴板测试与用户实机语音粘贴并发抢剪贴板的既有 flaky，与本次改动无关（集成测试 0 失败）。
①**证伪 flash 慢**——`write_max=1ms`（每次 232B 分块写耗时 ≤1ms），吞吐稳定在 ~13–20KB/s；
②**在途窗口有硬约束**：收紧到 8KB 会与固件 `OTA_PROGRESS_NOTIFY_BYTES=32KB` 的进度回传间隔死锁
（app 在 8KB 停下等确认、设备要到 32KB 才回传），已恢复 48KB 并把约束写进代码注释；
③**真正的失败是链路被对端丢弃**：16:08:26 传输到 ~230–278KB（16%）时 app 侧 `device disconnected`，
而**设备侧完全没察觉**——它的新看门狗持续打印 `OTA stalled 46883ms…127883ms without data:
written=278632 write_max=1ms gap_max=494ms` 长达两分钟（若设备收到过断连事件，`ota_clear_state` 会停掉看门狗）。
即：**Windows 侧丢了 ACL 链路，设备仍以为连接在、OTA 会话仍 active**。用户侧看到的气泡即
「Device disconnected during firmware update. 16%」。设备最后写到 278632 字节，比 app 确认的 229448 还多，
说明数据本身传得没问题，是链路后半段被单方面掐断。
**下一步（按嫌疑排序）**：①降突发——固件把进度回传间隔从 32KB 降到 8KB（细化流控），桌面把在途窗口压到
~24KB，避免一次灌 48KB（≈200 个无确认包）把控制器缓冲打满；②在 OTA 期间降低对小米 central 链路的占用
（网关模式下设备同时维持 HID + 目标 + 遥控器三条链路）；③若仍掉链，抓 Windows 侧 `Microsoft-Windows-Bluetooth-*`
事件日志确认是控制器超时还是协议栈主动断开。
| 版本与发布 | `VERSION` ↔ `firmware/version.txt` 同步；走 `Doc/Ref/release.md` |

## 3. 待定案决策点

1. ~~**P0 的自愈力度**：A / B / C（§2-P0）—— 建议先花半天真机量 A 的成功率再定。~~
   **已定案（2026-09-19）**：采用 C；实测轻量路径（广告拆陈旧会话 + zombie-suspect 免退避重试）
   已足够，A 级作为兜底保留、B 级重定义为「只重置 radio」（绝不 unpair，见 §2-P0 结果行）。
2. **P1 的切换交互（已定案）**：侧键短按预览当前目标、3s 内再短按轮流切换；目标数上限默认 4。
3. **P2 是否本期排期**：Mac 是硬需求还是可以先只支持 Windows。
4. **P4 的 OTA 取舍**：定位网关模式 OTA 断链，还是明确网关模式只走串口升级。

## 4. 依赖关系

```
P0（僵尸自愈）──┬─→ P1（切换器；切换后 app 重连依赖 P0）
                └─→ P2（macOS；同样依赖会话可靠性）
P1 与 P2 可并行；P3 依赖 P1/P2 的产物；P4 独立，可随时插入。
```

## 5. 阶段性风险

- **P0 的 A 方案可能无效**：WinRT 的加密上下文缓存层级不在应用可控范围（现有代码注释已指出 BTHLE 驱动
  在 controller 级别另有 key cache）。若 A 无效，只能在「全链路中断一次」与「等待用户手动重配」之间取舍。
- **P1 的多目标**：每个目标都需要一次系统级配对（BLE HID 固有），目标数增加会放大配对与 LTK 轮换的复杂度。
- **P2 的 macOS 配对**：macOS 没有等价于 `PairAsync` 的公开 API，最坏情况只能引导用户手动添加键盘，
  这会削弱本计划在 Windows 上刚达成的「一站式配对」体验 —— 需在 spike 后决定话术。

## 2026-10-02 追加：2.4.8 Mac 端「遥控器缺支持/语音键无效」排障定案与待办

用户报告 2.4.8 Mac 端「缺少小米遥控手柄支持 + 语音键无法输入」。现场诊断（Mac 测试机）：

- **根因 1（配置态）**：Mac 是全新环境——`config.toml` 由 v2.4.8 构建链从 Windows MSI 模板落种（提取凭据用），带入 Windows 签名机的 `paired_device`（VS-53A8）与若干 Windows 专有字段（已清洗 `debug_audio_dir` 等）。**Mac 侧从未与 StickS3 建立过连接**，且 StickS3 若仍连着 Windows 机则不广播（看门狗广播仅在无连接态），Mac 扫描零发现（实测 debug 二进制 14s 无发现日志）。遥控器在恒定网关固件下只与 StickS3 配对、不直连 Mac——**首次使用必须在 Mac 上完成一次 StickS3 直连配对**（进入固件目标表），此后才能用侧键切换器把语音/按键目标切到 Mac。
- **根因 2（产品缺口，两端同构）**：网关模式下桌面端没有自然途径获得 RC 设备条目（遥控器不直连）→ 托盘「遥控器设置/按键映射」菜单（按 paired RC 条目显示）不出现；Mac P2 已实现「无 active RC 回落全局默认路由」，功能可用但不可自定义。**待办：网关模式下 RC 条目获取路径**（固件上报在场 RC / 设置页手动添加条目）。
  **→ 2026-10-12 部分处置（不等 RC 条目，走 Windows b65baf3 同款路线）**：macOS 已补 StickS3 设备子菜单「按键映射…」网关入口（编辑新增的根 `[buttons]` 全局表，与协调器路由推导/`gateway_key` 消费同源）+ 控制通道就绪补推钩子（修复 didConnect 时刻 `gateway_target_info`/`gateway_keymap_set` 182/182 被 `skipped` 丢弃、特征发现后无人补推的断链——即「除录音键外其他按键没作用」的桌面侧根因）。RC 条目获取路径待办保留（遥控器设置 gain_db 等仍需 RC 条目）。
- **P2 真机验收仍然欠着**（语音/按键/软件路由键 + 「系统配对与 app 连接共存」spike）——2.4.8 发布说明面向测试人员，此项验收排进最近真机窗口。
- 教训：**用 Windows MSI 模板落种 Mac config 前必须过滤**（paired_device/设备覆盖表/Windows 路径字段），只保留凭据与通用偏好；本次手动清洗，后续应做成脚本。
