# Claude Code 记忆蒸馏：Voice Stick 长期参考

- 来源：Claude Code 在本仓库（`C--Dev-FFE-George-voicestick`）约 80 条项目记忆的蒸馏，时间跨度 2026-06 至 2026-07-17。
- 蒸馏日期：2026-07-17。
- 增补：2026-07-25（Kimi Code 会话）——§3.10 BLE 僵尸链路与快速重启回连、§2.4 串口采集增补、§8 新增回连观察项。
- 用法：按需查阅，不必全读。排查问题先按章节定位相关条目；条目中的寄存器值、阈值、毫秒数、文件:行号、命令行均为当时的实测结论，改动前先核对代码是否已漂移。
- 约定：仓库内文档引用均为相对路径（如 `Doc/Plan/xxx.md`）；桌面端日志指 `%LOCALAPPDATA%\VoiceStick\VoiceStickApp.log`（**不是** Roaming 的 `%APPDATA%`）。
- 增补 2026-12-23：网关目标切换器（侧键切换器、目标表、`gateway_target_info` 等）已移除，见 `Doc/Plan/xiaomi-gateway-p1-switcher.md` §0；文中相关条目为 2026-09/10 的历史结论。

---

## 1. 固件 / 音频链路

### 1.1 ES8311 增益与 ALC（当前生效配置）

近场（<15cm）ASR 变差的根因是 **PGA 过高致 ADC 硬削波**（非 SNR 问题——固定增益同倍放大信号与噪声，不改变 SNR）。解法：降 PGA + 启用 ES8311 硬件 ADC ALC。嘴距 5cm vs 15cm 声压差约 +19dB。

**位域权威源是 Linux 主线 `sound/soc/codecs/es8311.h`**（raw.githubusercontent 拉取；cgit 返回 418），不能信 `managed_components` 里 `es8311_reg.h` 的用途注释——曾按注释臆测位域写反（写 `0x23`，bit7=0），致 ALC 两年未生效而编译日志全绿。`esp_codec_dev_write_reg` 写任意值都返回 OK，此类 bug 只有行为（电平不自适应）能暴露。

正确位域与当前生效值（`audio_pipeline.c` init_codec，2026-07-10 后）：

- PGA = 24dB（36→24→18→24 演进；18 是 ALC 未生效期降的，ALC 生效后回升；PGA 是 3dB 离散步进，`set_in_gain` 传小数会被截到最近档）。
- REG18(0x18) = `0x83`：bit[7]=ALC_EN=1，bit[6]=AUTOMUTE_EN=0，bit[3:0]=winsize=3（短响应）。
- REG19(0x19) = `0xC0`：bit[7:4]=maxlevel=12（≈-7.8dBFS，目标峰值≈13600；原 8≈-11dBFS 实测微信模式解码峰值仅几百~5000 故上调），bit[3:0]=minlevel=0（-30dBFS）。
- REG1A(0x1A) = 0x00（automute off，避免误判停顿为静音）。
- REG1B/1C **不写**：保留 es8311_open 默认（0x1B=0x0A、0x1C=0x6A），其中 HPF 在 REG1C(ADC8) bit[5]（`ES8311_ADC8_HPF_SHIFT=5`），不写即不破坏。

调参方向：呼吸感(pumping)→调大 winsize 或降 maxlevel；底噪放大→调高 minlevel；响度不足→调高 maxlevel（越接近 0dBFS 越易削波）。内核 `es8311_level_tlv` 等 TLV 声明是 dB 映射的权威依据。写寄存器用公开 API `esp_codec_dev_write_reg/read_reg`（esp_codec_dev.h 第 65/75 行），在 open+set_in_gain 之后追加即可。详见 `Doc/Plan/es8311-alc-bitfield-fix.md`、`Doc/Plan/audio-gain-tuning.md`、`Doc/Plan/wechat-audio-level-fix.md`。

### 1.2 I2S 通道生命周期（esp_codec_dev 所有权）

录音启停报 `i2s_channel_disable: the channel has not been enabled yet` 的根因（修复 `be1bce2`）：`esp_codec_dev_open/close` 已全权管理 rx/tx 通道 enable/disable（open 时 reconfig 流程 disable→init_std→enable，close 时 disable），应用层再手动管必有一处重复。两个触发点相互制约，单改一边只挪报错位置：

- `init_i2s` **必须保留** `i2s_channel_enable`（否则 codec open 的 reconfig disable 未使能通道，报错挪到开始时）。
- `deinit_i2s` **只 del 不 disable**（close 已 disable；close 后通道 READY 可直接 `i2s_del_channel`）。

该 ERROR 由驱动层 `ESP_GOTO_ON_FALSE` 打出，应用层返回码压不住。验证靠串口日志 `grep -c "not been enabled"`。

### 1.3 软件高通去爆破音（v1.9.x）

`audio_pipeline.c` 在 PCM 抽单声道后、Opus 编码前加二阶 Butterworth HPF（transposed direct form II），抑制 20–100Hz 呼吸气流爆破音；硬件 ES8311 HPF 截止太低（去 DC 级）对爆破音无效。去掉 100Hz 以下气流噪声后 ASR 字错率也明显改善。

- 参数（2026-10-14 起）：fc≈120Hz @16kHz，Q=0.707；b0=0.967227 b1=-1.934455 b2=0.967227 a1=-1.933380 a2=0.935529（爆点能量实测集中 100-150Hz；旧 90Hz 系数 b0=0.975318 b1=-1.950637 b2=0.975318 a1=-1.950028 a2=0.951246）。
- 频响：120Hz -3.0dB / 50Hz -15.3dB / 30Hz -24.1dB / 200Hz -0.5dB / 300Hz+ ~0dB。
- 调参：男声偏闷调到 100–120Hz；爆破残留调到 70–80Hz。状态每会话 start 清零；**audio_task 与 drain 路径都要过滤**；`hpf_process` 用 lround 取整+软限幅防漂移。
- **2026-10-13 起桌面端镜像同一链路**：小米直连桌面（ATVV）后处理 = 三点平滑 → HPF(120Hz) → 固定增益 → AGC（0.8FS 限幅），算法/常量逐字拷贝、级间 int16 量化、Swift/C++/Python 三端 bit 级对齐（golden fixture 对拍），`[device.<id>.xiaomi]` 加 `hpf`/`agc` 开关（默认开，关=旧行为）。**2026-10-14 参数收紧**：HPF 90→120Hz、AGC 目标 -6→-12dBFS、上限 +20→+12dB（动机与新常量见 `Doc/Plan/software-agc.md` 附录）；RNNoise 人声增强 PoC（`audio_noise_suppression` 配置项，默认关；macOS `AudioEnhancer.swift` + Windows `audio_enhancer.cc` 双端镜像：Opus 解码@48k → RNNoise → 重编码 16k，仅主输入路径，失败回退透传）。实施与跨端对拍手法见 `Doc/Expe/xiaomi-direct-desktop-hpf-agc-lessons-2026-10-13.md`，方案见 `Doc/Plan/xiaomi-direct-desktop-hpf-agc.md`。

### 1.4 尾音丢失：button_up 抢跑 drain（已根治）

"说完即松"丢最后 1–2 字，根因两层缺一不可：

1. `audio_task` 的 `while (atomic_load(&s_running))` 在 `s_running=false` 后立即退出，不读 I2S DMA 缓冲（4 描述符×120 帧 ≈ 60ms）里残留的尾音 PCM。
2. `audio_pipeline_stop` 发 sentinel 后立即返回，`stop_recording` 随即发 `button_up`（走 state_tx），drain 帧/audio_end 走 audio_tx，**BLE 不保证跨特征顺序**，button_up 先到桌面端结束会话，后到的 drain 帧被丢弃。

修复：audio_task 退出 while 后加 drain 段（读 2 帧 ≈80ms 覆盖 DMA 残留）；`audio_pipeline_stop` 同步 `wait_for_tasks_to_exit` 等 audio_task+tx_task 退出再返回（超时兜底 `TASK_EXIT_WAIT_MS=800ms`），保证 button_up 在所有 audio notify 之后提交。tx_task 遇 sentinel 用 `goto drain` 排空队列再发 audio_end，不能直接 break。

通用准则：任何"按住开始/松开结束"的音频会话，`*_stop` 必须同步等 drain 完成再返回。排查尾音问题分清两层：日志看到 drain 帧入队只证明固件侧 (1)，体感才能确认桌面端 (2)——**drain 帧入队 ≠ 桌面端收到**。方案：`Doc/Plan/audio-trailing-syllable-drain.md`。

### 1.5 BLE 音频拥堵根治（2026-06-30 验收）

`voice_ble: tx seq=N mbuf alloc failed` 刷屏致识别断续的根治组合（**勿回退**）：

- **禁 Wi-Fi**：内部 RAM 从 ~4KB 涨到 ~112KB，消除 2.4GHz 共存干扰（v1.8.0 起 voice_net 已物理删除，见 §2.1）。
- **fast conn interval 固定 7.5ms**：`voice_ble_request_fast_interval` 改 `itvl_min=itvl_max=6, min_ce_len=max_ce_len=8`；`start_recording` 开头（button_down 后）立即请求，与 audio 初始化并行。
- **MSYS1 mbuf 池 100→200 块**（`CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT`，sdkconfig+sdkconfig.defaults，多占约 25KB 内部 RAM）：100 块长录音瞬时耗尽会复现 alloc failed，**池大小是关键因素**（曾误判"与池大小无关"，当天下午长录音复现推翻）。

配套：tx 重试 `TX_RETRY_DELAY_MS=10`/`TX_MAX_RETRIES=30`（audio_pipeline.c）；alloc failed 告警节流（`s_mbuf_fail_streak` 每 10 次一条）。2M PHY 请求保留但 Windows central 拒绝回退 1M（IDF v5.5.1 NimBLE 只有 `ble_gap_set_prefered_le_phy`）。OTA rollback 由 `app_main` 直接 `esp_ota_mark_app_valid_cancel_rollback()`。

### 1.6 PSRAM 栈与 flash 操作

- 大栈任务（audio_task 32KB 等）用 `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)` + `vTaskDeleteWithCaps(NULL)`，需 `#include "freertos/idf_additions.h"` 与 `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`。内部 RAM 不足时普通 xTaskCreate 报 `ESP_ERR_NO_MEM`（曾表现为按录音键屏幕报 `Audio audio_task: ESP_ERR_NO_MEM`）。audio_task 栈 24KB 在加 LVGL 后会溢出，须 32768。
- **PSRAM 栈任务里不能做 flash 操作**（L3 回放钩子坑）：audio_task 里 fread SPIFFS 触发 `assert failed: esp_task_stack_is_sane_cache_disabled`（cache 禁用期 PSRAM 栈不可访问）。解法：在内部 RAM 栈任务（main）预读整个文件到 PSRAM buffer（`heap_caps_malloc MALLOC_CAP_SPIRAM`），PSRAM 栈任务仅 memcpy。串口抓到 assert+Rebooting 是铁证。
- **FreeRTOS 动态对象默认只能拿内部 RAM**（2026-09-18 定案）：`xStreamBufferCreate`/`xQueueCreate` 等内部走
  `pvPortMalloc`，而 IDF 把 `portFREERTOS_HEAP_CAPS` **硬编码为 `(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)`**
  （`components/freertos/heap_idf.c`）——PSRAM 根本不在候选里，PSRAM 再空也没用。要放 PSRAM 必须用
  `xStreamBufferCreateWithCaps(..., MALLOC_CAP_SPIRAM)` / `xQueueCreateWithCaps` 系列（同上头文件）。
  **`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 只管普通 `malloc()`（`heap_caps_malloc_default`），对 `pvPortMalloc` 无效**——
  曾据此在注释里写下「>16KB 会自动走 SPIRAM」而踩坑：网关模式 64KB 外部源 PCM 缓冲创建必失败，
  表现为按语音键屏幕报 `Audio wait:ESP_ERR_NO_MEM`。与上面 audio_task 栈是同一个坑的两种表现。
- 诊断内存：`heap_caps_get_free_size/largest_free_block(MALLOC_CAP_INTERNAL)`、`uxTaskGetStackHighWaterMark`。

### 1.7 深睡 / 电源管理

- **USB 供电守护已正确，勿误改**：三条关机路径都有 `is_external_powered()`（`s_battery_charging || s_usb_powered`）检查——`restart_poweroff_timer`（main.c:347）、`enter_power_off`（main.c:400，缓存+fresh PMIC 读双重检查）、断连关机 `start_disc_poweroff_timer`/`disc_poweroff_timer_cb`（main.c:1538/1518）。USB 检测基于 `stick_s3_board_usb_powered` → `vbus_voltage_mv > 4500`。实测 USB 插着 6+ 分钟无 poweroff check 触发。再遇"USB 插着却关机"，先查 `power source changed` 日志是否真 usb=1，多半实为 app 端 BLE 问题。
- **省电参数**（commit c812d57）：`DISPLAY_ACTIVE_BRIGHTNESS` 32→20、`DISPLAY_DIM_BRIGHTNESS` 8→4、`DISPLAY_DIM_TIMEOUT_MS` 30s→10s、`DISPLAY_OFF_TIMEOUT_MS` 60s→20s、`POWEROFF_TIMEOUT_MS` 10min→5min；`DISC_POWEROFF_TIMEOUT_MS` 10min 不变。S2 熄屏态"拿起亮屏"已验证可用（S1→S2 只关背光不停拿起轮询，`APP_EVENT_PICKUP` 在 `s_display_dimmed` 时唤醒）。设计：`Doc/Plan/display-brightness-battery-optimization.md`、低功耗见 `Doc/Plan/固件待机省电策略.md`。

### 1.8 FreeRTOS 回调栈陷阱（通用）

Wi-Fi 链路 API（`esp_wifi_set_config/connect/disconnect`）单次调用需 3–4KB 局部栈，`Tmr Svc`（`CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=2048`）和 `sys_evt`（`CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=2304`）都不够，在 timer/event 回调里直接调会栈溢出 panic（backtrace 常 CORRUPTED，**看任务名比 backtrace 重要**）。正确做法：专用 worker task（栈 ≥6KB）+ timer 回调只 `xQueueSend` 投递命令。同理，timer/event 上下文里调 esp_http_client/mbedtls 等大栈 API 前先问"这个上下文栈够吗"。（Wi-Fi 代码虽已删除，此教训对任何大栈 API 仍适用。）

### 1.9 NimBLE 自定义 GATT 描述符必须显式声明 att_flags（2026-09-18 定案）

`struct ble_gatt_dsc_def` 的 `att_flags` **没有默认值语义**：留 0 就是"无任何权限"。
NimBLE 把它原样登记为属性权限（`ble_gatts_register_dsc` → `ble_att_svr_register`），
而读权限检查要求 `ha_flags & BLE_ATT_F_READ`，且**位于访问回调之前**
（`nimble/host/src/ble_att_svr.c: ble_att_svr_check_perms`）——于是读请求被直接回
`Read Not Permitted`（ATT 0x02），**自己的 access_cb 一行日志都不会打**，排查时极易
误判为"主机根本没读这个描述符"。写权限同理（`BLE_ATT_F_WRITE`）。

真机代价（Phase 1 网关）：HOGP 的 Report Reference 描述符（0x2908）漏配
`att_flags = BLE_ATT_F_READ`，Windows `hidbthle` / 安卓 `bta_hh_le` 拿不到
"特征句柄 ↔ Report ID/类型"映射，直接拒绝启动 HID 设备——Windows 侧表现是
"符合蓝牙低能耗 GATT 的 HID 设备"节点 **Code 10 / 0xC00000E5（hidbthle.inf）**，
而 DIS/GAP/GATT/电量等服务节点全部正常；安卓侧表现为配对后报"驱动程序错误"。
官方参照：NimBLE 自带 HID 服务（`services/hid/ble_svc_hid.c`）对两个 0x2908 均显式写
`.att_flags = BLE_ATT_F_READ`；自研服务定义应与官方实现逐字段对齐，不要依赖"零值即默认"。

同批 HOGP 报文事实：Report 特征值**不含 Report ID 前缀**（ID 由 0x2908 承载，
键盘 8 字节首字节为 modifier），多带一次会让按键永不生效；Report Map 里
`0x2A FF 00` 是两字节形式的 Usage Maximum（`0x29` 才是一字节形式），不是笔误。
纯逻辑模块 + host 侧描述符结构校验（usage 范围成对且 min ≤ max、各 Report ID 位宽 =
报文长度）能同时锁住这两类问题。详见 `Doc/Plan/xiaomi-remote-stick-gateway.md` §6.2。

### 1.10 小米网关：语音键与 HID 直通是两条独立通道（2026-09-18 定案）

**「语音键正常、其他按键全死」先怀疑 HID 订阅与系统配对，不要往 ATVV/音频侧深挖。**
语音键会话沿由 **ATVV Control 帧**驱动（`gateway_atvv_on_press`，与 HID 通道无关），其他按键才走
**HOGP HID Report**；两条路的失败会互相掩盖。当日四处独立根因：

1. **HID 侧只认了 1/7 个带 notify 的 Report 特征**。真机枚举小米 HID 服务有 **25 个 Report(0x2A4D)**
   特征、其中 **7 个带 notify**（props=0x1A）。原实现发现阶段只锁第一个（0x0064）、接收阶段按
   `attr_handle != s_report_handle` 过滤 ⇒ 其余 6 个特征上的按键报文被当成 ATVV 包丢弃。
   教训：**多实例 GATT 特征必须全量收集**，「只取第一个匹配」是危险默认。
2. **CCCD 句柄不要靠「特征值句柄 +1」猜**：Report 0x0076 的真 CCCD 在 **0x0078**，猜出的 0x0077
   被以 ATT 0x03 Write Not Permitted 拒绝；且原实现一个句柄失败就卡死整条链。改描述符枚举
   （`disc_all_dscs` 找 0x2902，与 `xiaomi_atvv_client` 同手法）+ 枚举不到才回退 +1 + 失败跳过。
3. **`ble_gatts_notify_custom` 对未订阅连接返回成功但不下发**——`gateway_hogp` 原先只发第一条
   role=slave 连接，挑中桌面端 app 那条（app 从不订阅 HOGP）时报文静默消失。改为向所有 role=slave
   广播，并在一条都没有时告警。**发送成功 ≠ 送达**。
4. **BLE HID 直通要求目标机与设备有 OS 级配对**，这是固件之外的硬前提：没有
   `Enum\BTHLE\Dev_<地址>` 节点就没有 HOGP HID 链路。判据极为好用：注册表
   `BTHPORT\Parameters\Devices` **有**密钥而 `Enum\BTHLE` **无**节点 = 密钥残留、节点被删。
   恢复 = 在 **Windows 设置 → 添加设备 → 蓝牙** 手动配对（设备需处于广播态）。

配套事实：**Windows 的 HID 主机与 app 复用同一条 ACL 链路**（app 重连日志
`link-layer connected VS-53A8 after 0ms`，设备侧始终只有一条 peripheral 连接）——共存不需要第二条
连接、也不需要保持广播，勿据此改 `voice_ble` 的 `stop_advertising()` 策略。

**桌面端的三处修复（都已落地，别再按旧结论排查）**：

1. 失效恢复路径（`IsLikelyStaleBondError` / `Unreachable`）里的 `TryUnpairAsync` 会**删掉整条**
   Windows 配对记录（含 HOGP HID 节点），此前**没人补回来** ⇒ 按键直通静默失效。已加
   `TryRestoreOsBondAsync` 在两条恢复路径重开后补一次 `PairAsync`（`e0db7c63`）。
2. 僵尸会话（链路仍 Connected 却长时间零入站、订阅与写入全部假成功）此前只重扫，而设备此时
   多已被系统 HID 宿主连上并停止广播，扫描永远等不到。已加纯函数 `BleProtocol::PlanZombieRecovery` +
   `on_session_zombie` 托盘气泡指引用户重配（`e0db7c63`）。**僵尸本身仍需用户手动到系统设置重配一次**。
3. app 配对 VS 设备时**自动完成系统级配对**（`PairDeviceDialog::AttemptOsPairing`，失败策略由纯函数
   `BleProtocol::PlanAfterOsBondAttempt` 决定：小米硬前置 / VS 软前置降级）；忘记设备时也已自动清系统配对。
   ⇒ **用户不需要再被指引去 Windows 蓝牙设置手动配对**，只在僵尸会话气泡提示时才需要（`43789aa9`）。

详见 `Doc/Expe/xiaomi-gateway-voice-key-and-hid-passthrough-2026-09-18.md` 与 `Doc/Plan/windows-app-os-pairing.md`。

**语音输入端到端延迟根因链（2026-10-11/12 五连修，commit `fb09bec`，实测松键→粘贴 25.6s→0.44s）**：

1. **按键事件曾被事件队列静默挤丢**（队列 12 深度 + FRONT/SIDE DOWN/UP 非 critical，编码器旋转风暴是触发条件）→ 录音无人停、button_up 不发 = 幽灵录音/永久等待；已升 A7 关键事件。判据：`Button up duration_ms` 与 down→up 间隔对不上。
2. **macOS 拒绝含 <15ms 的连接参数范围请求**（`ble_gap_update_params` rc=530 = 0x200+HCI 0x12，Apple 按范围整体校验非选档），链路锁死 400ms 慢档、音频通知塌到 ~2.4fps（3.4s 语音拖 28-35s）——**语音延迟最大头**；快档下限 15ms（`itvl_min=12`）即被接受，**推翻** `mac-ble-ota-400ms-hid-scheduling-2026-10-02.md` 的「无解」定案（详见其追加节）。
3. **空闲即降 400ms + macOS 应用参数更新 ~5s 延迟** = 短句整段在慢档爬行；已改「活动即拉快档（幂等）+ 空闲 5 分钟才降档」+ CONN_UPDATE 慢参数自愈重申 + 录音中 1.5s 周期重申。
4. 确认倒计时 1.2s→0.4s（`showFinal`/`ShowFinalCountdown` 两端同步）；桌面录音静默看门狗 3s + 停录 sentinel 3s 有界 + tx 重试 2ms 粒度。
5. **macOS 排障基建**：统一日志对 NSLog 脱敏 `<private>` ⇒ 文件日志 `~/Library/Application Support/VoiceStick/App.log`（AppFileLog，8MB 轮转）；**CLI 直接启动 app 因 TCC 归因失效会静默失去蓝牙**（判据：进程零 CoreBluetooth 日志），测试一律 `open` 启动。

完整判据表/三轮实测对照/遗留项见 `Doc/Expe/voice-input-latency-root-cause-chain-2026-10-12.md`。

---

## 2. 固件烧录与串口日志

### 2.1 固件升级路径（v1.8.0 起）

Wi-Fi STA 配网与 LAN HTTP OTA 已**物理删除**（voice_net 组件、Windows 端 `wifi_settings_dialog`/`wifi_credentials_win`/`ota_command`/`voice_stick_ctl` 与 `VoiceStickCtl` 目标全删）。不要再引用 `voice_net`、`wifi_set`/`ota_pull` 帧、`VoiceStickCtl`、`probe_wifi_provisioning.py`。当前四条路：

1. **BLE OTA 远程**：托盘菜单"更新固件"（OSS manifest 下载推送）。
2. **BLE OTA 本地文件 GUI**（v1.9.x，`ce2fd6c`）：托盘设备子菜单"从本地文件更新固件..."，`coordinator.UpdateFirmwareFromFile`。
3. **BLE OTA 本地文件命令行**（v1.9.x，`8ac7258`+`064b49c`）：`VoiceStick.exe --ota <bin> [--device <id>]`。已运行实例用 `FindWindowW("VoiceStickWindow")`+`WM_COPYDATA` 转发；设备已连接时一行命令全程无人工介入（自动化首选，真机已验证）。前提：app 运行且日志出现 `stage=ready`。
4. **USB COM 烧录**：`python scripts/idf_cli.py -u`。

本地 bin 在 `firmware/build/voice_stick.bin`；验证靠设备串口 `OTA complete, rebooting`。`ota_commit` BLE 命令保留（boot 已自动签到，双槽分区表与 `CONFIG_APP_ROLLBACK_ENABLE=y` 不变）。烧录 skill（`.agents/skills/sticks3-flash-ota/`，另有 `.claude/skills/`、`skills/` 两处同步副本，改时三处同步）2026-07-09 已重写为上述流程，旧 VoiceStickCtl/HTTP OTA 描述已清除。

**OTA 流控是 app×固件跨版本契约**（2026-09-26）：桌面端在途窗口（`OtaMaxInFlightBytes`，首条确认前 40KB/之后 24KB）必须大于**对端固件实际**的进度回传间隔（现行 8KB，v2.3.8 及更早 32KB），且超窗等待时按 200ms/块降速续发——2026-09-20 只按当时固件调优，v2.4.0 app 对 v2.3.8 设备 OTA 必死锁（`sent` 恒等于窗口值 + `confirmed=0` + 设备端 begin 成功零 progress = 互等死锁判据；random 数值才是无线问题）。发布前在最旧服役固件上真机过一遍 OTA。见 `Doc/Expe/ble-ota-flow-control-cross-version-deadlock-2026-09-26.md`。

### 2.2 Stick S3 Boot 按键时序

前面板按钮：短按=重启、双击=关机、长按=进下载模式。

- **进 Boot（烧录前）可自动**：设备正常运行且 USB JTAG 可达时，esptool `default_reset` 软复位直接进下载模式，**不需长按**；深睡/卡死/首次/状态不明时才需手动长按。
- **出 Boot（烧录后）必须手动**：`--after hard_reset` 在本板无效（reset 线被按钮电路接管），烧完必须短按重启，否则留在 `waiting for download`（串口能开但芯片不跑）。不要再用 esptool `run` 子命令尝试自动复位。"烧录成功但串口无响应"先检查是否短按重启。详见 `.agents/skills/usb-jtag-flash-log/SKILL.md`。

### 2.3 USB JTAG 运行时日志坑

ESP32-S3 USB JTAG 控制台（VID 303A:1001）的运行时日志抓取不可靠：

- **烧录报成功 ≠ app 在跑**（见 §2.2）。
- **DTR 软复位抓 boot 日志**：`s.dtr=False; sleep(0.1); s.dtr=True; sleep(0.3); s.dtr=False`，稳定抓 ROM bootloader+app_main；但会触发二次复位覆盖后续日志。
- **运行时事件日志常读 0 字节**：Core1/PSRAM 栈任务（audio_task）的 ESP_LOG 尤其不稳定，Core0 主循环日志相对好抓。诊断优先让日志在 Core0 打，或加心跳日志验证通道存活。`idf_cli.py monitor` 同样不稳（ClearCommError 报错），pyserial 直读+DTR 复位更可靠。
- **关键数据绕行 USB 日志**：事件发生时写 NVS，下次连接后通过 BLE state_tx 上报（whisper_pen 用此法抓断连 reason=8：`ble_diag`/`dc_reason` → `{"event":"last_disconnect","reason":N}`），比反复重试 USB 日志可靠。
- **区分采样日志 vs 全量日志**：Windows 日志 `audio frame slow` 只在处理 >1000us 时打印（voice_stick_coordinator.cc:1165），seq 跳跃是快帧没打日志**非丢帧**——whisper_pen 曾因此误判"70% 帧丢失"。判断丢帧前先确认日志是否采样。
- 独立工程必须显式配 USB 控制台：`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` + `UART_NUM=-1`（不能用 `ESP_CONSOLE_UART_NONE`，与 USB_SERIAL_JTAG 互斥致 NONE 生效），否则 USB 串口读不到任何日志，易误判设备没启动。

### 2.4 pyserial 采集坑

- Python `open('/tmp/x.log')` 在 Windows 写到 `C:\tmp\x.log`（git bash 的 /tmp 映射只对 shell 生效），显式用 `C:/tmp/x.log`。
- 烧录/重启瞬间 USB 重新枚举，pyserial 旧句柄 read 静默失效采到 0 行——**必须等设备重启完成再开采集**；采集任务 exit 0 不代表采到数据，要 `wc -l`/`grep -c` 核实，勿凭"用户说正常+Monitor 没报"下结论。
- **EN 复位抓 boot 日志基本不可行**：重枚举间隙（~1-2s）内打印的 boot 日志直接丢失（USB JTAG 无主机缓冲），重开句柄只能抓到之后的；循环重开采集（4s 读+0.2s 间隔）也盖不住。**替代：boot→广播耗时从主机日志反推**（断连事件→`advertisement matched` 的时间差，实测 ~1s），不必执着串口。
- SPIFFS 测试镜像：`build_spiffs_image.py` 调 spiffsgen.py 打包，esptool write_flash 到 storage 分区（0x610000, 0x1f0000）。

---

## 3. Windows 桌面端

### 3.1 构建假成功与管理员进程残留（最高频坑）

- `build_win.bat` 在 `cmake --build` 经 `vs_link_exe` 包装时，链接失败（如 LNK1104 文件占用）的退出码可能丢失，脚本仍输出 `Build SUCCEEDED`。曾因轻信字样让用户拿旧 exe 白测一轮。**每次构建后必须**：①核对 `desktop/windows/build-x64/VoiceStick.exe` 的 LastWriteTime 是本次构建时间；②读 `build_compile.log` 末尾确认无 FAILED 行；③不信 SUCCEEDED 字样。
- VoiceStick.exe 清单曾要求 requireAdministrator，**管理员进程普通 taskkill 杀不掉**（Access denied 静默继续），build-x64 删不干净，ninja 复用旧 obj 链出旧 exe。处理：提权 `Start-Process taskkill.exe -ArgumentList '/F','/IM','VoiceStick.exe' -Verb RunAs -Wait` → `rm -rf desktop/windows/build-x64` → 重建，并核对 exe 时间戳/体积变化。
- 本地开发授权约定：构建前可自动关闭运行中的本地 `VoiceStick.exe`，构建+测试成功后自动启动新 exe 供手动验证（仅限本地 build-x64 路径）。Windows 改动测试通过后默认打包 MSI 并中文 Conventional Commits 提交，失败状态不提交。

### 3.2 git add -f 与签名 MSI

- `.gitignore` 整体忽略 `desktop/windows/`：已追踪文件照常 modified，但**新建 .h/.cc 被静默忽略**，必须 `git add -f <新文件>`，否则提交后他人构建缺文件。**2026-09-26 重演**：智能热词管理 4 个功能提交全部漏掉 6 个新源文件（CMakeLists/协调器已引用、新克隆无法构建），`git status --short desktop/windows/` 干净具有欺骗性——提交后必须 `git show --stat` 核对新文件在列。
- 本机 `Cert:\CurrentUser\My` 有自签证书 `CN=VoiceStick Dev`（Thumbprint `5416B0067FAEF56F52EB615503A484350D04D4FC`，有效期至 2027/6/30），`scripts\build-msi.bat` 自动选中它走通「构建+签名 exe/dll+WiX+签名 MSI」，**无需签名机**（旧记录"本机无证书"已过时）。

### 3.3 WinSparkle file URL 坑

`build_win.bat` 删 build-x64 触发 FetchContent 重新下载 WinSparkle 时，CMake 3.31（VS2022 自带）对 `file:///C:/...`（三斜杠）解析成 `/C:/...` 报 File not found；**必须用两斜杠** `file://C:/Softwares/CMake-Tool/WinSparkle-0.9.2.zip`（裸路径也可）。进程级 `$env:VOICESTICK_WINSPARKLE_URL` 可能缓存旧值，调 build_win.bat 前在当前进程显式重设。

### 3.4 便携包打包

- `package-portable.bat` 的中文 `(echo ...)` 多行重定向块在 cmd GBK 代码页下解析错位（echo 内容被当命令执行）；已改 PowerShell 复刻 `scripts/package-portable.ps1`（WriteAllText 生成 config.toml/README + Compress-Archive）。**含中文的 .ps1 必须存 UTF-8 with BOM**，否则 PowerShell 5.1 按 GBK 读破坏 here-string；Write 工具默认无 BOM，需 `[System.IO.File]::WriteAllText($path, $content, [Text.UTF8Encoding]::new($true))` 转码，`[Parser]::ParseFile` 预检语法。
- 删文件被护栏误拦时改用 `[System.IO.File]::Delete()`。PowerShell 命令里 `Remove-Item` 与 `"C:\Program Files"` 字面量同现会被路径护栏误判拦截——用 `Join-Path $env:ProgramFiles` 构造或拆命令。
- 便携包只含 `VoiceStick.exe`+`WinSparkle.dll`（VoiceStickCtl 已删）；模板 `asr_provider` 用占位符，**绝不写真实 key**；产物 `dist/VoiceStick_Portable_v<ver>.zip`+目录版。便携模式：exe 同级有 config.toml 即激活，数据存程序目录，禁自启和自动更新。
- 打包前 exe 须最新构建：ninja 增量可能不重链接，须删 build-x64 全量重建并核对时间戳（同 §3.1）。

### 3.5 MSI config 模板首启复制（v1.9.0）

MSI 装 `config.template.toml` 到 `Program Files\VoiceStick\`，首启 `AppConfig::Load()` 检测 `%APPDATA%\VoiceStick\config.toml` 不存在时从 exe 同级复制（`SeedConfigFromTemplate`，app_config.cc，`13b2720`）。三个陷阱：

1. **模板不能叫 `config.toml`**——`AppConfig::IsPortableMode()` 检测 exe 同级 config.toml 激活便携模式，asInvoker 进程无 Program Files 写权限致配置存不下来。
2. **不能直接装到 `%APPDATA%`**——perMachine MSI 的 AppDataFolder 只解析到安装者账户。
3. **升级不覆盖**——目标存在即跳过；强制刷新让测试同事删 `%APPDATA%` config 重启。

分发：`set VOICESTICK_CONFIG_TEMPLATE=<真实config路径>` 后跑 build-msi.bat（密钥本机注入不进 git；含密钥 MSI 切勿上传公开 Release）。方案 `Doc/Plan/windows-msi-config-template-seed.md`。

**此类改动必须真机端到端验证**：单测只覆盖 `SeedConfigFromTemplate` 纯函数，WiX 落地/首启触发/升级不覆盖都测不到。流程：备份真实 config（记 SHA256）→装 MSI→核对模板落地+exe 时间戳→删 config 启动→**SHA256 核对与模板字节一致**→改配置重启→SHA256 核对不覆盖→还原备份→卸载清理。

### 3.6 Win32 对话框声明式布局范式

改手动 `CreateWindowExW` 定位的对话框（参考 `settings_dialog.cc`），**一开始就用声明式布局表**，勿用"手动累加 y+空 label 占位+ShowWindow 隐藏占位"（条件行隐藏留白，支持动态高度/滚动需推倒重来）：

- 模型：`std::vector<LayoutEntry> layout_`，每行注册 `{advance, parts[], visible}`（visible 为可见性谓词）；`BuildControls` 只创建+注册（位置传占位 0,0），定位全交 `Relayout()`——可见项 SetWindowPos 并推进 y，不可见项 SW_HIDE 不推进。
- 坑：`SS_ETCHEDHORZ` 分隔线不进 `label_controls_`（WM_CTLCOLORSTATIC 透明背景会弄坏它）；行内条件按钮用 `defer_visibility=true` 交给专门 Apply 函数；滚动用全量 Relayout 而非 ScrollWindowEx（STATIC 透明背景易残留）；按钮钉底公式 `btn_y = client_h - btn_h - margin` 统一两种情形；`SIF_DISABLENOSCROLL` 让滚动条禁用态仍占位防客户区宽度跳变；窗口高上限 `min(内容+按钮区, 工作区高度-Dp(40))`，`scroll_pos_` 在 Relayout 内 clamp。
- 动态高度改造后必预想"全展开+高 DPI 超高"，提前加 WS_VSCROLL。加粗字体用 `dpi_util.h` 的 `CreateUiFontBold(dpi)`。

### 3.7 Win32 杂项坑

- **trackbar 类名**：`WC_TRACKBARW` 宏可能报 C2065 未声明（TBS_*/TBM_* 数字宏不受影响），直接用字符串 `L"msctls_trackbar32"`（air_mouse_tuning_window.cc 用此法）。
- **wWinMain 命令行**：其 `command_line` 参数**不含程序名**，`CommandLineToArgvW` 后 argv[0]=第一个参数，按 argv[1] 起扫的解析全部错位（`--ota` 曾因此失效，`064b49c` 修复）。一律用 `GetCommandLineW()`+`CommandLineToArgvW`。
- **提权重启单例竞态**：`ShellExecuteW(runas, "--relaunch")`+旧实例立即退出时，新实例 `CreateMutexW` 拿到 ERROR_ALREADY_EXISTS 被单例（`Local\TenClass.VoiceStick.SingleInstance`）赶走，**新旧实例都没了**。修复：`--relaunch` 实例重试等 Mutex 释放（5 秒×100ms）。ShellExecuteW 返回 >32 只表示请求已提交。
- **UIPI 与微信高权限窗口**：Medium IL 的 VoiceStick 的 SendInput 被静默丢弃，无法注入 High IL 的微信 4.0 窗口（OpenProcess(QUERY_INFORMATION) 都 ACCESS_DENIED）。**认知盲点纠正**：微信输入法模式的 `SendDown`（注入 Ctrl+Win）同样是合成输入，同样受 UIPI 限制——manifest/文档旧称"该模式不受影响"是错的。已实现自动检测高权限前台+气泡提醒+托盘"以管理员身份重启"（`Doc/Plan/windows-elevation-hint.md`）；manifest 维持 asInvoker，HKCU\Run 自启拉起的仍是 Medium 实例。清单嵌入坑：vs_link_exe 拦截 `/MANIFEST*` 标志，须用 POST_BUILD `mt.exe -manifest xxx -outputresource:exe;#1`，.rc 不要再声明 RT_MANIFEST。
- **app 日志位置**：`%LOCALAPPDATA%\VoiceStick\VoiceStickApp.log`（**非 Roaming**），`LogBleLine`/`LogApp` 写入，含 `scan started`→`connect stage`→`connected`→`stage=ready` 全链路。曾因查 Roaming 找不到日志误判"app 不工作"绕进深睡排查，实际 app 连接完全正常（真问题是 --ota 解析 bug）。

### 3.8 流式精修渲染（2026-06-30）

精修开启后悬浮窗卡死闪动的根因与修复（`2c7a85b`，均在 overlay_window.cc）：

- `OnTimer` 在 kListening 每 16ms（kAnimationStepMs）无条件 `InvalidateStaticLayer`，每 16ms 全量重建 D2D CreateTextLayout 致 UI 线程过载 → 卡死。修复：静态文本不重建 static layer，仅重绘动态指示器（音浪条）。
- 流式 token 每 ~60ms 到达重置 140ms（kTextTransitionMs）滚动动画 → 闪动。修复：`AppendPartial` 跳过文字滚动过渡（`Show` 加 `skip_text_transition`）。

**精修耗时 2.5~12.8s 随文本线性增长，LLM 固有延迟不可压缩，勿再探索压缩总时间**（definite 分段并行：腾讯云无 definite、长句无停顿退化、final_text≠utterances 拼接不同源；倒计时并行：装不进 1.2s 窗口）。优化重心是流式逐字显示。RFC：`Doc/Plan/overlay-render-streaming-refine.md`。流式精修仅 Windows 端实施；macOS 已有非流式精修（2026-09 设计对齐，`LLMRefinementClient`，prompt/热词守卫对齐 Windows），SSE 流式待推进。

### 3.9 ASR 协议与配置坑

- **腾讯云 slice_type=2 是单句稳态（VAD 切句），不是整段结束**；整段结束看顶层 `final=1`（服务端随后断连）。曾误用 slice_type=2 立即 on_final 致说话停顿提前截断（`ba22232` 修复：单句累积到 `accumulated_final_text_`，final=1 才 `EmitFinalText()`，close frame 兜底补发）。`needvad` 代码强制 1 保留分句。腾讯 VAD 的另一面：长句停顿切句后不续识别（切火山 ASR 同固件长句正常，证明非固件问题）。协议见 `Doc/Guide/实时语音识别（WebSocket）.md`。
- **腾讯 4002 "密钥不存在"勿轻信表面提示**：曾实为设置对话框 provider 切换把 `tencent_secret_id` 错映射到 `volcengine_api_key` 字段。先定位数据流（代码读哪个字段、值是什么，日志 `TencentAsr::Start called secret_id=...`），再定位数据内容；provider 切换必须显式 switch/case 映射，不能 `idx==0?A:B`；加载时加安全迁移（`volcengine_api_key` 形似 `AKID...` 且 tencent 字段空则回迁落盘）。

### 3.10 BLE 僵尸链路与快速重启回连（2026-07-25 定稿）

设备快速重启（EN 复位）后 Windows 持有僵尸链路（对端静默消失，WinRT 不投递断连事件）。两轮修复后回连 ~10.8s → 中位 5.4s（广告→已连接 4.6-6.1s，7 样本全一次成功）。机制都在 `ble_central_win.cc`，细节见 `Doc/Expe/ble-zombie-link-reboot-reconnect.md`：

- **四机制闭环**：`HandleAdvertisement` 判出"陈旧会话+45s 内活跃"→ 设 `kReconnectSettleDelay{1500}` 安定窗（拆会话时已主动 `Close()`，栈立即 LL_TERMINATE，僵尸死亡远快于被动监督超时的 3.5-4s，这是 4.5s 窗能缩到 1.5s 的依据）；安定窗放行的连接打 `zombie_suspect_marks_` 标记（打标必须在 cooldown 检查之后，否则拦截时残留）；链上首个 ATT 操作（state 订阅）加 `kSubscribeTimeout{2500}` 应用层超时；标记连接失败时 **15s 窗内最多 3 次**免 5s 退避立即重试（`kZombieSuspectWindow`/`kZombieSuspectMaxFreeRetries`）。
- **僵尸判据**：`link-layer connected after 0ms polls=0` 是典型僵尸；但 **polls=1 也可能是垂死链路**（OS 报 Connected 但 ATT 挂起），订阅超时对两种形态都兜底。日志 tag `[zombie-suspect: no cooldown, immediate retry #N]` 可 grep。
- **cppwinrt `when_any` 竞速超时坑**：static_assert 强制所有分支同类型，`IAsyncOperation<T>` 与 `IAsyncAction` 混搭编不过——把操作包一层返回 `IAsyncAction` 的 IILE（`try { co_await op; } catch (...) {}` 吞异常，**必须吞**：when_any 以 fire_and_forget 等输家分支，异常逃逸 `std::terminate`），结果判定仍以原 op 的 `Status()/GetResults()` 为准。
- **免退避必须有界**（次数+时间双上限），打标时间不能在重试间刷新（settle 条目放行即擦除，重试不会重新打标——保持这点，否则计数约束失效）。
- **回连时长硬成本**（继续压缩空间有限）：固件 boot→广播 ~1s + 安定窗 1.5s + 扫描/认领 ~0.5s + Windows 建链/发现 ~2s（`GattServicesChanged` 每次连接都使 GATT 缓存失效，cached 发现实际走空口 ~760ms）。
- **遗留观察项**：`Status()==Error` 的快速真实失败会被误标为 "timeout" 日志（行为正确，只损诊断精度，两次审查裁定可接受）；若日常日志频繁出现 `retry #2/#3`，说明 1.5s 安定窗偏短需上调。
- **后续（2026-09-19）**：本节机制之上补了「连接期活性证明 + 僵尸后主动直连 + 有界自愈梯度」，并定下**自愈路径绝不 unpair** 的红线，见 §3.14。

### 3.11 COM 口烧录工具（VoiceStickFlash）与串口枚举（2026-08-07）

细节见 `Doc/Expe/windows-com-flash-tool-2026-08-07.md`；要点：

- **`SetupDiGetClassDevsW` 传设备接口类 GUID 必须带 `DIGCF_DEVICEINTERFACE`**，只传 `DIGCF_PRESENT` 时 `GUID_DEVINTERFACE_COMPORT` 被当安装类匹配、枚举恒为空——症状"刷新永远没串口"。系统枚举单测覆盖不到，用 probe 程序（cl 链 `voicestick_core.lib`，需 `/utf-8 /MTd` + `setupapi.lib advapi32.lib`）或真机验证。
- **Edit/Write 工具写含中文 .ps1 会丢 UTF-8 BOM**，编辑 `prepare_flash_payload.ps1` 后必须 `sed -i '1s/^/\xef\xbb\xbf/'` 补回。
- **Git Bash 调 cmd**：未加引号的 `\\` 被吞；`cmd //c start` 拉 GUI 报"拒绝访问"（GBK 乱码）改用 `powershell Start-Process`；杀进程用 `Stop-Process -Force` 替代 taskkill。
- **增量构建**：cmake/ctest 在 `BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin`（不在 PATH），vcvars64 同树，`INCLUDE` prepend `generated_winrt`，`--test-dir` 用正斜杠；链接前 `Stop-Process VoiceStick` 防 LNK1104。
- **wix v4 无 `<Files>` 元素**（v5 才有）：payload 2008 文件由脚本扫描生成 `flash_payload.wxs` 片段（Component ID=相对路径 SHA1 前 32），主 wxs `ComponentGroupRef` 引用；pip 装 esptool 走官方 PyPI（清华镜像没有），`VOICESTICK_PIP_INDEX_URL` 可覆盖。
- **阻塞式引导不能锁死修复入口**：onboarding 取消即退出应用 + 设备步硬性要求配对 = 无固件设备永远无法到达烧录入口（死锁）。已放行：未配对时点下一步弹确认框可跳过（`kOnboardingSkipDeviceConfirm`）。原则：引导的硬性前置必须留"前置不可达"时的逃生通道。

### 3.12 编码器慢速旋转配置失效：const 引用别名清空成员（2026-08-11）

症状：设备级编码器设置（`[device.<id>.encoder]` 的 `rotate_cw_key`/`rotate_ccw_key`）对慢速旋转无效，输出锁死全局默认 Up/Down；**快速档却正常**（日志 `encoder rotate ... [fast] -> <覆盖键>` 用的是覆盖键）。

根因：`FlushEncoderRotatePending(const std::string& device_id)` 参数为 const 引用，`EncoderRotateTick()`（30ms 定时器冲刷慢速挂起）调用时传入的正是成员 `encoder_pending_device_id_`；函数体 `encoder_pending_device_id_.clear()` 把参数引用的对象清成空串，后续 `EncoderSettingsForDevice("")` 查不到设备覆盖、回落全局默认。**判据特征（日志）**：慢速注入 `encoder rotate inject on VS-`（设备 ID 为空）+ 默认键，而换向冲刷（传局部参数，非成员）显示 `VS-<id>` 且键正确——同一日志里两种注入并存即可定位。

修复：参数改按值传递 `std::string device_id`，消除引用别名；回归测试 `TestEncoderRotateCustomKeysPendingPathDeviceOverride`（设备覆盖 + pending → Tick 冲刷）。**教训**：const 引用参数若可能指向会被函数体修改的成员，必须先复制或按值传参；单测要覆盖"设备覆盖 ≠ 全局默认"场景（此前 pending 路径测试全用全局默认键，查回默认也断言通过，掩盖了回落路径）。

### 3.13 小米遥控器按键映射：LL 钩子吞键与设备证据三重死结（2026-09-07 定案）

症状：`home→Backspace` 映射三轮迭代各有真机故障——钩子内等待佐证版不删字（佐证 2ms 后才到）；先吞后验版不删字（被吞键无 MAKE raw，超时全走物理补偿）；信用制版物理键盘 Home 误删且 30s 窗内无法自愈（纠正信号 BREAK 也被吞）。

根因（结构性，非时序抖动）：WH_KEYBOARD_LL 是 RIT 同步调用，钩子阻塞期间本次 WM_INPUT 不投递；钩子返回 1 吞掉的键 MAKE/BREAK 沿**双双不投递**。任何 keydown 时刻的归属决策都只能靠先验（信用/时序窗），物理键盘同特征键误判后落入无证据死区。

修复（v4 keyup 后置决策）：keydown/按住重复一律吞 + 登记 Pending；keyup **放行**（孤立 up 无系统副作用，是取证动作）让 BREAK 沿带 `hDevice` 投递；主线程收到证据后遥控器→注入映射 down+up 对、物理→补偿原键 down+up 对；BREAK 异常丢失 200ms WM_TIMER 按物理兜底。代价：反馈延迟到松手、按住连删退化为单击多次。详见 `Doc/Expe/ll-hook-swallow-device-evidence-deadlock-2026-09-07.md`，设计 `Doc/Plan/xiaomi-keymap-consumer.md`。

附带坑：`RIDI_DEVICEINFO` 对 BTHLE 遥控器（呈现为 RIM_TYPEKEYBOARD）`hid.dwVendorId` 恒 0 静默失效，VID/PID 必须走 `RIDI_DEVICENAME` 接口路径解析，且 BTHLE 容器 VID 字段是六位十六进制（`012717`），须按低 16 位比对；RC003（RC-6459）back 键固件上报 usage 0xF1 被 WUDFHost 翻译层丢弃，PC 端零事件不可消费，勿再按"原生 Backspace"假设排查（早期 VK_BACK 日志是物理键盘污染）。录入侧兜底（2026-09-15，0f9c4fbb）：录入窗 3 秒零事件提示已同时覆盖 UIPI 隔离与本死键两种原因并引导手动输入（`backspace`/`alt+left`），提示触发落日志；配对记录无可靠批次识别信号（持久化 name 只有通用值），不做猜测性检测。

### 3.14 BLE 僵尸会话自愈：活性证明与「不删系统配对」红线（2026-09-19 定案）

设备重启后语音静默失效的根治（P0，commit `1557276e`），细节见 `Doc/Expe/ble-zombie-self-heal-2026-09-19.md`，设计 `Doc/Plan/xiaomi-gateway-p0-zombie-self-heal.md`：

- **订阅「假成功」的判据**：`state subscribe … status=Success` 之后长时间零入站 notify。CCCD 写返回 Success 而设备侧从未登记（`state_sub=0`）。**判定连接健康必须取对端反向证据**（收到的通知/回包），不是本机 API 返回码。
- **假成功的真根因（2026-09-19 二次定案，修正本节早期「加密上下文陈旧」的推断）：Windows 缓存了 CCCD 值**。要写的值与缓存里记的相同（上次会话成功订阅过）时，Windows **本地返回 Success 而不发空口包**；设备侧 NimBLE 在连接建立时把 CCCD 清零 ⇒ 两边认知漂移 ⇒ 订阅永远到不了设备。**修复 = CCCD 缓存击穿：订阅前先写 `None` 再写 `Notify`**（`WriteCccdBestEffortAsync`，VS 的 state/audio 与小米 ATVV 的 control/audio 四处订阅点），无论缓存记的是哪个值，两次写里至少一次是「值变化」必须下发。**判据**：`state subscribe … Success` 只花十几毫秒 = 被本地缓存短路（真实 ATT 往返是 100ms~1.5s）。这也解释了为什么未配对设备反而正常（未配对会失效 GATT 缓存）与为什么手动重新添加设备能修（unpair 清掉整份缓存）。详见 `Doc/Expe/ble-cccd-cache-subscription-not-delivered-2026-09-19.md`。
- **连接期活性证明**：audio 订阅后等 `kSessionLivenessTimeout{2500}` 内首个入站 notify 才置 `ready`（旧实现据此发布假「已连接」，要等 90s 心跳才发现僵尸）。证据取 `last_rx_ms > 0`。**`device_info` 是本连接第一个通知、常被 BTHLE 在 handler 接线前吞掉（约半数连接收不到）**，故补发 `battery_status_request` 主动索要回包（<1s，代价 +0.7~0.9s 连接耗时）。
- **僵尸拆除后必须按地址主动直连**：原先只 `StartScan()` 是死路——固件连接成功即停广播，而设备多已被系统 HID 宿主连上，实测零恢复 8 小时。新增 `ScheduleZombieReconnect`（队列 + 延迟线程提前唤醒）。
- **自愈梯度绝不可 unpair**（本次最大教训）：`PlanZombieHeal` 三级 = A 只回收 WinRT 对象重连 → B **只重置 Bluetooth radio** → 末级托盘气泡。首版照旧 stale-bond 套路做 unpair + radio reset + `PairAsync`，**语音自愈成功却把 HOGP 按键直通弄死**（`BTHPORT` 有密钥、`Enum\BTHLE` 无节点）。实测 `PairAsync` 在设备被 app 连上（停广播）时必失败 `status=19 Failed`（12/12），停掉 app 后仍失败（串口证明设备侧连连接都没发生）。**恢复路径按「破坏性」而非「彻底性」排序**；破坏性动作留给用户。
- **bond 只补不删**：`RepairOsBondAsync` 只读 `Pairing().IsPaired()` 确认缺失后才动手，条件是「无会话 + 设备在广播 + 先 radio reset 清 Windows 僵尸链路」，重试 3 次，每次运行最多 1 轮。**判据**：app 停掉 9s 后 `FromBluetoothAddressAsync` 仍报 `ConnectionStatus=Connected` = Windows 侧僵尸链路，此状态下 `PairAsync` 必失败（status=19）。彻底删过 `Enum\BTHLE` 节点后，本机三种自动重建尝试（拆会话后 / 见广播后 / radio reset 后）全部失败，仍需用户重新添加设备。
- **真机验收**：连续 4 次重启全部自动 `stage=ready`（最快 10.4s），A/B 级未触发。B 级（radio reset）尚无真机样本。

### 3.15 订阅首帧撞 MTU 未协商 ⇒ 对端把健康会话判成僵尸（2026-09-20 定案）

细节见 `Doc/Expe/ble-state-burst-mtu-truncation-2026-09-20.md`；修复 commit `cc82fb18`。

- **判据（一眼分流「订阅假成功」的两个家族）**：设备侧出现 `state json <n>B + 4B header exceeds notify budget (att_mtu=23), peer will truncate` ⇒ 是**帧被截断**；没有这条而 CCCD 写只花十几毫秒 ⇒ 是 **Windows CCCD 缓存没发空口包**（§3.14）。两者桌面端症状都是 `state subscribe timeout`/僵尸判定，但根因完全不同。
- **机制**：`BLE_GAP_EVENT_SUBSCRIBE` 里立刻推初始状态帧串（device_info/encoder_status/gateway_status），而连接时自己发起的 MTU 交换还在途，`att_mtu=23` ⇒ 通知预算只有 **16B JSON**。三个帧全超 ⇒ 对端拿不到可解析帧 ⇒ 活性证明 2.5s 超时 ⇒ 判僵尸 ⇒ 免退避重试风暴。**跟帧多大无关**：早先把 device_info 从 258B 精简到 235B 并没解决（41B 的 encoder_status 同样过不去）。
- **修复**：订阅时 `ble_att_mtu(conn) <= 23` 就挂起帧串，等 `BLE_GAP_EVENT_MTU` 再推（实测只晚 33–48ms）；1.2s 兜底定时器防对端不响应；断连清标志。
- **真机收益**（网关切换路径）：目标机 app 恢复 **14–26s → 2.5s**；设备侧切换 9 轮 avg **690ms/worst 893ms**；订阅时截断告警归零。
- **通用设计规则**：任何新增/扩容 `state_tx` 帧，先按最小预算（MTU 23 ⇒ 16B）算一遍；超预算的首帧要么等 MTU、要么不发——**别靠「把帧缩小一点」**。
- **附带（E2E）**：app 退出后 Windows 会用系统级 HOGP 配对自动连走设备并停止广播 ⇒ `bleak` 等第三方 central **驱动不了设备**，自动化只能走 app（如 `VoiceStick.exe --control '<json>'`）；测试也**绝不能解除系统配对**（红线，见 §3.14）。

---

### 3.16 macOS 悬浮窗液态玻璃：`.clear` 控件性格 + `_subvariant` KVC 反噬（2026-10-18 定稿）

细节见 `Doc/Expe/macos-overlay-liquid-glass-clear-style-2026-10-18.md`；定稿 commit `5d90aa8`（squash 自 feat/overlay-liquid-glass 六提交）。

- **定稿配置**：NSGlassEffectView + `style=.clear`（控件级通透折射的关键旋钮）+ 内容入 `contentView`（与真菜单同构）+ 窗口级 hasShadow（NSPopupMenuWindow 同款）+ 圆角 12 + KVC `_adaptiveAppearance=1` + tint 霜化 0.10（同明暗族基底，白字主题叠黑霜）。
- **`.regular`（默认）是菜单性格强磨砂，`.clear` 才是控件性格高通透**——要「Apple 宣传图那种玻璃」先切 `.clear`；VEV 的 `.menu`/`.popover`/`.hudWindow` 全是固定性格磨砂无背景自适应，「不通透」先怀疑材质再怀疑参数。
- **`_subvariant="menu"` 绝不可 KVC 写**：菜单的 subvariant 是 SwiftUI 管线自设的渲染结果；外部写入触发错误重建路径，CABackdropLayer `glassBackground` 的 scale 从 0.5 掉 0.25（模糊发虚、纹理保留率 ~68%）。`_scrimState=1` 同病。私有属性只写实测单项无害的，写前 `responds(to:)` 探测。
- **锁屏门控**：锁屏下 WindowServer 不采样 backdrop，玻璃截图全黑；`caffeinate -u` 只醒显示器解不了门控，CGSessionCopyDictionary 判锁（无 OnConsoleKey 且 ScreenIsLocked=1）。
- **probe 方法**：backdrop 不采样同窗下层视图，背景必须放独立下层窗口（双层窗）；长命 harness 撞 `NSViewIsCurrentlyBuildingLayerTreeForDisplay` 断言，probe 做成 60s 自退进程；AX 点真菜单叶子项用 `AXPress`（`click` 只悬停）；多屏截图先拿浮窗 bounds 定位屏（浮窗跟随 NSScreen.main=用户焦点屏）。

### 3.17 智能热词管理与回收池分类错位（2026-09-26）

智能热词管理三层自动化（上下文切换/容量动态管理/活跃度回收池）当日落地，细节见 `Doc/Expe/smart-hotword-pool-reclaim-2026-09-26.md`。核心教训：

- **回收池 `category` 记录的是"逐出时所在抽屉"，不是语义归属**；用户把数学词划词加进语文分类满 25 连环逐出后，数学词全挂"语文"。回归目标已改为**当前活跃分类**（在上下文切换决策之后执行）——触发回收=用户正在用这个词，热词表只服务活跃分类，**可用性 > 语义归属**。判据：日志 `evicted 'X' to make room for 'Y'` 密集连续出现且逐出/腾位词同语义域 = 批量划词加进了语义不匹配的活跃分类。
- **关键词表分类器只能做文本级语境判定，不能做单词级语义判定**：数学词表判不出"因式分解/公比/内错角"（领域术语不在通用词表），文本级靠多词叠加有冗余，单词级没有。
- 协调器后台改配置走 `on_config_mutated` 回调（拷贝传外壳），外壳严禁回手调 UpdateConfig（取消活跃会话）；锁序 `smart_hotword_mutex_` → `hotword_usage_mutex_`。
- **localization 新增 StringId 必须同步 `kStringCount`**（= 枚举尾 +1）：漏改报 C2131/`_CrtDbgReport`（`array::operator[]` 编译期断言），报错位置在表赋值行、远离根因。
- **跑 Windows 单测前先结束运行中的 VoiceStick.exe**：时序断言（编码器 EWMA/overlay）与真实应用并发时偶发失败且**失败点漂移**（两次分别 core_tests.cc:4062/:7893），极易误判代码回归。

---

## 4. 微信输入法模式（wechat_input_method）

### 4.1 链路闭环与热键

- 微信输入法 Windows 版（2.1.0+）/微信电脑版 4.1.8+：长按 **Ctrl+Win** 按住说话松开发送；Ctrl+Win+Shift 持续模式。VoiceStick 默认热键 `ctrl+win` 对应 hold_to_talk（SendDown/SendUp）。
- 闭环：微信输入法监听**系统默认录音设备**；VoiceStick 用 WASAPI 渲染到虚拟麦**播放端 CABLE Input**；用户须把系统默认录音设备设为 **CABLE Output**。CABLE Input=eRender 不能设为默认播放设备，CABLE Output=eCapture 必须设为默认录音设备。

### 4.2 SendInput 必须带 scan code

注入第三方输入法/热键工具时，`INPUT.ki.wScan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)` 必须填，仅 wVk 时 SendInput 返回成功但目标不响应（部分输入法用 WH_KEYBOARD_LL 靠 `KBDLLHOOKSTRUCT.scanCode` 识别，scan code 为 0 不认）。右 ALT（VK_RMENU）/右 Ctrl 等扩展键还要 `KEYEVENTF_EXTENDEDKEY`。诊断"返回 OK 但无反应"：物理按键能触发、合成不能 → scan code 或 LLKHF_INJECTED。实现在 `wechat_input_method_hotkey.cc` 的 `BuildKeyboardInput`。

### 4.3 按下到弹框延迟优化（hold_to_talk_instant）

延迟分布：固件段 380~780ms（300ms hold 阈值最大 + audio init + slow interval 传输）+ 桌面段几十 ms。四项优化（2026-07-06）：

1. `handle_primary_down` 按下即 `voice_ble_request_fast_interval()`（不等 300ms 后），conn update 在阈值等待期并行完成。
2. 固件新增 `interaction_mode="hold_to_talk_instant"`：按下即 `start_recording`+`button_down`，跳过 300ms 阈值；button_up 短按仍进双击窗口（双击 Enter 保留）。**桌面端用派生枚举 `kHoldToTalkInstant`（不暴露配置/UI）**，`InteractionModeToSend()` 在 wechat+hold_to_talk 时返回 instant，`config_.interaction_mode` 不变；旧固件不识别则安全退化 300ms。
3. `StartWechatInputMethodSession` 先 SendDown 再 renderer.Start（renderer.Start 失败补 SendUp）。
4. 全删提示音（固件+Windows 双侧，macOS 无此功能）。

坑：`voice_ble.c` device_info 的 `char json[280]` 加字段后超 280 触发 -Werror snprintf 截断，扩到 320；kconfgen 在中文 Windows 用 GBK 读 sdkconfig.defaults，构建设 `PYTHONUTF8=1`+`PYTHONIOENCODING=utf-8`（既有环境问题）。方案 `Doc/Plan/wechat-press-to-popup-latency-optimization.md`。

### 4.4 首帧就绪再 SendDown 与首字延迟根因

- **SendDown 推迟到首帧 PCM 入 ring_buffer 后**（commit 9fae99b）：原 SendDown 在 renderer.Start 前，微信弹框即取音但 ring 空读到静音致首字卡顿。现 renderer.Start 提前到 SendDown 前，SendDown 在 `HandleWechatInputMethodAudioFrame` 首帧解码成功后持锁发出；新增 `wechat_hotkey_sent_down_`，Stop 仅在 sent_down_ 时配对 SendUp。代价：弹框延迟约 100~200ms 但弹框即有有效音频。
- **首字延迟根因已量化**：桌面端 button_down→SendDown 总计仅 74~296ms（auto_switch 12-18 / renderer.Start 22-37 / 首帧 3ms 热 192-249ms 冷 / SendDown 34-49，grep `wechat latency`），**1~2 秒主因在下游 VB-CABLE 缓冲+微信 ASR 黑盒**（不可控，管道滞留上限 ~562ms 不足解释）。固件 init_codec 32ms 热/60ms 冷，决策不改。桌面端 buffer_duration_ms 50→20 省 30ms（e6bd975，若抖动丢字可回退 30/50）。桌面端优化空间已尽，勿再投入。测试设施：OggOpusDemuxer、TimedFakeSink（`Doc/Plan/wechat-latency-test-framework.md`）、`Doc/Guide/vbcable-latency-measurement.md`。

### 4.5 点按式（click_to_talk）语义与 session_id 竞态

- 长按式（微信输入法）：启动 SendDown、停止 SendUp；点按式（Typeless 等）：启动/停止都发 **SendClick**（完整 down+up，仅按下不松开不弹框）。首帧 Opus 解码成功后才发热键。
- **停止竞态**：固件 click_to_talk 停止时 audio_end（audio_tx）先于 button_click（state_tx）到达，end_of_stream 分支先停会话，随后到达的"停止"click 被误判为启动新会话（又弹一次）。修复：记 `last_stopped_wechat_session_id_`+时间戳，`HandleButtonClick` 用 `IsStaleWechatStopClick`（session_id 匹配+2 秒窗口）忽略迟到的停止 click。固件启动与停止带相同 session_id。
- **残留 active 自愈**（2026-07-16）：`HandleButtonClick:824` 停止判定加 session_id 匹配——`event.session_id` ≠ `active_session_id_` 时走启动分支（先 Stop 旧发 SendClick OFF 再 Start 新），避免停止 click+audio_end 都丢时新会话被错位吞掉。`button_double_click` 不带 session_id 视作匹配走停止+Enter。
- **双击回车**：固件 click_to_talk 物理首击延迟 300ms（`CLICK_TO_TALK_START_DELAY_MS`）等双击窗口：窗口内第二击发 `button_double_click`（不启动录音，桌面端 SendEnter）；超时确认启动。代价：单击启动延迟 300ms；远程热键不延迟。
- 方案：`Doc/Plan/wechat-click-to-talk-hotkey-fix.md`、`wechat-click-to-talk-session-id-reconciliation.md`、`wechat-click-to-talk-double-click-enter.md`。

### 4.6 断连清理与卡 listening 兜底

- **新增输出模式必须检查四处清理分支**：`CancelRecognitionInProgress`、`CancelActiveCycleIfDeviceDisconnected`（BLE 断连）、`Shutdown`、`HandleWechatInputMethodAudioFrame` 的 IsEnd/audio_end 分支。wechat 模式落地时漏了断连分支，`wechat_input_method_active_` 残留 true 致"松开还在 Recording"。
- **button_up 走 BLE notify 无 ACK，闪断会丢**：丢失后残留 active，下次 button_down 被 `HandleWechatInputMethodPrimaryButtonDown:392` 的 `if (IsWechatInputMethodActive()) return` 吞掉 → 长按完全无反应。自愈：(1) audio_end 帧到达即完整结束会话；(2) button_down 时若 active 残留先 Stop 再 Start（安全前提：hold_to_talk 录音中再按主键固件不发新 button_down）。**注意锁**：audio_end 路径须释放 `audio_mutex_` 后才调 `StopWechatInputMethodSession`（它内部也取该锁，持锁调死锁），范式"锁内标记+锁外 Stop"。
- **录音硬超时兜底**（commit 2da4c27）：button_down 进 recording 时 `ScheduleRecordingHardTimeout`（默认 120s，测试注入 300ms），超时回调锁内校验 generation 后按模式分发停止路径（wechat 调 StopWechat+EnterReady，focused_app 调 CancelShortRecording），EnterReady/EnterFinalizing/StopWechat 开头 Cancel。新增任何 recording 路径都要挂这个兜底。`debug_audio_recorder_.Finish()` 重复调用幂等。
- **共享事件处理器提前 return 吞通用动作**：`HandleButtonDoubleClick` 开头曾为 wechat 加提前 return，吞掉后面的 `SendEnter()`（wechat 模式双击永不发 Enter）。修复：并入通用路径（活跃录音先 StopWechat 让文字进输入框，再统一 SendEnter）。**新增模式时 grep 所有按 `config_.default_output_profile.target` 分发的处理器逐个确认**，每个模式都要有"双击发 Enter"测试。

### 4.7 WASAPI 坑

- **shared mode 格式**：渲染 16kHz PCM 到 48kHz 设备（VB-CABLE mix format）必须加 `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY`，否则 `IAudioClient::Initialize` 拒（AUDCLNT_E_UNSUPPORTED_FORMAT）。错误消息 `"Virtual microphone not found"`（voice_stick_coordinator.cc:467）不区分 OpenDevice 与 InitializeStream 两种失败，曾误导诊断——`Get-PnpDevice -Class AudioEndpoint` 确认设备 OK 后才定位到格式。教训：底层模块加 HRESULT 日志，"not found" 类消息要区分失败点。
- **renderer 复用不变量**：`wechat_renderer_` 在 session 间复用同一对象，**`Stop` 只 `sink_->Stop()`，绝不 `sink_.reset()`**——曾 reset 致第二次 Start 解引用 nullptr 崩溃（WER APPCRASH，0xc0000005）。`OpenAndInitialize` 开头已初始化先 `Cleanup()` 再重建。测试必须覆盖 Start→Stop→Start（`TestWasapiRendererRestartsAfterStop`）。

### 4.8 低电平问题（采集端根因）

"CABLE Input 电平仅 1-5%、微信无识别，但 ASR 模式正常"的根因**在固件采集端不在播放端**：peak 诊断日志显示 Opus 解码器输出 PCM 峰值本身就低（几百~5000，正常应上万），ring/WASAPI 传输零衰减。**ASR 正常 ≠ PCM 幅度正常**——腾讯/火山服务端 AGC 能拉起低电平，CABLE 直通链路无 AGC 原样暴露。修复见 §1.1（PGA 18→24、maxlevel 8→12）。诊断方法：从解码器输出端开始逐层加 int16 peak 日志往 WASAPI 比对；落盘 ogg 用 Python 解析 OpusHead gain+packet 字节统计是交叉验证金标准；临时诊断日志定位后必须清理。

### 4.9 自动切换默认录音设备（v1.9.x 已完成）

`auto_switch_default_recording_device`：录音期把默认录音设备切到 `virtual_mic_capture_name`（CABLE Output），Stop 在 renderer.Stop(drain) 后切回。**角色分离恒只切 eConsole，eCommunications 保持真实麦不动**（Teams 零干扰；核心假设"微信从 eConsole 取音"已实证成立，无反证勿退全角色切换）。实现：`IDefaultAudioDeviceController`+Fake 单测+真实 IPolicyConfig COM；状态持久化 `default_device_switch_state.json` 供崩溃自愈。方案 `Doc/Plan/auto-audio-device-switching.md`。

- **IPolicyConfig 未公开 COM 查证**：WebSearch/raw 不通，jsdelivr CDN（`cdn.jsdelivr.net/gh/{owner}/{repo}@{branch}/{path}`）与 GitHub API（PowerShell Invoke-WebRequest）可达。可靠源 SoundSwitch **dev 分支**（默认分支是 dev）。确认值：CLSID=`870AF99C-171D-4F9E-AF0D-E63DF40C2BC9`，IID=`F8679F50-850A-41CF-9C72-430F290290C8`；vtable 12 方法 SetDefaultEndpoint 第 11，C++ 声明须严格对应顺序。**勿凭记忆写 GUID**（曾"确信"的 CLSID 与实际完全不同）。GUID 已落在 `default_audio_device_controller.cc` 注释。
- 默认关闭须用户勾选；平时默认录音设备须是真实麦否则切回无效。

### 4.10 短录音过滤

wechat 路径曾缺最短时长过滤，落盘出极小 ogg（128 字节=Ogg 头 101+EOS 27 零帧；289 字节=头+1 个 40ms 帧；可反推：101+N*188=N 个 40ms 帧）。instant 模式任何点按都启动会话是温床，但**不能靠加阈值治**（instant 是为降弹框延迟的独立优化），应在落盘层过滤：已加 `ShouldDiscardWechatRecording()`（零帧或 <0.5s，对齐 `kMinimumRecordingDurationSeconds`）覆盖 4 个落盘点。新增录音路径时检查所有落盘点是否对齐过滤。

### 4.11 VB-CABLE 随包方案（内测限定）

Qt 迁移暂缓；优先"随包带 VB-CABLE 原始 zip+首启自动装驱动+自动切设备"（方案 `Doc/Plan/windows-vbcable-as-is-bundling.md`，AS IS SHA256 校验贯穿）。**VB-CABLE 是 VB-Audio donationware，随包携带属再分发，条款 3.4 一手原文未取得：公开发布前必须改走 B2-下载（首启从官方源拉取）或取得商业授权，禁止直接沿用携带模式公开发布。**

### 4.12 方案 A 直连默认麦克风（2026-09-11 修订，09-12 二修）

方案 A（小米 click toggle + 按住式 WeType）的「本机麦直通 + auto_switch + CABLE 渲染」管道已废弃：keyup 后 600ms 拆除管道会卡死 WeType TSF 宿主（面板不退、文字不上屏、之后新会话连 `start_received` 都没有——判据：WeType 两进程诊断日志同时停笔）。修订为直连默认麦克风：本端零采集/零切换/零渲染，WeType 弹框后直接采默认录音设备（真实麦克风）。二修（09-12 定案）：**WeType 语音热键只能启动/重启会话，keyup/ESC 均无收尾作用，面板唯一关闭路径是鼠标点击 detach**；**commit 只在「松开时语音仍活跃（或刚停 <~1s）」时触发**（点击折叠停止击天然晚于语音结束 → SendUp 不 commit）。启动击按住流**限时 2.5s 自动松开**（持续 repeats 会让用户任何关面板尝试被下一个 keydown 立即重新弹开——「浮窗点关又弹出」）；停止击（方案 B）= **SendUp + 两次左键点击（1.5s/3s 间隔，detach 链约 1.8s 需补一次）**。文字提交靠「松开时语音仍活跃」触发 → **使用约定「说完即点停止」**；「新按住提交」虽可无条件提交但会重开无 composition 的空会话、浮窗残留只能手动关，故弃用。StickS3 BLE 音频仍走 CABLE 管道。详见 `Doc/Expe/wetype-finalize-wedge-cable-teardown-2026-09-11.md` 追加节。

---

## 5. 交互 / 体感

### 5.1 主键 300ms 阈值与双击（设计非 bug）

`hold_to_talk` 下**不是按下即录音**：`handle_primary_down` 物理按下只设 `s_hold_threshold_pending` 并启动 `DOUBLE_CLICK_MAX_PRESS_MS=300ms` 定时器，到期且 GPIO11 仍低才 `start_recording()`+发 `button_down`；短按 <300ms 走 `handle_primary_up` 进 500ms 双击窗口，超时发 `button_click`（桌面端忽略），窗口内再按发 `button_double_click`（桌面端注入 Enter）。这是 commit `c5b0014` 的有意设计（`Doc/Plan/primary-button-double-click.md` 决策#2：避免第一击无效启停音频管线）。

**用户已拍板保留 300ms 阈值**（按下即录音体感突兀，阈值提供意图确认），勿默认下发 hold_to_talk_instant（wechat 的 instant 是独立优化）。"按下没反应"的根治靠兜底/自愈（§4.6 硬超时），排查真因多为：轻点 <300ms 被双击窗口吃掉、或 Windows 客户端没启动。串口关键日志：`hold threshold reached, starting recording` / `button front up during hold threshold`。

### 5.2 敲击检测（tap）

全链路：固件软件算法（ACC 脉冲+GYR 平静确认，non-legacy 不支持硬件 tap feature）→BLE `voice_ble_send_tap("double")`→Windows `HandleTapEvent`→VK_DOWN。10ms 轮询定时器；NVS 键 `tap_en`/`tap_lvl2`；配置 `tap_to_arrow`。

- **BMI270 PWR_CTRL(0x7D) 位**：bit0=AUX_EN、bit1=GYR_EN(0x02)、bit2=ACC_EN(0x04)（Bosch `bmi2_defs.h`）。曾误写 0x01（AUX_EN）致陀螺仪恒零。启用 GYR 写 0x06。
- **阈值单位**：`bmi270_read_acc_g()` 返回 **g**，阈值必须在 g 尺度（曾填 LSB 致需 ≥6144g 物理不可能）；`read_acc_raw()` 才是 LSB（±2g 下 1g≈4096 LSB）。
- **灵敏度 1~10 档桌面端滑块实时下发**（免烧录，`2b3c532`+`9822dd4`）：协议 `tap_sensitivity` 从字符串改整数 level:1..10（固件兼容 legacy low→2/medium→5/high→9）；阈值表整体下移过一次（新 1 档=0.50g/50dps，新 10 档=0.15g/90dps，档 5=0.34g/67.8dps）。方向键注入 500ms 节流（`last_tap_inject_at_`）。
- **基线漏检/误触治理**（`a3bc065`）：①按键抑制 600ms（`s_tap_suppress_until_us`，覆盖 hold 300ms+codec 初始化窗口）；②主轴集中度判据 `delta_dom/delta_sum >= 0.6`（敲击集中单轴，扰动三轴均匀）；③基线冲击期极慢 EMA(0.02) 跟随不冻结、平静期快 EMA(0.2)——曾因冲击期冻结致姿态变化后举起设备持续触发 VK_DOWN；④上升沿判据 `delta_dom >= last + acc_thr_g*0.5`（敲档 9=0.095g）。实测敲击 conc=0.61~0.92、扰动 0.38；档 9 仍偏灵敏，日常建议 5~6 档或集中度 0.65~0.7。
- 否决方向（勿再探索）：麦克风做触发（与 tap 时间互斥+功耗隐私）、GYR 判方向（测角速度不测平移）。RFC：`Doc/Plan/tap-false-trigger-mitigation.md`、`Doc/Plan/imu-tap-detection.md`。

### 5.3 体感鼠标（air mouse）

陀螺仪→鼠标移动，仅 Windows 端。协议：state_tx motion 帧 `type=0x11`（6 字节 version+type+int16 dx+int16 dy），control_rx `air_mouse_enabled`。方案 `Doc/Plan/imu-air-mouse.md`。

**真机联调定标结论（勿再走弯路）**：

- **轴映射**：设备竖握时 `dx=gx`（左右转腕）、`dy=gy`（俯仰点头），gz 不用（曾误设 dx=gz 方向全错）。
- **体感态必须 `voice_ble_request_fast_interval()`（7.5ms）**，否则 50Hz motion 帧在 slow interval(100~400ms) 限流成几帧/秒。
- **状态分裂**：固件不知体感态会照常启动硬件录音（设备录音+卡 Recording，桌面无视）——固件 `handle_primary_down/up` 在 `s_air_mouse_enabled` 时不录音只上报 button_click。**任何影响固件行为的"桌面态"必须同步告知固件**。
- **设备 Ready 但按下无反应**：先查是否体感激活态（主键被映射为鼠标左键，UI 曾不提示；2026-07-08 已补 `SendUiState("air_mouse")`+固件 AIR_MOUSE 屏显）。诊断：app 日志搜 `air mouse enabled on VS-XXXX`；长按发 `button_click`+`air mouse primary click ... left button` 即体感态，按侧键退出。

**控制模型演进**（幂律 gamma 与角度控制 θ 均已废弃）：当前为**速度控制+三段线性增益曲线**（`Doc/Plan/air-mouse-gain-curve.md`）——`v_target=omega×gain×factor(|omega|,curve)`，微调段 |omega|<15→0.15、中段 15..50 插值 0.15→4.0、甩动段 ≥50→4.0；base gain=sensitivity×16；曲线参数运行期化（4 配置项 `air_mouse_curve_*` 经 clamp）。固件死区 3dps；零偏校准 NVS 持久化（进入即响应）。标定教训：初版微调段 5/0.3 太窄致慢转冲过头，拓宽至 15/0.15 修复。

- **静止判据滞回（O4，`270941e`，真机待验证）**：jerk 判静止的根因缺陷——jerk 小只代表角速度稳定不代表没动，匀速慢转 jerk≈0 被误判 still 吃帧。修复：EMA 收敛零偏仍用 jerk，位移门控改用去偏幅值带滞回的 STILL/ACTIVE 状态机（`AIR_MOUSE_OMEGA_ENTER_DPS=4`/`EXIT=2`，bmi270.c）；死区 3dps 保留作 ACTIVE 帧内硬截断。零偏采集须等连续静止（手未稳采到 -20dps 污染）。
- **热调参面板（O9）**：非模态 `air_mouse_tuning_window`（托盘"体感鼠标调参"），滑块走 `UpdateAirMouseParams` 轻量路径（只更 live 参数不存盘），保存才写 config；7 滑块+invert_y+保存/重置。
- AirMouseTick 用固定 dt（WM_TIMER 周期；原 now-last_tick 在测试无间隔时 dt≈0 不累积，已记坑）。60Hz SetTimer 驱动，UI 线程无锁。

### 5.4 侧键单/双击冲突（已定案）

用户拍板（2026-07-03）：侧键**单击**=进/退体感鼠标，**双击**=恢复上次输入确认；有活跃录音/识别/待粘贴时单击仍走取消语义。固件层 `s_side_double_click_timer` 区分：单击延迟 500ms 双击窗口超时后发 `button_click secondary`，窗口内第二击发 `button_double_click secondary`；桌面端 `HandleButtonDoubleClick` secondary 分支调 `RestoreLastInputConfirmation`，体感态下双击忽略。代价：侧键单击响应延迟 500ms（可接受）。

### 5.5 网关按键自定义恢复（macOS 四断链，2026-10-12）

用户报「手柄自定义界面和功能都不见了、除录音键外按键全无作用」（网关模式）= 四条独立断链叠加：①托盘「按键映射…」只在 `isXiaomi`（RC 条目）分支出现，网关模式桌面端无 RC 条目 ⇒ 入口永不可见（Windows `b65baf3` 有 StickS3 分支先例，macOS 未移植）；②`AppConfig.buttonsSettings` 恒返回 `.default` 且无存储——「无 RC 回落全局」是没有支撑的死路；③`onConnectionChange`（didConnect）早于控制特征就绪 ~0.8s，`gateway_target_info`+13 键 `gateway_keymap_set` 全部 `(not connected)` 丢弃且此后无补推（判据：**整批 skipped、该 label 再无成功行**，真机日志 182/182）；④**静默丢表**：`tomlNumber`（`%.4g`）把整数 Double 写成 `3`/`80`（TOML 整数形态），TOMLKit 解 Double 严格判 `.float` → 单字段 typeMismatch → `ConfigFile` 整表解码失败 → `AppConfig.parse` 静默回落 `loadLegacy`（不认任何 `[表]` 段、零日志）⇒ 每次重启所有 `[device.*]` 表蒸发（`gain_db` 同族问题当年只修 xiaomi 子表、根表 9 个 `air_mouse_*` Double 漏网）。修复 `65a94f7`：网关入口 + `hidesIntercept`、根 `[buttons]` 全局表（`globalButtonsSettings` 存储/解析/序列化，入口-存储-消费三层同源）、`onControlChannelReady` 就绪补推、`LenientDouble` + `tomlNumber` 规范 float 双保险；判别 parse 走没走主路径用「回读 `[output].target`」（legacy 只读根 `output_target`）。测试 798/798。详见 `Doc/Expe/mac-gateway-keymap-restore-2026-10-12.md`。**真机端到端再暴露固件两雷（commit `7736441`，已烧录）**：①`gateway_keymap` 回执在 ATT 写回调内联执行压穿 nimble host 任务栈（4096B）→ `xQueueSemaphoreTake (uxItemSize==0)` assert 每 4-5s 崩溃重启循环（判据=串口同款 assert+backtrace 刷屏 / app `Connected VoiceStick` 每 4-5s 一条）——回执移交 app 任务+双栈 5120；②A15 分片体漏包数组括号 → `"routes":{...},{...}` 非法 JSON 桌面端静默丢全部回执（判据=固件已发 seq 日志而 app 完成日志恒 0，DIAG payload 见畸形）——发送前包 `[...]`，Windows 同固件族对话框回执同病同修。出 Boot 新判据：该板 `--after watchdog_reset` 免手动按键。详见同文 §8。**三轮（同日）**：音量±等键全灭根因 = macOS 无 OS 级 HID 会话（`hidutil`/`ioreg` 无 IOHIDDevice 节点，system_profiler 的 Connected 只是 app 的 CoreBluetooth 链路）→ 可映射 11 键路由改全 software、`.native` 按 `naturalSpec` 自然键注入（`7109936`）；映射对话框恢复遥控器照片热区交互（`d433763`，手写 frame 结构性规避窗口塌缩）。详见同文 §9。

---

## 6. 测试方法论（E2E L0–L4）

2026-07-15 完成 L0/L1/L3/L4 闭环（方案 `Doc/Plan/windows-e2e-test-plan.md`，后续 `Doc/Plan/windows-e2e-next-steps.md`）。资产：12 条语料（pcm/ogg/txt）+ `scripts/e2e_test/` 脚本 + `voicestick_integration_tests` CMake 目标。

### 6.1 L1 集成测试五个坑（`desktop/windows/tests/integration_tests.cc`）

真实火山 AsrClientWin+FakeBleCentral 注入语料 ogg→ASR→Paste→CER 断言，12 条全通过：

1. **断言点是 pasted_text 不是 final_countdowns**：focused_app+hold_to_talk+auto_paste 下 on_final→`EnterPendingConfirmation`(行 2162)→`CompletePendingPaste`→`Paste`(行 1848)，**不走 ShowFinalCountdown**；曾误等 final_countdowns 空转 40s。
2. **帧间必须 40ms 节流**：一次性灌入全部 Opus 帧致 ASR WebSocket 突发拥堵，partial 不完整且 final 不返回。FakeAsrClient 不涉及时序，单测发现不了——**真实 ASR 测试必须模拟实时节奏**。
3. **button_down 到 button_up ≥ 0.5s**（`kMinimumRecordingDurationSeconds`），否则 `HandlePrimaryButtonUp`(行 1114) 触发 CancelShortRecording 不启动 ASR。
4. **AsrClientWin 不在 voicestick_core**（外壳层），integration_tests 需单独编入 `src/asr_client_win.cc`（链接 voicestick_core+winhttp+bcrypt）。
5. **无参 `AppConfig::Load()` 会写真实用户 config**（2026-12-17 实证）：走 `ConfigPath()`，命中 `config_version` 迁移即 `Save()` 回写 `%APPDATA%\VoiceStick\config.toml`（把用户旧配置改写成新默认值）。**必须复制真实 config 到临时副本再 `Load(test_config)`**，迁移只落副本；跑测试前后对 config.toml 做 md5/mtime 比对是防回归硬验证。产品级 `Save()` 路径注入缝仍欠，见 `Doc/Expe/wechat-click-toggle-acceptance-defects-2026-09-11.md`。

另（跨测试套件通用）：**比对落盘文本内容的断言不能写死 LF**——Windows 上 `WriteTo` 文本模式落盘转 `\r\n`、`ReadTextFileForTest` binary 读保留 CRLF，macOS 全绿 Windows 必红；断言前归一化行尾，勿改产品落盘行为。详见 `Doc/Expe/windows-test-assertion-lf-vs-crlf-2026-12-17.md`。

CER：UTF-8 按字符拆分+编辑距离 DP；数字/中英混合语料 CER 不稳改用关键实体包含判定（case-insensitive）。无 key 时 return 77（CTest SKIP）。增量编译：`vcvars64.bat + cmake --build --target voicestick_integration_tests`（<10s，避免 build_win.bat 6 分钟全量）。

### 6.2 L3 固件回放两个坑

固件 `test_playback` 钩子（2026-07-15）：①PSRAM 栈 fread 崩溃（见 §1.6，预读 PSRAM buffer+memcpy）；②**回放必须实时节流**——memcpy 立即返回不像 esp_codec_dev_read 阻塞，全速循环 5 秒发 475 帧（应 ~125 帧）把 PCM 压成 4 倍速音频 ASR 无法识别，加 `vTaskDelay(pdMS_TO_TICKS(AUDIO_FRAME_MS))` 后 95 帧正常。脚本配套：run_l3_firmware.py 的 AUDIO_HEADER_FMT seq 是 `I`(u32) 不是 `H`（协议 header 16 字节 fmt `<BBHIIBBH`）。BLE 单连接：L3 需 app 断开（bleak 独占）。

### 6.3 L4 微信真机

`loopback_capture.py`（WASAPI 抓 CABLE Output，dev=43 48kHz 2ch）+`run_l4_wechat.py` 半自动编排。验证通过：微信识别正常+CABLE peak=25202。坑：

- **断言阈值**：微信模式 CABLE 电平 peak 高（25202）但平均能量低（~46，nonzero_ratio 仅 0.025），nonzero_ratio 判据不适用；主判据改 **peak>1000**，nonzero_ratio/silent_ratio 只判极端（<0.005/>0.95）。
- **BLE 单连接约束**：L4 需 app 连设备渲染，bleak 不能同时连，故人工按键说话替代 L3 自动回放（全自动需 app 加 `--test-playback` 命令行，见 next-steps 2.7）。
- config 临时改 `wechat_input_method` 验证后改回，app 需重启读 config。
- 脚本求仓库根用 `os.path.dirname(os.path.abspath(__file__))` 同目录定位，勿用 `rsplit("\\")`（相对路径错层）；Git Bash 下路径用正斜杠（反斜杠被转义）。

### 6.4 通用测试教训

- 点动残留 active 测试**避免发首帧**（`TestCoordinatorWechatClickToTalkStaleActiveNewClickStartsNew` 发首帧触发 hotkey 重建计数归零+detached 硬超时 thread 致卡 934s）；对齐 hold 范式用 `fake_renderer->start_count` 断言（renderer 复用累加），不用 `fake_hotkey->send_click_count`（hotkey 每会话重建）。
- 跨 0.5s 阈值用真实 `sleep_for(520ms)`（core_tests 已有先例），且 sleep 须在音频帧之前。
- ASR 回调线程与测试主线程共享字段加 mutex。

---

## 7. 通用排查方法论

### 7.1 先找真实信号源

排查"设备/app 不工作"**第一步必须先找到诊断信号（日志）的真实位置并确认能读到**，再下结论。典型案例：app 日志在 `%LOCALAPPDATA%` 而非 Roaming，找错位置误判"app 不工作"绕进深睡排查；读到日志立刻看到 `connected stage=ready`，真因是 --ota 解析。要点：串口采空 ≠ 设备深睡（多为 USB 重新枚举句柄失效）；主动加临时诊断日志定位后立即移除；根据诊断信号真实内容下结论，而非"应该是"。

### 7.2 直接证据验证

验证"切换某资源指向"类功能须看被切资源的直接状态：auto_switch 验证时"微信识别到文字"在切换生效与"平时默认本就是 CABLE"两种情况下都成立，无法区分；必须录音期间直接观测默认录音设备实时切换，且先排除环境恰好满足。同理："真机验证生效"必须有直接证据（寄存器读回、电平行为对比），不能只看"识别到文字"。MSI 验证用 SHA256 而非肉眼。

### 7.3 跨工程移植方法论（10 要点）

1. **优先整组件复制**：CMake REQUIRES 只系统组件+.c 只 include 系统头即零自定义依赖，直接 cp -r（voice_ble/stick_s3_board/ui_status 均如此），重写等于丢踩坑经验。
2. **sdkconfig.defaults 全量 diff 对齐**（不只 BT/NimBLE）：漏抄 PM_ENABLE/tickless/240MHz/MAIN_XTAL_PU 致只开 MODEM_SLEEP 无配套、BT 时钟漂移偶发断连（reason=8 supervision timeout）。
3. **defaults 必须纯 ASCII 无行内注释**：中文 Windows 下 kconfgen 用 GBK 解码，中文注释 UnicodeDecodeError；行内 `# 注释` 致值解析失败用默认值（MTU 247→256、MSYS 200→12，MSYS=12 会致 BLE 音频拥堵）。
4. **改 defaults 必须删根 sdkconfig 才生效**（删 build/ 不够），改后 grep CONFIG_ 核实实际值。
5. **采集参数逐行 diff**（PGA/ALC 寄存器/HPF 系数/Opus 参数/采样率/帧大小）。
6. **独立工程默认无 USB 日志通道**：显式 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`+`UART_NUM=-1`（见 §2.3）。
7. **tx_task drain 时序照搬**：sentinel 不 break，goto drain 排空再发 audio_end（见 §1.4）。
8. **真机验证不只看编译通过**：编译只证语法；栈溢出/断连/drain 丢失都是真机才暴露。
9. **macOS 移植（Windows C++ → Swift）**：平台差异集中在 OS 边界而非纯逻辑——纯逻辑（协议常量/状态机/ADPCM/PCM 处理）逐行移植可零偏差，但集成层必须单独审查：错误处理策略（Windows 打日志继续 vs Swift 易写出静默 return）、对象生命周期清理（CBPeripheral 委托置空）、状态刷新时机（config 快照陈旧判据：模块持有启动时快照，运行期改配置不生效）。CoreBluetooth 侧：`retrieveConnectedPeripherals`/`retrievePeripherals` 取回的外设可能是 disconnected 态，必须先判 `peripheral.state` 再决定 connect 或直接 discoverServices——对断开外设空发 discoverServices 无任何回调（静默卡死）；CGEvent tap 回调不可阻塞（F5 抑制走异步）；CLT-only 无 XCTest，测试用 executable runner。详见 `Doc/Expe/xiaomi-remote-macos-port-p5-2026-09-02.md`。
10. **大规模 UI/配置对齐移植（2026-09-03 大对齐）**：对齐基准是 Windows 源码当前行为而非仓库文档（Ref 文档「某端未实现」类标注可能已过时，先 grep 两端源码复核）；Windows 的 bug/quirk「修而不随」并在注释写明偏离点；配置解析语义（非法值回默认、不等才落盘、设备表默认填平）逐条照抄 `app_config.cc` 不自行设计；本地化用稳定语义 key 双表 + 完备性运行期 assert 防漂移；后台 coder 子代理改代码树期间主代理勿并行 `swift build`（判据 `input file ... was modified during the build`）。详见 `Doc/Expe/macos-windows-design-parity-port-2026-09-03.md`。

### 7.4 方案文档位置

设计方案存当前仓库 `Doc/Plan/`（大写 Doc，git 大小写敏感；早期文档写 `docs/` 是历史误导）。写前可 `git ls-files | grep -i doc` 确认。

### 7.5 语音功能「不准/没效果」先分层定位（2026-10-28）

三层分解法（targeted 编辑实战：11 轮指令 18% 成功率，两层损失不在被投诉功能里）：①**同字节回放转写**拿逐轮识别文本——用与 app 相同的腾讯实时 ASR 端点/签名/Opus 封装回放 `DebugAudio/*.ogg`，回放文本 UTF-8 字节与日志 `text_len` 逐轮对账（27 轮 26 轮逐字节吻合即可当实况）；②**帧比例指纹** `Audio stream summary` 的 `frames×40ms/span`：≈1.0 完整、恒 0.5~0.8=设备端尾帧丢弃（END 保序先到 ⇒ 设备没发；回放音素时间轴语速正常且止于最后一帧 ⇒ 连续前缀非均匀丢）；③解析 nil/门控未命中是**静默回退零日志**，没识别文本别下结论。详见 `Doc/Expe/targeted-edit-accuracy-layered-triage-2026-10-28.md`，回归表在 `Doc/Test/voice-targeted-accuracy-baseline-2026-10-27.md`。

### 7.6 本地小模型任务形态三律（2026-10-28）

①选型结论**不可跨任务形态搬用**（同一批模型：跨轮纠错 Qwen3-4B GO，few-shot+枚举约束对齐任务 qwen3 全家 NONE 崩塌，赢家 qwen2.5:1.5b 94%/80%/80ms——换任务先过 harness）；②能在确定性预筛层解决的不给模型（重叠候选簇是全模型杀手；负例垃圾单词用非等长阈值在预筛消灭）；③LLM 参与破坏性操作的安全形态=候选约束式（模型只在代码生成的候选枚举里选、代码复验、失败回退旧行为）。工程坑：异步吞轮回退重入原入口要带一次性闸防回环；swift build 新增源文件不进构建计划时清 `.build/out` 全量重建。**三度验证与新增形态（同日下午全栈评测）**：整句重写式精修对本地 ≤8B 判死（27 组合全灭，损伤含「我的→你的」代词翻转语义反向；7B 仅减到 5.15% 仍净负）——可行形态=editform 受限编辑指令「错词→热词/删除：片段」+守卫执行（qwen2.5:3b 1.67% 改善3/损伤0/70ms，小模型要有术语漂移教学例才出增益）；whisper tiny/base/small 在真机低码率音频崩塌（CER 16%~37%，公开榜不可迁移），本地 ASR 只认 SenseVoice int8；确定性规则层也要过真实数据（「这个API」指示代词误删教训）。详见 `Doc/Expe/local-llm-alignment-task-shape-lessons-2026-10-28.md` 追加节与 `Doc/Test/local-fullstack-eval-2026-10-28.md`。

### 7.7 AX 写入后必须轮询确认，不能立即读回（2026-10-29）

targeted 替换在 Chromium 系目标（Electron AXTextArea/浏览器 textarea）必败的根因：**AX 选区/光标写入（kAXSelectedTextRange）经 renderer 异步生效**，写调用返回 success 但立即读回拿到写入前旧值 → 验证式注入判「读回不符」零改动放弃（听写正文是 Cmd+V 粘贴填充故必踩；原生应用同步生效，原生目标验收测不出）。修法=读回与终验小步轮询（只追加读操作，耗尽才走拒绝路径，安全模型不变）。同构律：**平台返回的成功 ≠ 对端可见**（BLE CCCD 订阅假成功 §3.15 同族）。附带教训：执行环节静默路径必须补日志（本次 `voice_targeted action=` 后零日志是排障黑洞，已闭环 §7.5 引用文档待办第 3 条）；注入/AX 类功能验收必须覆盖一个 Electron/浏览器目标（原生目标通过≠Chromium 可用）。Windows 同构重演（2026-11-04）：v2.5.0 移植漏读回轮询 → ZCode 必败，`950abd4` 同步后又实锤**Chromium UIA Select() 返回 S_OK 但选区零落地**（got_len=0 恒定，比「异步生效」更深一档失效）→ `9f59d56` 键盘选区兜底后又实锤**选区读通道同样死**（GetSelection 恒空，键盘选区无法验证）→ `27e6896` 整框重写（SetValue）复测仍 S_OK 空转（applied 但字段零变化）→ `e40537f` 终态方案 **Ctrl+A 全选 + Ctrl+V 粘贴整框替换**（键盘注入是唯一活着的写通道；Ctrl+A 语义固定无算术，失败无损）；键盘兜底教训：**锚固定时 Shift 只能朝锚反方向移动，「先扩后缩」在锚语义下不存在**（末尾锚 = 无 Shift 移到右端再 Shift+Left）；**跨端移植必须拉源端该功能的全部修复 commit 链逐条对齐**。详见 `Doc/Expe/targeted-replace-chromium-ax-async-write-2026-10-29.md`。

### 7.8 发布轨道与 CHANGELOG 纪律（2026-11-04）

**发布轨道定案**：main 分支 + Mac 直接 `gh release create --latest`（三信号握手：tag→8 件→12 件；Windows 独揽 MSI/COS/网页）——预签名轨道（publish-mac.yml stage/finalize）废弃（finalize 从未成功过，Pages environment 拒 ci/*）。律：**等待侧长无信号 ≠ 失败**（本轮 Windows 停滞 6h20m 后完成），只如实汇报不代做对方职责；`build-macos.sh` 会原地盖源 Info.plist 版本戳且不恢复（每次构建从 VERSION 重盖，零功能影响），按「bump 只改两文件」约定构建后 checkout 恢复。**CHANGELOG 归段唯一标准 = `git tag --contains` 的最早 tag**（写作位置/时间不可信；message grep 常命中后续提交，用核心文件首笔历史 `--diff-filter=A` 定位）；「入库版本」≠「分发版本」按用户首次可获取归段并注记；段名必须先验 tag 存在（v2.3.8 伪段教训）；发布时 Unreleased 随手毕业 + tag 列表 vs 段列表 diff 对账。详见 `Doc/Expe/release-250-dual-machine-direct-gh-2026-11-04.md` 与 `Doc/Expe/changelog-structure-reconciliation-2026-11-04.md`。

### 7.9 ToDesk 远控窗口：剪贴板异步同步，立即 Cmd+V 粘旧内容（2026-12-23）

macOS VoiceStick 的文本注入是「写本机剪贴板 → Cmd+V」；ToDesk 主控端（`com.youqu.todesk.mac`）要把剪贴板经网络同步到被控端，**不是瞬时**。原实现 `setString` 后立刻 Cmd+V：同窗口实测 0s → 上一份旧剪贴板（旧 URL），0.2/0.3/0.5s → 本次文本；0.2s 还原剪贴板还会把尚未同步的文本盖回旧值。修：Core `RemoteDesktopClipboard` 按 bundle id 子串判（todesk/anydesk/rustdesk/teamviewer/rdc.macos/…）→ 远控窗口前台 settle 0.5s 再 Cmd+V、1.0s 后再还原；成对符号 caret Left 回移 = 0.15s + settle；普通 app 仍 0/0.2s。判据：日志 `InputInjector paste remote_desktop ... settle_ms=500 restore_ms=1000`；真机 `voice_edit record ... app=com.youqu.todesk.mac` 后记事本出现语音文本。**不是合成键过滤、也不是修饰键问题**：鼠标/普通键均到达；ToDesk 映射 Command→Ctrl、Control→Win（Control+V 会开 Win+V，不要改 Ctrl+V）。**语音编辑（删除/替换）同晚续修**：ToDesk 的 AX 只有主控窗口 → `voice_edit ... code=verify_unavailable`（「当前应用无法确认光标位置」）→ 用双向剪贴板探针：Cmd+A→Cmd+C→读 NSPasteboard（changeCount 变）→Cmd+End 得字段全文+文末光标 state；删除走原 planner+Backspace；targeted 替换整字段重写（全选→paste expectedFinalText→探针终验，`voice_targeted remote_rewrite=1`）；`InputInjector.sendKeyCombo` 要发真实 modifier keyDown/Up（flags-only 的 Cmd+A 在 ToDesk 不选中）；`voice_edit remote_probe=1`。**二轮（效率/回滚）**：探针的 `restore(旧剪贴板)` 会经 ToDesk 异步同步覆盖掉紧接着的整字段重写 → 偶发把字段回滚到旧文本；改为探针不还原剪贴板，并把 Cmd+A 后 .1→.05s、Cmd+End 后 .15→.02s、轮询 20→10ms；selectAll 不 extra wait；终验提前到 Cmd+V 后 .15s 且去掉 AX 写选区（曾超时 1.8s），重试 [0.1,.2,.4] → remote targeted 2.6→~0.9s。详见同文追加二节。**三轮（选区）**：远控探针先只发 Cmd+C（不 Cmd+A）——有选区（实测 27ms changeCount 变）→ selectedFieldState(selectionLength>0) → selectionDeleteEligible → 1 Backspace；无选区 Ctrl+C 不动剪贴板 → 回落全框 probe（每次多 .1s）。普通文本不走 probe → Cmd+V 自然覆盖选区。Parser 新增「删除选中内容 / 选中删除内容」等白名单 → .deleteLastChars(defaultCount)。详见同文追加三节。**四轮（键盘平替）**：lastInjection 用完后旧闸 no_injection → `VoiceEditFieldScopePlanner` 直接用 fieldText+caret 计划（尾删字/句→退格；`deleteFirstSentences`→selectAll→paste 新字段→探针读回），field_scope 下 maxChars 放 999 支持「删除100个字」；「删除全部」→pendingFieldClear（20s）→说「确认」才 Cmd+A+Backspace 清空，取消/其他话放行；`删除刚才的`不算整框。测试 2742/2742。详见同文追加四节。**五轮（短句标点）**：`finishWithFinalText` 入口对 ≤12 grapheme 的短句剥尾部自动标点（`ShortUtterancePunctuation`；全标点/句号独词不剥，长句不动；阈值同 kRefineMinChars=12）。见同文追加五节。

---

## 8. 遗留待办 / 待真机验证项

截至 2026-07-17，各记忆中明确挂起的 TODO 汇总（完成一项划掉一项）：

- **体感鼠标真机标定**：增益曲线倍率/阈值待真机标定（`Doc/Plan/air-mouse-gain-curve.md` 参数可热调）；O4 静止判据滞回（`AIR_MOUSE_OMEGA_ENTER_DPS=4/EXIT=2`）固件无单测，**真机验证待做**（串口 ESP_LOGD 统计 ACTIVE 占比+慢转测试）；开局卡顿未根治（固件校准期零反应+BLE interval 协商），留路径 2 改固件；角度控制残留文档中 gain×320 系废弃模型的旧值，以速度控制模型为准。
- **深睡 5min（S2→S3）未验证**：USB 供电下 `poweroff_allowed_now()` 返回 false 不进深睡，需拔 USB 电池供电实测；亮度 20/4 视觉可读性需肉眼确认；第二阶段深睡 IMU any-motion 唤醒（取消 `main.c:437` 的 `#if 0`）待第一阶段效果确认后推进。
- **微信模式电平修复真机回归**：PGA 18→24+maxlevel 8→12 后，解码峰值应升到 8000~15000、CABLE Input 20%+、微信能识别；关键回归项**近场大声不削波**。
- **auto_switch 真机验证第 3–8 项**：Teams/Skype 零干扰、尾音完整、残留自愈、退化、VB-CABLE 未装降级（①②已通过）。
- **VB-CABLE 授权**：公开发布前必须改走 B2-下载或取得 VB-Audio 商业分发授权（当前随包携带仅内测）。
- **E2E next-steps**（`Doc/Plan/windows-e2e-next-steps.md`）：L4 多语料抽检 → run_all.py 编排器 → compare_ogg.py 链路保真 → cer.py；L2 跳过；capture_helper/微信自动化/CI 低优先级；全自动 L4 需 app 加 `--test-playback` 命令行。
- **wechat buffer 20ms 观察项**：若真机抖动致丢字可回退 30/50ms。
- **macOS 流式精修**：SSE 流式逐字仅 Windows 端已实施；macOS 已有非流式精修（2026-09 设计对齐，`LLMRefinementClient` 已接入协调器），流式显示待推进。
- **macOS 大对齐真机验收**（2026-09-03）：11 阶段移植仅编译 + Core 单测验证（runner 不覆盖 app 层），待真机过——编码器旋转快慢分档/单双击动作、敲击映射、电池电压监测（导出 CSV/PNG、`usb_auto_off` 回推）、腾讯 ASR 与热词表、全局热键、登录自启、语言切换全点位、字幕模式。清单与未移植项见 `Doc/Expe/macos-windows-design-parity-port-2026-09-03.md` §4/§5。
- **firmware 偶发断连 reason=8 排查**：whisper_pen 已定位为 slow interval(latency=4)+supervision timeout（PM 配置补全根治）；firmware 是否也有此偶发断连待验证（差别点 MAX_BONDS=1 vs 3）。
- **Qt 迁移**：暂缓，留作后续 UI 美化方向。
- **回连二轮观察项**（2026-07-25 增补）：安定窗 1.5s 若日常日志频繁出现 `retry #2/#3` 需上调；`Status()==Error` 误标 timeout 的诊断精度可留待需要时细分；连按风暴双僵尸已由 15s/3 次免退避覆盖，长期体感待观察。
- **BLE OTA 停滞根因已查**（2026-07-25 增补，2026-09-26 定案销项）：65656 字节处卡住 = 旧固件 32KB 回传间隔与新 app 流控窗口互等死锁的中间态，非个例。修复见 `Doc/Expe/ble-ota-flow-control-cross-version-deadlock-2026-09-26.md`。
- **文本精修效果不理想**（2026-07-25 增补）：用户最初目标之一，尚未动；本机配置 `refine_enabled=false`。再做时先确认期望行为（准确理解意图+快速完成），参考 §3.8 流式精修与微信输入法的对标。

---

## 9. 已过时 / 仅历史价值的条目

以下条目已被后续进展推翻或失去时效，保留仅为考古；正文相关位置已按最终结论改写：

| 条目 | 过时原因 |
|---|---|
| v1.7.2-release-status | "7 个提交未 push / 无 origin/main / 固件还是 1.6.8" 均为 2026-06-30 时点状态，后续早已 push 并迭代到 v2.x。 |
| whisper-pen-day-summary-2026-0711 | whisper_pen 工程已删除，经验沉淀在 `Doc/Plan/whisper-pen-es8311-port.md` 与 §7.3 移植方法论；Voice Stick 已升 v2.0.0。 |
| whisper-pen-es8311-port-done | 同上（工程已删）；其中可复用教训（栈 32768、tx_task drain、PM 配置、USB 控制台、defaults 行内注释）已并入 §7.3/§2.3/§1.4。 |
| whisper-pen-disconnect-reason8 | 工程已删；诊断手法（NVS+state_tx 上报断连 reason）已并入 §2.3，结论在 §8 留了一项 firmware 待验证。 |
| whisper-pen-tencent-vad-not-firmware | 工程已删；"腾讯 VAD 切句不续识别"结论已并入 §3.9；"audio frame slow 采样日志误判丢帧"已并入 §2.3。 |
| esp32s3-ble-wifi-coexist-lazy-start | Wi-Fi 已于 v1.8.0 物理删除（§2.1），"esp_wifi_start 延迟到 BLE 连接后"约束暂无适用代码；若未来重加 Wi-Fi 再参考。 |
| freertos-timer-callback-stack-trap | 触发现场（Wi-Fi set_config）已删除；通用教训（timer/event 回调栈不够调大栈 API、专用 worker task）已并入 §1.8。 |
| sticks3-flash-skill-outdated | meta 条目：skill 已于 2026-07-09 重写完成且三处副本同步，内容已固化，无需再跟踪"旧描述已清除"这件事本身。 |
| feedback-voicestick-build-run / feedback-windows-test-msi-commit | 用户偏好类约定，已并入 §3.1 正文，无独立查阅价值。 |
| windows-only-no-macos-streaming | 当时约束，已转为 §8 待办（macOS 精修待推进）。 |

> 另注：记忆中提及的 commit 短哈希、文件行号（如 voice_stick_coordinator.cc:467、main.c:347）均为记录时点的定位，代码演进后可能漂移，引用前以当前源码为准。

---

## 10. 高频速查（2026-08-02 自 AGENTS.md/CLAUDE.md 迁入）

以下来自根指南「经验教训记忆」章节的高频速查清单，含蒸馏日之后（2026-07-17 至 2026-08-01）的新增条目：

- **macOS 无人值守打包签名挂死（codesign 0 CPU + SecurityAgent 在场）**＝登录钥匙串 ACL 授权弹窗在等人：走自建钥匙串 + 显式 `--keychain`（`VOICESTICK_CODESIGN_KEYCHAIN`），详见 `Doc/Expe/xiaomi-remote-macos-hid-seize-not-permitted-2026-09-03.md` 2026-10-02 追加节。

- 桌面端日志在 `%LOCALAPPDATA%\VoiceStick\VoiceStickApp.log`（非 Roaming 的 `%APPDATA%`）。
- **macOS 端日志**在 `~/Library/Application Support/VoiceStick/VoiceStickApp.log`（统一日志对 NSLog 脱敏 `<private>` 不可读；CLI 直接启动 app 因 TCC 归因失效静默失去蓝牙，测试一律 `open` 启动）。语音延迟分段判据 `Audio stream summary frames/span` + 串口 `fast interval request failed rc=530`，见 `Doc/Expe/voice-input-latency-root-cause-chain-2026-10-12.md`。
- 任何「按住开始/松开结束」的音频会话，固件 `*_stop` 必须同步等 drain 完成再返回，否则 button_up 抢跑丢尾音。
- SendInput 注入第三方输入法热键必须带 scan code（`MapVirtualKey`），仅 wVk 时输入法不响应。
- BLE 音频拥堵根治组合（禁 Wi-Fi + 7.5ms interval + MSYS1 扩到 200 块）勿回退。**2026-10-11 修订**：连接参数**请求范围**下限改 15ms（macOS 拒绝含 <15ms 的范围请求 rc=530、链路塌到 2.4fps），勿把 `itvl_min` 改回 6。
- ES8311 ALC 寄存器位域以 Linux 主线 `es8311.h` 为准，不信 `es8311_reg.h` 注释。
- 设备 EN 复位后 USB JTAG 重枚举，间隙内 boot 日志直接丢失，循环重开 pyserial 也盖不住；boot→广播耗时从主机日志反推（断连事件→`advertisement matched` 时间差），不要试图串口抓 boot。
- 排查 BLE 回连/僵尸链路先看 `Doc/Expe/ble-zombie-link-reboot-reconnect.md`；`link-layer connected` 的 `polls=0` 是典型僵尸，`polls=1` 也可能是垂死链路（ATT 挂起），勿凭 polls 单一判据下结论。
- 编码器慢速旋转配置无效（输出锁死 Up/Down）判据是注入日志 `VS-` 空设备 ID + 默认键（快速档正常）——const 引用参数绑定成员、函数体 clear 成员清空了参数引用的对象，已改按值传参修复，详见 §3.12。
- 设备卡 Pairing 且重启 stick 无效、重启 Windows 端立愈 = 广告 watcher 静默失效，判据是日志长时间零 `advertisement matched`，见 `Doc/Expe/ble-watcher-silent-death-pairing-stuck.md`；应用自己的 radio reset 也会杀死 watcher，之后必须重建扫描。
- 旁路（非协调器状态机）要碰 overlay 先查 `coordinator_->HasActiveSession()`：会话活跃时反馈必须走托盘气泡，否则 `kAutoHideTimerId`/`pending_callback_` 共享资源被覆盖会踩掉确认倒计时的自动粘贴，见 `Doc/Expe/hotword-processing-implementation-2026-07-28.md`。
- 提升权限运行的 VoiceStick.exe 会锁定链接产物且 `build_win.bat` 杀不掉仍报成功，判据是 exe 时间戳；`ctest` 不在裸 cmd PATH，用 VS BuildTools 全路径。
- ASR 离线评测/回放 ffmpeg 语料：Ogg 抽帧必须按段表（lacing），「一页一帧」会让腾讯报 4007 断连（表现为 SSL EOF 易误判为网络问题）；用 `asr_bench/wsproto.py::demux_ogg_packets`。评测入口 `run_asr_bench.py --provider all`，结论见 `Doc/Expe/asr-bench-lessons-2026-08-01.md`。
- 网关 P1 三件事（2026-09-24）：托盘设备子菜单的功能入口门控要写「设备类型×使用模式」——只判 is_xiaomi 曾让网关模式按键映射永远够不着（链路全通但 UI 缺口），已加 StickS3 设备入口 + `ShowGatewayKeymapDialog`（编全局 `[xiaomi.keys]`，与协调器下发同源）；网关软件路由键长按连发 `XiaomiGatewayKeyRepeater`（音量键同款 400/120 节拍、复用 kRepeatTimerId）；连发间隔滑块 `xiaomi_gateway_repeat_interval_ms`（30–300ms，THUMBTRACK 刷标签/ENDTRACK 才落盘），详见 `Doc/Expe/gateway-p1-keymap-ui-repeat-slider-2026-09-24.md`。
- 火山 nonstream 二遍会把第一遍正确的术语改错（Opus→Auk 稳定复现）；内联热词与 `boosting_table_id` 对二遍最终文本均无效（真实表 ID 实测），唯一兜底是 LLM 精修。评估热词效果必须分清看的是第一遍 partial 还是二遍 final。
- 热词「没识别到」先查三个运行时事实：`asr_provider`、热词构成、`refine_enabled`。含空格/`.` 的词（Claude Code、CLAUDE.md）进不了腾讯任何热词通道（词表/临时表均拒收），火山侧评分模型同样过滤，唯一兜底是开启 LLM 精修。评测/验收报告里「C++ 策略同向/已实现」这类实现状态断言要回源码核对（2026-08-01 bench 结论 5 与代码不符的先例）。热词改动后用 `run_hotword_acceptance.py`（桌面同款发送回归，基线+desktop 两组即可）验收，不要每次烧 bench 全矩阵；`--report-only` 可从部分结果续报。详见 `Doc/Expe/hotword-recognition-diagnosis-2026-08-11.md`。
- 火山首 partial 延迟 ≈ 音频全长，与 result_type/enable_nonstream/enable_ddc 无关（5 组消融完全相同），不要再消融这三个参数；腾讯发包节奏测量用 select 零超时（1ms 超时 recv 在 Windows 实际 10–15ms/帧，会严重污染总延迟）。
- Windows 上同一文件里同类操作可能**有的带超时封装、有的是裸 `co_await`**：BLE 订阅路径 state/audio 套了 `WriteCccdBestEffortAsync`（None 击穿缓存）+ `when_any(kSubscribeTimeout)`，而 **OTA 的 `ota_state` 订阅曾是裸 await ⇒ 固件 OTA 永远卡 0%**（固件侧新增的 `subscribe attr=… notify=… (audio=… state=… ota_state=…)` 一行可判定写是否到达设备：到了 ⇒ 卡的是 Windows 回调、通道其实可用）。改「少用路径」时先抄旁边成熟路径的封装。见 `Doc/Expe/ble-cccd-cache-subscription-not-delivered-2026-09-19.md` 追加节。
- **广播报告是 watcher 的观察，不是设备的实时状态**：Windows 广告 watcher 会送**延迟/复用的报告**（尤其扫描开着时），曾让「已配对设备广播 ⇒ 旧链路已死」的守卫误杀**正在 OTA 的活会话**（网关模式 OTA 每次 +30s / 16% 断链的根因）。拆会话前先确认它真死了：最近 1s 内有入站数据或有固件升级在跑 ⇒ 绝不拆（真重启的设备 1s 内发不出数据，僵尸恢复不受影响）。见 `Doc/Expe/ble-zombie-self-heal-2026-09-19.md` §五。
- **OTA `stalled` 且 `sent` 恒等于窗口值** ⇒ 流控互等死锁（app 在途窗口 < 固件回传间隔），不是无线问题；随机值才是链路抖动。app×固件流控参数是跨版本契约，改任一侧要在最旧服役固件上真机过 OTA。见 `Doc/Expe/ble-ota-flow-control-cross-version-deadlock-2026-09-26.md`。
- **网关模式设备多连接**（OS-HID + app 两条链路，`BT_NIMBLE_MAX_CONNECTIONS=3`），而 voice_ble 的 `s_connected`/`s_conn_handle`/`current_peer` 都是**单值**——任一链路断连就清掉，曾让侧键预览误显 `No target`；显示层要**落表兜底**（已选目标→当前对端→表内最近目标），别只依赖单值 current_peer。深修（按连接计数）未做。见 `Doc/Expe/gateway-p1-ota-session-2026-09-20.md`。
- **语音功能「准确率不好」先分层再动手**：DebugAudio 同字节回放腾讯实时 ASR 还原逐轮识别文本（与 text_len 对账校准）+ 帧比例 `frames×40ms/span` 恒 0.5~0.8=设备端尾帧丢弃（音频层问题，别改解析器/匹配），见 `Doc/Expe/targeted-edit-accuracy-layered-triage-2026-10-28.md`。
- **本地小模型换任务必须重跑 harness 选型**（qwen3 纠错 GO ≠ 对齐 GO，赢家 qwen2.5:1.5b）；LLM 兜底用候选约束式（枚举+复验+回退），重叠候选先在预筛层收敛，见 `Doc/Expe/local-llm-alignment-task-shape-lessons-2026-10-28.md`。
- **编码器按钮本身就是录音触发**（与主键同语义），长按会拉起语音识别——切换/菜单这类长按交互**别挂编码器**，放侧键（短按预览 → 3s 内再按轮流切换）。屏幕 135px 且 **LVGL 内嵌字体无 CJK**，UI 文案全英文；电量标签在电池壳下方 y≈20–38，顶部加行要避开（同行为佳、字号对齐）。
- **本机会整机冻结数小时**（实测日志时间戳跳变 3h18m），冻结期一切「停住/超时」观测不可信；定位「卡住」类问题先用日志时间戳排除冻结，再判断是否真停。另：多日日志用「时:分」筛行会命中历史天同刻行，须同时确认日期/行号。
- `device_info`/初始状态帧串曾超 BLE 通知 MTU 预算被截断——**两轮修复**：①（早期）把 device_info 从 258B 精简到 235B + 超预算告警；②（2026-09-20 真根因，commit `cc82fb18`）**订阅时 MTU 还没协商（`att_mtu=23`，预算仅 16B JSON），三个初始帧全被截断 ⇒ 对端活性证明超时 ⇒ 判僵尸 ⇒ 网关切换后目标机 14–26s 才恢复**；现改为「MTU≤23 时挂起帧串，`BLE_GAP_EVENT_MTU` 到了再推」（只晚 33–48ms，+1.2s 兜底定时器）。真机：恢复 14–26s → **2.5s**，截断告警归零。判据与通用规则见 §3.15 与 `Doc/Expe/ble-state-burst-mtu-truncation-2026-09-20.md`
- `VoiceStickUi` 接口有三处实现（`Win32App`、`core_tests.cc` 与 `integration_tests.cc` 的 FakeUi），加纯虚函数必须三处同改；设置对话框控件一律创建、未入 `layout_` 表的由 BuildControls 隐藏但 Load/Save 照常读写（整段隐藏不丢配置），区块前置 `separator()` 要挂同一可见性谓词。
- 首次 GitHub Release / fork 迁移发布全流程（坑：`gh release view` 无 Release 即炸、MSI 上传与网站部署竞态、`gh` 不在 Bash PATH、PowerShell 读 octet-stream 给字节数组、CI 固件与本地固件体积不同），见 `Doc/Expe/release-v236-first-github-release-2026-08-10.md`。
- macOS CoreBluetooth：`retrieveConnectedPeripherals`/`retrievePeripherals` 取回的外设可能是 disconnected 态，必须按 `peripheral.state` 分支 connect——对断开外设空发 discoverServices 无任何回调（静默卡死），判据是「恢复日志后 didDiscoverServices 静默」；另有「闭包注入读到的 config 快照陈旧致配对后 RC 永不连接」（判据：F5 tap installed 但零 `connected RC-` 日志）。CLT-only 机器 `swift test` 不可用（XCTest/swift-testing 均无），测试用 executable runner。详见 `Doc/Expe/xiaomi-remote-macos-port-p5-2026-09-02.md`。
- macOS/Windows 双端功能对齐状态速查（2026-09-03 大对齐后）：仍 Windows 独有 = 体感鼠标、流式精修（SSE）、热词挖掘/划词加词、火山表 ID（`boosting_table_id`/`correct_table_id`）、微信输入法模式、`battery_status_request` 心跳探针；其余（编码器/敲击/按设备覆盖/电量显示与监测/腾讯 ASR/LLM 精修翻译/本地化 `ui_language`）两端一致。引用「某端未实现」类文档标注前先 grep 两端源码复核。详见 `Doc/Expe/macos-windows-design-parity-port-2026-09-03.md`。
- macOS 本地 ad-hoc 打包：`.app` 启动即崩且 dyld 报 Sparkle.framework `different Team IDs`（尽管两端都是 adhoc）= `build-macos.sh` 曾给 ad-hoc 分支误加 `--options runtime`（hardened runtime 库校验拒绝无 Team ID 组合）；修复后 ad-hoc 分支不带 runtime 选项，已产出包可 `codesign --force --deep --sign -` 重签救回，见 `Doc/Expe/app-update-mechanism-and-fork-migration-2026-07-30.md` 追加节。
- macOS 注入类功能（CGEvent 粘贴/按键）验收必须用最终 `.app` 形态：裸二进制寄生终端的 TCC 辅助功能授权，注入「看起来正常」；独立 `.app` 以自身 bundle id 单独授权，未授权时 CGEvent 静默丢弃（识别正常唯独粘贴不进，极具迷惑性）。判据：文本到悬浮窗/剪贴板但输入框无内容 → 查 TCC.db 该 bundle id 有无 `kTCCServiceAccessibility`（本机该 service 在**系统级** `/Library/.../TCC.db`，用户级库无此 service）。签名变动（重打包/重签，cdhash 变化）会使已有授权失效需重勾选；**授权对运行中进程不生效，勾选后必须退出重开 app**（引导弹窗 `accessibilityAlertBody` 已写明）；调试期改 app 层代码不要急着重打包替换正在验收的 .app。`InputInjector` 已加 `AXIsProcessTrusted` 前置拦截 + 每次启动一次引导弹窗（Localization 三键中英双表）。详见 `Doc/Expe/macos-windows-design-parity-port-2026-09-03.md` §3。
- macOS 拦截「键盘/消费控制类」蓝牙 HID 按键做逐键自定义：纯用户态 `IOHIDDeviceOpen`+`kIOHIDOptionsTypeSeizeDevice` 被 `kIOReturnNotPermitted`（0xe00002c1）拒绝（app 内含 matching 回调抢占时机同样被拒，结论已加固），Karabiner 式独占不可行（其真实路线是内核/DriverKit 虚拟 HID 驱动）。spike 探针 `scripts/ref/hid_seize_probe.swift`，详见 `Doc/Expe/xiaomi-remote-macos-hid-seize-not-permitted-2026-09-03.md`。
- 智能热词回收池词挂错"原分类"（数学词全标语文）：逐出记录的是"当时所在分类"而非语义归属，回归目标已改为当前活跃分类（切换决策后执行）；日志 `evicted 'X' to make room for 'Y'` 连续密集 + 同语义域 = 批量划词进错分类连环逐出。单词语义判定不可依赖关键词表（领域术语覆盖不全）。跑 Windows 单测前先结束运行中的 VoiceStick.exe（时序断言偶发失败且失败点漂移）。详见 `Doc/Expe/smart-hotword-pool-reclaim-2026-09-26.md`。
- 小米遥控器 macOS 按键自定义（二期拦截层，2026-09-04 重构定稿）：**IOHID 观察驱动处置 + tap 只吞除原生事件**——处置（inject/suppress）挂 IOHID value 回调（variable 元素 usage 精确 + page==0x07 过滤 vendor 数据流），因 0xF1(back)/0x65(menu) 在 macOS 不产生 keyDown CGEvent，挂 tap 的旧「锚点+时序关联」架构对它们永远静默；音量键原生事件是 systemDefined（subtype=8，data1=(keyCode<<16)|0xa00 down/0xb00 up），非 keyDown。**「按键报告连 IOHID 层都收不到」先重配对**（蓝牙设置忽略设备 + 主页菜单长按重配对即恢复全键报告；判据：连系统音量 OSD 都不变）。TCC 权限结论须以 `open` 启动形态复核（终端直接执行 .app 二进制时 TCC 归终端身份），`log stream` 可见 `kTCCServiceListenEvent auth_value` 判定明细。详见 `Doc/Expe/xiaomi-remote-macos-hid-seize-not-permitted-2026-09-03.md` 追加节。
- **macOS 拦截键盘电源键（usage 0x66，2026-10-19 真机验收）**：原生事件是 systemDefined **双形态**——subtype 1 首事件（NX_SUBTYPE_POWER_KEY）+ aux-control subtype 8 的 NX_POWER_KEY(6) down/up 对（同音量 special-key 通道，不产生 keyDown）；单次按下多形态 ⇒ 吞除必须**非消耗窗口期**（一次性消费标记会漏吞后续形态，电源对话框照弹），down 入闩/up 出闩配对长按超窗。常量实证 Apple `ev_keymap.h`/`IOLLEvent.h`（CLT SDK 缺该头，用 phracker/MacOSX-SDKs dump 查证 + PowerKey 开源交叉验证）。网关路由对齐 Windows has_mapping 口径（native → passthrough，有映射 → software；系统电源语义不可合成 naturalSpec=nil）。详见 `Doc/Expe/macos-power-key-dual-form-system-defined-2026-10-19.md`。
- LL 键盘钩子吞掉的键在 Raw Input 里 MAKE/BREAK 双双不存在，钩子内也等不到本次 WM_INPUT（RIT 同步）；要设备归属证据只能放行取 BREAK 沿（hDevice），决策后置到 keyup——先吞后验/时序窗/信用制全被证伪，见 §3.13 与 `Doc/Expe/ll-hook-swallow-device-evidence-deadlock-2026-09-07.md`。
- Windows 本地 LLM 精修落地五坑（2026-09-09）：①**assert 里写数据准备调用**（解析/读文件/存在性）在 NDEBUG 下整式 `((void)0)` 吞掉、函数根本不执行——Release 假 FAIL + exit 0 假绿而 Debug 全绿（判据：FAIL 打印但 exit 0，或函数内探针零输出），数据准备必须显式 if+失败计数+abort，Release 首跑必读输出文本；②第三方子项目 `option(BUILD_SHARED_LIBS ON)` 经 CMakeCache 回灌把本项目未指定类型的 add_library 污染成 DLL（判据：LNK2019 大面积缺符号+产物冒 dll），顶部 FORCE OFF + 显式 STATIC 双保险；③ggml 在 Debug(/Od) 下慢 20~40 倍（700ms/token），性能验证必须 RelWithDebInfo 独立目录，性能断言 Debug 下 SKIP；llama.cpp b10868 附带 tokenize 负返回=所需长度、sampler idx 传 -1、LU8 需 /Zc:char8_t- 三坑；④Git Bash 调 cmd 构建：`cmd //c` + 8.3 短路径 + VS cmake 全路径 + 先验 VCVARS_OK 再验产物时间戳，链接 LNK1104=运行中 exe 锁文件先杀进程；⑤多文件改动提交前必须 `git diff --stat` 全量审计+新键两侧 grep 对数（本次 localization.cc 表条目落盘丢失致 kStringCount 越界 UB）。详见 `Doc/Expe/windows-local-llm-refine-build-test-traps-2026-09-09.md`。
- 方案 A 真机首验两缺陷（2026-09-11）：①「auto_switch 切默认录音设备 + 本机麦直供虚拟麦」架构里采集器**必须钉住切换前端点**（`SetPreferredEndpointId`），事后按默认设备解析会采到自己渲染的虚拟麦回环（判据：`auto_switch end` 之后才 `capturing from default microphone` 且 WeType 音量条零动）；②**协调器测试喂带 hardware 的 device_info 事件 = 触发 SavePairedDeviceInfo 落盘真实 config.toml**——未知设备未找到分支曾把测试 Defaults 整份覆盖用户配置（凭据尽失+配对地址清零致设备永远"正在连接中"，判据：启动日志缺 `Queueing paired device connect`），需要小米身份的在测试 config seed paired_devices 条目替代喂事件；全单测前后 md5 config.toml 是防回归的硬验证。详见 `Doc/Expe/wechat-click-toggle-acceptance-defects-2026-09-11.md`。（当日修订：①的绕行架构整体废弃，钉扎链已删，见下一条。）
- 方案 A 最终修订（2026-09-11/12）：小米 click/hold 会话**直连默认麦克风**——本端零采集/零 auto_switch/零 CABLE 渲染；**WeType 语音热键只能启动/重启会话，keyup/ESC 无收尾作用，面板唯一关闭路径=鼠标点击 detach**——启动击按住流限时 2.5s 自动松开（**持续 repeats 会让用户任何关面板尝试被下一个 keydown 立即重新弹开**——「浮窗点关又弹出」）；停止击（方案 B）=SendUp+两次左键点击（1.5s/3s，detach 链约 1.8s 需补一次）；文字提交靠「松开时语音仍活跃」→**说完即点停止**；「新按住提交」虽可无条件提交但会重开无 composition 的空会话、浮窗残留只能手动关，故弃用。旧管道「keyup 后拆除」曾永久卡死 WeType TSF 宿主（判据：两进程诊断日志同时停笔、无 `terminated composition`/无 `abort reason=`；TSF 宿主 pid=焦点应用进程，卡死只影响该应用，换记事本可隔离验证）。给第三方语音输入法供音优先直接采真实设备（物理同构），CABLE 绕行只在音频源头非 Windows 设备（BLE 流）时必要。详见 `Doc/Expe/wetype-finalize-wedge-cable-teardown-2026-09-11.md`。
- 重启后已配对小米遥控器永久卡「正在连接」（2026-09-14，66796df3）：开机自启直连失败（重启后蓝牙栈未就绪，`polls=40 status=disconnected`+`max_pdu_size=23` 全程死链，cached 发现假成功，CCCD 订阅 2.5s 超时）后**零重试**——扫描路径救不了（小米被系统 HID 连上即停广播），主动重连队列唯一入队口在广播分支。修复=fail lambda 统一经 `BleProtocol::PlanReconnectAfterConnectFailure` 纯函数决策入队心跳兜底直连（取消/忘记拦截，5s 退避）。判连接健康先看 max_pdu_size 协商没协商（23=死链 247=活链）；重连机制审计要覆盖失败路径而非只覆盖断连路径。重启场景真机验收待下次重启（预期 `proactive reconnect queued`→`proactive reconnect`→`connected` 日志序列）。详见 `Doc/Expe/ble-startup-connect-failure-permanent-stuck-2026-09-14.md`。
- 按键映射「录入」完全无反应：日志只有 `ShortcutCapture: started`、没有 `first keyboard event` = 按键根本没到系统层，**不是捕获代码缺陷**（机制层已 spike + 真机注入双重证无罪，勿再怀疑钩子/链序/模态循环）。两种原因：①前台是提权窗口被 UIPI 隔离（点普通窗口重试）；②按的是 RC003 批次返回键（WUDF 丢弃，系统零事件，只能改用手动输入绑定）。3 秒零事件提示已双因覆盖并落日志（0f9c4fbb），详见 `Doc/Plan/xiaomi-keymap-hotkey-capture-issue.md` §0.1。
- 小米网关「语音键正常、其他按键全死」先查 HID 侧不要查音频：语音键走 ATVV Control 帧、其他键走 HOGP HID Report，两条独立通道互相掩盖。四处根因（只认 1/7 个带 notify 的 Report 特征、CCCD 靠「特征值+1」猜被拒、HOGP 只发第一条 slave 链路、**Windows 无 OS 级配对节点**）见 §1.10 与 `Doc/Expe/xiaomi-gateway-voice-key-and-hid-passthrough-2026-09-18.md`；判据：`BTHPORT` 有密钥而 `Enum\BTHLE` 无节点 = 缺系统配对（app 配对时已会自动补，见 §1.10）。
- 固件里给 StreamBuffer/Queue 之类 FreeRTOS 对象配大缓冲，必须用 `...WithCaps(..., MALLOC_CAP_SPIRAM)`：默认 `pvPortMalloc` 被 IDF 限死在内部 RAM，`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 管不着它（见 §1.6）。
- 设备重启后「app 显示已连接但语音静默失效」：判据是 `state subscribe status=Success` 后长时间零入站 notify（订阅假成功、设备侧 `state_sub=0`）。**真根因是 Windows 缓存 CCCD 值导致这次写被本地短路**（`Success` 只花十几毫秒；设备串口 `send_state_json gated: state_sub=0` 是决定性判据），修复=订阅前先写 `None` 再写 `Notify`；配套连接期活性证明 + 僵尸后按地址主动直连 + 有界自愈梯度；**自愈路径绝不可 unpair**（会删 `Enum\BTHLE` 节点弄死 HOGP 按键直通，且 `PairAsync` 在设备已连上时必失败 status=19），见 §3.14、`Doc/Expe/ble-cccd-cache-subscription-not-delivered-2026-09-19.md` 与 `Doc/Expe/ble-zombie-self-heal-2026-09-19.md`。
- **本机 macOS 桌面端构建两个前缀**：`https_proxy=http://127.0.0.1:5782 http_proxy=http://127.0.0.1:5782`（GitHub 依赖直连不通）+ `VOICESTICK_ARCHS=arm64`（CLT macOS 27 的 `libswiftCompatibility56/Packs.a` 无 x86_64 slice，x86_64 链接必死，默认 universal 仅发布机构建）；`swift build` 成功但脚本取不到产物＝新工具链产物在 `.build-<arch>/out/Products/<Config>/`，旧 `<triple>/<config>` 布局已废，取产物路径必须双布局探测；「单架构编译过、另一架构报 cannot find type」先查是否边构建边改文件的竞态（文件 mtime vs 编译计划生成时刻），别先怀疑代码。详见 `Doc/Expe/macos-clt27-build-chain-traps-2026-09-22.md`。
- **macOS 无 Apple Developer 固定 TCC 身份（自签证书）**：`build-macos.sh` 已内置 Developer ID → 自签证书（CN `"VoiceStick Local Code Signing"`，pem 在 `~/.voicestick-sign/`）→ ad-hoc 三级签名，蓝牙/输入监控/辅助功能授权一次跨编译保持（2026-09-22 真机验证通过）。排障链：`errSecInternalComponent`＝私钥 partition list 未授权 codesign（先删旧证书项再 `-T /usr/bin/codesign` 重导，set-key-partition-list 需钥匙串密码不可行）；重建证书只加 EKU=codeSigning/KU=digitalSignature，**勿加 Basic Constraints**（加了被 find-identity 判 invalid）；新版 macOS `find-identity` 不列自签身份（0 valid 属正常），探测用 `find-certificate`/`find-key`；空密码 p12 被 `security import` 拒（MAC verification failed）；~~自签只认登录钥匙串~~（**2026-10-02 修正**：登录钥匙串在无人值守下 codesign 首访私钥必弹 SecurityAgent ACL 授权且 `-A` 也拦、set-key-partition-list 要用户密码——死路；正确配方＝自建钥匙串（密码已知可非交互 set-key-partition-list）+ 签名时**显式 `--keychain`**，且删除登录钥匙串同 CN 残留防误命中挂死；工程化 env `VOICESTICK_CODESIGN_KEYCHAIN`，判据＝codesign 0 CPU 挂起 + SecurityAgent 在场）。详见 `Doc/Expe/xiaomi-remote-macos-hid-seize-not-permitted-2026-09-03.md` 追加节（2026-09-22 与 2026-10-02 两节）。
- **MSI 全新安装启动即报「找不到 sherpa-onnx-c-api.dll」（2026-09-27）**：v2.4.0 起所有 MSI 都没打包本机 ASR 运行时依赖（`sherpa-onnx-c-api.dll` + 二级依赖 `onnxruntime.dll`）——打包清单手工维护，三道关口（wxs 组件/bat 检查/发布门禁）都只认固定文件表；老机器靠旧目录散落 DLL 残留掩盖（MSI 卸载只删组件登记文件）。修复=补两组件 + `verify_msi_contents.ps1` 构建后枚举 MSI File 表做内容门禁（判据：老机器正常、全新安装必现缺文件 ⇒ 先怀疑历史产物同缺被环境掩盖）；另 signtool `0x80093102` 随机命中文件 = Defender 实时扫描钩 SignerSign 的瞬态竞态，签名必须带重试。详见 `Doc/Expe/msi-missing-sherpa-dll-defender-sign-flake-2026-09-27.md`。

- **仅固件轮发布后静态网页三层坑（2026-09-27）**：①deploy-website.yml 不自动跑，Pages/COS 网页停在旧版，且 appcast 依赖 MSI 资产——补网页前必须先补传 MSI；②COS 整站构建必须 PowerShell 跑 `npm run build -- --base=/`（vite.config 默认 base=/VoiceStickPlus/ 为 Pages 设计，裸构建产出全资源 404 白屏；MSYS 下 `/` 被转成 Git 安装路径）；③`website/public/firmware/latest/` 残留旧 bin 会被打进 dist，`publish_cos.py firmware` 只覆盖 manifest 不清理——整站上传后必须显式删 `latest/` 旧版本 bin。判据：资源 URL 带 `/VoiceStickPlus/` 前缀＝base 错误；页面正常但下载指旧版＝旧 bundle（版本号经 `VERSION?raw` 构建时内联）；验证 index.html 引用必须 grep `[^"]*assets/...` 全路径（`assets/...` 模式截前缀漏检）。完整配方与终验六点见 `Doc/Expe/cos-website-fullsite-sync-traps-2026-09-27.md`。

- **JS 模板写文件的转义陷阱家族（2026-10-09）**：反引号关模板、反斜杠+引号剥一层、换行转义变真行、插入块缺尾换行粘邻行——判据=Expected 型 JS 报错、C2001、1+1 异常 diff、RC=0 空转；修法=chr 圣经+write 先行+双门前置；生成代码两轮调不通即整段人写。详见 Doc/Expe/js-template-escape-trap-family-2026-10-09.md。
- **macOS「配置保存后重启自定义全丢」/「网关按键全无作用」（2026-10-12 四断链）**：判据=序列化文本回读丢 `[output].target`（`AppConfig.parse` 静默回落 `loadLegacy` 不认 `[表]` 段；根因 `tomlNumber` 整数形态 Double `3`/`80` 撞 TOMLKit 严格 `.float` 解码）+ 连接日志整批 `gateway_keymap_set ... skipped` 且此后该 label 零成功（didConnect 早于控制特征就绪、无补推，真机 182/182）+ StickS3 子菜单无「按键映射…」（网关入口只挂在 RC 条目分支）。修复=读侧 `LenientDouble` + 写侧规范 float 双保险、`onControlChannelReady` 就绪补推、根 `[buttons]` 全局表与网关入口，见 `Doc/Expe/mac-gateway-keymap-restore-2026-10-12.md`。
- **改 Windows core 纯逻辑但本机（macOS）无法跑 build_win.bat**：`pcm_postprocessor.cc`/`ima_adpcm_decoder.cc` 等无 Win32 依赖的 .cc 可直接 `clang++ -std=c++20 -fsyntax-only` 语法检查，并本地链接个小 main 与 Python 镜像 golden 对拍（本次 31104 样本 bit 级一致，检出力等同 ctest 对拍 2）。clang/MSVC 差异边界预存：`xiaomi_atvv_session.h` 嵌套 `Options = {}` 默认实参 clang 严格拒绝（MSVC 接受，勿误判改坏）；`localtime_s` MSVC 专属；initializer_list 喂 span 要显式 vector。另：**方案里的数值测试期望值先用常量对算一遍**（本次方案写「-40dBFS 拉起至 -6dBFS」，MAX_GAIN=+20dB 数学上只能到 ≈-20dBFS，照抄会把三端断言全写错）；DSP 链「分帧流式 == 整段一次」断言必红（平滑按 process 调用粒度作用，正确姿势=reset 后流式 vs 全新实例流式）。详见 `Doc/Expe/xiaomi-direct-desktop-hpf-agc-lessons-2026-10-13.md`。
- **macOS 玻璃材质「不通透/发虚/不像控件」三分流（2026-10-18）**：不通透=材质错（VEV 全磨砂无背景自适应，要用 NSGlassEffectView）；发虚=`_subvariant`/`_scrimState` KVC 反噬 backdrop scale 0.5→0.25（私有属性多为渲染结果非开关，别写）；不像宣传图控件=`style` 没切 `.clear`（默认 `.regular` 是菜单磨砂性格）。锁屏下玻璃截图全黑（backdrop 采样被门控），评估必须解锁后做。详见 §3.16 与 `Doc/Expe/macos-overlay-liquid-glass-clear-style-2026-10-18.md`。
- **本地精修/ASR 选型先看形态再看模型（2026-10-28）**：判据=整句重写后 CER 不降反升（小模型改写正确文本、代词翻转）⇒ 形态错，换 editform 编辑指令+守卫；本地 ASR 公开榜排名无效（whisper 小档真机音频 CER≥16%），认 SenseVoice int8（40ms/条）。数据与复现：`Doc/Test/local-fullstack-eval-2026-10-28.md`、`scripts/local_model_eval/`。
- **资源持有类对象绝不进 weak + 生产构造测试盲区（2026-10-29）**：macOS 本地 ASR 上线即卡 listening——引擎只被 ctx weak 持有，start 返回即释放，sendOggOpusChunk 守卫静默丢音频；状态机单测全走 engineOverride 注入零覆盖该路径。判据=回放 DebugAudio 会话（Tools/AsrReplayCli）零回调、日志零记录。另：git 走代理被断时用 SwiftPM 全局缓存镜像 + GIT_CONFIG_COUNT 注入 insteadOf 离线构建（mirror 目录带 .git、base 不带）。详见 `Doc/Expe/local-llm-alignment-task-shape-lessons-2026-10-28.md` 追加二。
- **语音输入 targeted 替换「命中却零变化」（2026-10-29）**：AX 选区/光标写入在 Chromium 系目标经 renderer 异步生效，写后立即读回必拿旧值 → 验证式注入误判「读回不符」放弃；修=读回/终验小步轮询。律：**平台写成功 ≠ 已落地**，带验证的注入必须轮询确认；验收必须覆盖 Electron/浏览器目标。判据：`voice_targeted action=...` 后零日志=执行环节静默失败（Windows <950abd4 旧二进制同样适用，新版有 readback retry/mismatch/result=ok）。详见 `Doc/Expe/targeted-replace-chromium-ax-async-write-2026-10-29.md`。
- **发布轨道与 CHANGELOG 对账（2026-11-04）**：main 分支 + Mac 直接 gh 建 Release（预签名轨道废弃）；Windows 长无信号 ≠ 失败（6h20m 停滞仍完成），绝不代做对方职责；build-macos.sh 原地盖源 Info.plist 版本戳（构建后 checkout 恢复）。CHANGELOG 归段唯一标准=`git tag --contains` 最早 tag；条目定位用核心文件首笔历史（`--diff-filter=A`），message grep 不可靠；「入库版本」≠「分发版本」按分发归段；发布时 Unreleased 随手毕业 + tag/段列表 diff 对账（本次挖出：两流浪 Unreleased、v2.4.10 段错位、v2.4.0~2.4.6 整线缺段、v2.3.8 伪段）。详见 `Doc/Expe/release-250-dual-machine-direct-gh-2026-11-04.md` 与 `Doc/Expe/changelog-structure-reconciliation-2026-11-04.md`。
- **Windows 测试自身两个坑（2026-12-17，Hy-ASR 验证抓出）**：①**比对落盘文本的断言写死 LF 必红**——`WriteTo` 文本模式落盘转 `\r\n`、`ReadTextFileForTest` binary 读保留 CRLF，判据=「值断言绿 + 文本断言红 + 残留临时文件字节是 \r\n」（不是产品缺陷，修=断言前归一化行尾，勿改落盘行为），macOS 2500/2500 全绿仍漏掉此红；②**`integration_tests` 无参 `AppConfig::Load()` 会迁移回写真实用户 config**（把旧配置改写成新默认值），修=复制临时副本再 Load，跑测试前后 md5/mtime 比对 config.toml 是硬验证（产品级 `Save()` 路径注入缝仍欠）。详见 `Doc/Expe/windows-test-assertion-lf-vs-crlf-2026-12-17.md` 与 `Doc/Expe/wechat-click-toggle-acceptance-defects-2026-09-11.md` 追加节。
- **ToDesk 远控里语音识别有记录但目标框没字**：剪贴板异步同步没完成（0s Cmd+V 粘到旧剪贴板，原 0.2s 还原还会盖回旧内容），不是按键被过滤。远控窗口前台 settle 0.5s 再 Cmd+V、1.0s 再还原；ToDesk Mac→Win 是 Command→Ctrl（Control→Win，别改 Ctrl+V）。见 `Doc/Expe/todesk-remote-clipboard-async-paste-2026-12-23.md`；语音删除/替换续修：AX 读不到 → 双向剪贴板探针取字段+文末光标（Cmd+A/C→读→Cmd+End），删除照常、targeted 整字段重写；flags-only 组合键 ToDesk 不认（sendKeyCombo 补真实 modifier 键事件）。
