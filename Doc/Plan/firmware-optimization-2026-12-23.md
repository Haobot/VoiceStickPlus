# 固件性能/可维护性优化（2026-12-23）

> 状态：**第一至第六批已实施并验证通过**（`idf.py build` + 9 个 host 单测目标）；
> 2026-12-23 追加真机 -O2 vs -Og 初测（§2.9，N=5）。
> 结论：VoiceStickPlus 固件已是 100% ESP-IDF 原生，**没有 Arduino 代码**，不存在“全量迁移 IDF”待办；
> 本轮做的是框架之外的工程优化（见 `Doc/Plan` 体系）。
> 注：同日稍晚按用户要求移除了网关目标切换器（见 `Doc/Plan/xiaomi-gateway-p1-switcher.md` §0）；文中提及的侧键切换器相关状态/分支已不存在。

## 1. 基线（改动前）与结果

数据来自 `idf.py size --format json`，同一工作区 `e5a678f0` + 本轮未提交改动，ESP-IDF 5.5.1 / esp32s3。

| 指标 | 改动前（-Og） | 切 -O2 后 | 抽 app_logic 后 | 再抽 app_settings 后 | 相对改动前 |
|---|---:|---:|---:|---:|---:|
| total_size | 1,897,761 | 1,889,387 | 1,889,619 | **1,889,683** | −8,078 (−0.43%) |
| flash_code | 1,313,950 | 1,315,908 | 1,316,140 | **1,316,188** | +2,238 (+0.17%) |
| flash_rodata | 417,184 | 412,256 | 412,256 | **412,272** | −4,912 (−1.18%) |
| used_diram | 182,875 (53.51%) | 177,463 | 177,463 | **177,463 (51.93%)** | −5,412 (−2.96%) |

- 应用分区 3 MB（0x300000），当前 bin 1,889,683 B，余量 ~40%；不是「-O2 会撑爆」的局面。
- **-O2 的运行时收益本次未测**：没有可用的端到端/CPU 基线，不把静态体积当「性能提升」写。
- 第三批 gateway 拆分后：total 1,890,247、flash_code 1,316,720、flash_rodata 412,304、
  used_diram 177,455（51.92%）。
- 第四批 control 拆分后：total 1,889,891、flash_code 1,316,364、flash_rodata 412,304、
  used_diram 177,447（51.92%）。
- 体积门限见 `firmware/size-budget.json`（total_size ≤ 2,200,000、flash_code ≤ 1,600,000、
  flash_rodata ≤ 500,000、used_diram ≤ 205,056、used_diram_ratio ≤ 0.60）。

## 2. 已实施的改动

### 2.1 热路径逐帧日志降级

`firmware/components/voice_ble/voice_ble.c` 的 `voice_ble_send_audio()` 原先每发一帧（40 ms 一帧，
即 25 次/秒）都打一条 `ESP_LOGI("tx seq=…")`，并调用 `esp_get_free_internal_heap_size()`。
改为 `ESP_LOGD`；默认 `CONFIG_LOG_MAXIMUM_LEVEL=INFO` 时该日志**编译期删掉（零开销）**，
需要抓帧级 trace 时在 menuconfig 把 maximum log level 调到 DEBUG 即可恢复。

### 2.2 Release 编译档 -Og → -O2

`firmware/sdkconfig` 与 `firmware/sdkconfig.defaults`：`CONFIG_COMPILER_OPTIMIZATION_DEBUG=y` →
`CONFIG_COMPILER_OPTIMIZATION_PERF=y`（-O2，保留断言）。`sdkconfig` 由 idf.py 重新生成时顺带
收敛了选择依赖（`CONFIG_OPTIMIZATION_LEVEL_DEBUG` 等三条、`CONFIG_FREERTOS_TASK_FUNCTION_WRAPPER`）。
开发要回 -Og 时改回 `CONFIG_COMPILER_OPTIMIZATION_DEBUG=y` 并重跑 `idf.py reconfigure`。

### 2.3 CI 体积门禁

- `scripts/firmware_size_guard.py`：读 `idf.py size --format json` 与 `firmware/size-budget.json`，
  任一指标超限 exit 1；对应单测 `scripts/test_firmware_size_guard.py`（7 例）。
- `.github/workflows/ci.yml` 的 firmware job 在 `idf.py build` 后串接：
  `idf.py size --format json --output-file build/size.json && python3 ../scripts/firmware_size_guard.py --size build/size.json`。
- script-tests job 增加 `python3 scripts/test_firmware_size_guard.py`。

### 2.4 `main.c` 可维护性第一步：`app_logic` 组件

新增 `firmware/components/app_logic/`（CMake 组件，零 ESP-IDF 依赖）：

- 迁移 4 个枚举：`app_input_source_t` / `primary_owner_t` / `app_ui_state_t` / `app_event_type_t`；
- 迁移 5 个纯函数：`app_ui_state_name`、`app_event_is_critical`、`is_local_primary_source`、
  `primary_owner_from_source`、`encoder_led_rgb_from_name`（补 NULL 防御）；
- host 回归 `test/test_app_logic.c`（UI 名、关键事件恰好 14 个、输入源归属、LED 色名与未知输入）；
- `firmware/components/gateway/test/run_tests.py` 追加第 9 个目标 `app_logic`。
- `main.c` 4,204 → 4,051 行（-153），并且首次让 main 侧的「关键事件白名单」等判定拥有 host 回归。

### 2.5 第二批：NVS 设置域 → `app_settings` 组件

- 新增 `firmware/components/app_settings/`：`g_app_settings` 结构（`tap_enabled` / `usb_auto_off` /
  `encoder_led_rgb` / `encoder_recording_gate`，默认值与原 static 初值一致）+ 8 个 NVS load/save
  函数。namespace `voicestick` 及 key（`pickup_thr` / `usb_auto_off` / `tap_en` / `tap_lvl2` / `tap_lvl` /
  `enc_led` / `enc_rec_gate`）逐字保持，旧 `tap_lvl` 迁移逻辑也保留。
- `main.c` 删除 239 行 settings block、4 个 static 状态定义、8 个前置声明；调用方改为
  `g_app_settings.*` 字段 + `app_settings_*` 函数。**main.c 4,051 → 3,794 行（累计 4,204 → 3,794，-410）**。
- 数值收敛移入 `app_logic` 并加 host 断言：`app_clamp_i32`、`app_clamp_or_default_i32`、
  `app_tap_sensitivity_from_legacy`（0/1/2 → 2/5/9，越界回退 5）。`app_settings` 本身依赖 NVS，
  host 单测不覆盖（其纯逻辑已由 app_logic 的 9 个目标覆盖）。

### 2.6 第三批：网关接线域 → `app_gateway` 组件

- 新增 `firmware/components/app_gateway/`：把 main.c 的 459 行网关接线域原样搬出——按键路由 NVS 持久化、
  keymap 回执分片、`gateway_on_key`/ATVV/HID 回调、侧键切换器、`gateway_apply_mode` 等。
- 5 个跨域状态（`s_xiaomi_voice_pressed` / `s_xiaomi_stop_pending` / `s_xiaomi_stop_delay_timer` /
  `s_side_switch_preview` / `s_side_switch_preview_ms`）由 `app_gateway.h` extern 过渡期共享；
  `queue_app_event` / `queue_primary_down_event` / `queue_primary_up_event` 三个队列入口改为非 static。
- **main.c 3,794 → 3,314 行（累计 4,204 → 3,314，-890 / 21.2%）**。
- 本批不改逻辑（搬移 verbatim），只做链接性与头文件接线。

### 2.7 第四批：`control_rx` 执行域 → `app_control` 组件

- 新增 `firmware/components/app_control/`：搬出 `execute_control_cmd`（315 行 switch，所有 CONTROL_CMD_* 分支）
  与 `ble_control_cb`（JSON 解析→执行）。
- 5 个共享状态（`s_show_imu_debug` / `s_gw_keymap_report_pending` / `s_home_icon_end_crc` /
  `s_home_icon_end_pending` / `s_home_icon_reset_pending`）由 app_control.h extern；
  `apply_interaction_mode` / `note_activity` / `queue_ui_state_event` / `restart_poweroff_timer` /
  `set_air_mouse_enabled` / `set_tap_polling_enabled` 六函数改外部链接供 control 域调用；
  `interaction_mode_t` 移入 app_logic.h。
- **main.c 3,314 → 2,971 行（累计 4,204 → 2,971，-1,233 / 29.3%）**。

### 2.8 文档清理

- `Doc/Agent/firmware-architecture.md`：组件计数 7 → 10，补上被漏掉的 gateway / voice_net，并加入 app_logic；
  顺带修掉 `Doc/Agent/build-and-test.md` 的「固件没有自动化单元测试」旧话。
- 已确认仓库没有 Arduino 源码：.ino=0、Arduino.h=0、arduino-esp32 无依赖。`ArduFlux.json` 是
  历史 Arduino 工具残留（未接构建），`scripts/ref/arduino-cli.py` 仅设计参考。

### 2.9 真机 -O2 vs -Og 初测（VS-53A8，2026-12-23）

- 同一源码只改 `CONFIG_COMPILER_OPTIMIZATION_PERF=y` ↔ `DEBUG=y`：-O2 bin `0x1cd730`
  (1,890,096B)，-Og bin `0x1cf960` (1,898,848B)，差 8,752B。两版各刷一次，USB serial 复位采样
  N=5：`voice_ble: advertising as VS-53A8` 的设备毫秒时间戳 = boot→广播；另做 5 次
  `remote_button_down` 1.0s→up 的 BLE 会话，取 `audio_pipeline: latency` 行。N=5、非盲测，
  未测 CPU/功耗，也不足以给 P95。
- 结果（中位数；括号为 min–max）:

| 指标 | -O2 | -Og | Δ 中位数 |
|---|---:|---:|---:|
| boot→广播 (ms) | 996 (992–1004) | 1029 (1026–1037) | −33 ms (−3.2%) |
| init_i2s (µs) | 1164 (1127–1210) | 1387 (1372–1424) | −223 µs (−16.1%) |
| init_codec (µs) | 28444 (28376–28540) | 30533 (29212–31541) | −2089 µs (−6.8%) |
| init_opus (µs) | 854 (748–879) | 854 (812–1718) | 0（-Og 有离群值） |
| first frame enqueued (µs) | 67418 (62932–68460) | 67885 (63863–71688) | −467 µs (−0.7%) |

- 结论：-O2 的 boot/初始化方向一致地更快，但 N=5 的差异只能算**初测方向证据**，不是
  「显著提速」或 P95 结论；首帧 enqueued 差异很小且波动大。A/B 后已还原 -O2 配置并回刷设备。
- 仍未测：CPU 占用、功耗、P50/P95 大样本；「松键→浮窗/粘贴」端到端延迟。
- 已加可重复采集工具 `scripts/e2e_test/firmware_latency_bench.py`（`--self-test` 过）；用它复测 app_ota 构建
  N=10：boot→广播 p50 998 / p95 1006 ms，init_codec p50 28908 / p95 29702 µs，
  first_frame p50 68447 / p95 69265 µs。结果与采集方法见 latency-baseline 文档。
- 同日给 `firmware_latency_bench.py` 加 host 端 `remote_button_down` → 首个 audio_tx 通知延迟（10 条）：
  首条冷 309.2ms，其余 85.8–117.8ms（p50 94.5ms）——首次包含冷启动，不应把 p95 309.2 当稳态。


### 2.10 第五批：OTA 回调域 → `app_ota` 组件

- 新增 `firmware/components/app_ota/`：把 main.c 的 `ble_ota_cb` / `wifi_ota_cb` / `wifi_ota_park_query` /
  `on_ble_state_subscribed` 搬出，改名 `app_ota_ble_callback` / `app_ota_wifi_callback` 并保留后两者公开名。
- 过渡期共享：`s_recording` / `s_ota_updating` 改 extern（main.c 定义）；`queue_app_event_with_ota`
  去掉 static 并加 `app_ota.h` 声明；main 的 CMake REQUIRES 增 `app_ota`。
- **main.c 2,971 → 2,918 行（−53；累计 4,204 → 2,918，−1,286 / 30.6%）**。
- 验证：`idf.py build` OK（bin 0x1cd700），9 个 host 目标、size guard、release_guard 全过。
- 真机 WiFi COS OTA smoke（app_ota 拆分后）：1,304,016B → 70.4s/18kB/s → `success` →
  重启 `Loaded app from partition at offset 0x310000` / App 2.6.0（`app_ota_wifi_callback`→app_event 链路通）。
  之后已 USB 回刷 app_ota 版并 `wifi_clear` 清测试凭据。
- 第五批补：A6 rollback 签到也归 `app_ota`（`app_ota_schedule_rollback_signoff()`；移出
  `ROLLBACK_SIGNOFF_DELAY_MS` / timer cb / 创建启动块）。**main.c 2,918 → 2,870 行（−48；累计
  4,204 → 2,870，−1,334 / 31.7%）**，bin 0x1cd710。真机烧入后日志：`rollback signoff scheduled
  in 15000 ms`（1677ms）→ `rollback signoff after 15000 ms stable uptime (A6)`（16678ms）。


### 2.11 第六批：显示/电源空闲定时器域 → `app_power` 组件

- 新增 `firmware/components/app_power/`：搬出 `restart_display_dim_timer` / `restart_display_off_timer` /
  `restart_poweroff_timer`、display dim/off/poweroff/host_response/double_click/disc_poweroff 定时器
  callbacks 与 `init_*`（display_dim、display_off、poweroff、disc_poweroff、host_response、
  double_click、battery_refresh）及 `start/cancel_disc_poweroff_timer`。
- 过渡期：14 个状态（`s_display_dimmed` / `s_screen_off` / 6 个 timer handle / double-click 等）
  改 extern 仍定义于 main.c；6 个 main helper（`display_keep_awake` / `poweroff_allowed_now` /
  `is_external_powered` / `power_log_refresh_mode` / `enter_s2_pm_save` / `set_pickup_polling_enabled`）
  改非 static + `app_power.h` 声明；时间宏复制到 app_power.c。
- **main.c 2,870 → 2,608 行（−262；累计 4,204 → 2,608，−1,596 / 38.0%）**；组件 14 → 15；bin 0x1cd6e0。
- 验证：build OK、9 host 通过、firmware_size_guard PASS、release_guard 通过；真机 flash 后
  `rollback signoff scheduled in 15000 ms` (1710ms) → `rollback signoff after 15000 ms` (16710ms)。
  USB 供电下 display_keep_awake 会让 dim 不触发，故本次未把无 USB 的 S1/S2 当验证项。
- 第六批补：把 `is_external_powered` / `display_keep_awake` / `power_log_refresh_mode` /
  `poweroff_allowed_now` 也移入 app_power；再外露 7 个状态（battery/usb/power log ring 等）和
  `sensor_poll_kick`；**main.c 2,608 → 2,545 行（−63；累计 4,204 → 2,545，−1,659 / 39.5%）**，
  bin 0x1cd700。验证：build、9 host、size guard、release_guard 全过；真机 flash 后
  latency bench 1 个 boot+audio session 正常（init 68566µs first frame / 322.9ms host cold）。
- 第六批再补：`enter_power_off`（116 行，deep sleep 收尾+唤醒源保护）也移入 app_power；
  `primary_button_held` / `release_recording_pm_locks` 改 extern 并加原型；补 bmi270/stick_s3_board/
  esp_sleep/gpio/rtc_io include + REQUIRES。**main.c 2,545 → 2,428 行（−117；累计 4,204 → 2,428，
  −1,776 / 42.2%）**，bin 0x1cd620。验证：build、9 host、size guard、release_guard 全过；真机
  flash 后 latency bench 1 个 boot+audio session：boot→广播 1004ms，first frame 67566µs，host 96.6ms。
- 第六批再补 2：`note_activity`（29 行）也移入 app_power；`exit_s2_pm_save` / `cancel_idle_slow_interval`
  改 extern。**main.c 2,428 → 2,399 行（−29；累计 4,204 → 2,399，−1,805 / 42.9%）**，bin 0x1cd640。
  验证：build、9 host、size guard（复跑）、release_guard 全过；真机 smoke boot 997ms / first 63030µs / host 115.0ms。
- 第六批再补 3：`set_pickup_polling_enabled` 也移入 app_power，`s_pickup_poll_timer` 改 extern，
  复制 PICKUP_POLL_INTERVAL_US；**main.c 2,399 → 2,382 行（−17；累计 4,204 → 2,382，−43.3%）**，
  bin 0x1cd640。build、9 host、size guard、release_guard 全过（本轮未再烧真机）。
- 第六批再补 4：把整个 S2 PM 配置/切换块（`s_pm_save_active`、apply_pm_config_perf/save、
  `set_poll_timer_period`、`enter_s2_pm_save`、`exit_s2_pm_save`）移入 app_power；外露 encoder/imu
  poll timer 与 s_pm_save_active，复制 S2 周期宏 + 加 esp_pm include/REQUIRES。
  **main.c 2,382 → 2,299 行（−83；累计 4,204 → 2,299，−45.3%）**，bin 0x1cd660。build、
  9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 5：PM lock 生命周期（`init_power_management` / `acquire_recording_pm_locks` /
  `release_recording_pm_locks` / `acquire_ota_pm_locks` / `release_ota_pm_locks`）及 4 个锁状态
  （cpu/no-light-sleep lock、recording/ota locked）移入 app_power。**main.c 2,299 → 2,215 行
  （−84；累计 4,204 → 2,215，−47.3%）**，bin 0x1cd630。build、9 host、size guard、
  release_guard 全过（本轮未烧真机）。
- 第六批再补 6：`stop_host_response_timer` / `start_host_response_timer` 移入 app_power，
  复制 `HOST_RESPONSE_TIMEOUT_MS`；**main.c 2,215 → 2,190 行（−25；累计 4,204 → 2,190，−47.9%）**，
  bin 0x1cd6a0。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 7：`primary_button_held` / `primary_button_held_from_timer` 也移入 app_power；
  `s_encoder_button_pressed` 改 extern；app_power 增加 mini_encoder_c、xiaomi_atvv_client include 与
  REQUIRES。**main.c 2,190 → 2,166 行（−24；累计 4,204 → 2,166，−48.5%）**，bin 0x1cd6a0。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 8：PMIC IRQ ISR/init、`update_battery_status`、`send_current_battery_status` 移入
  app_power；外露 s_battery_level / s_pmic_irq_dropped / queue_app_event_from_isr。
  **main.c 2,166 → 2,059 行（−107；累计 4,204 → 2,059，−51.0%）**，bin 0x1cd690。build、9 host、
  size guard、release_guard 全过；真机 flash 后 boot+audio smoke：boot 994ms / first 69762µs / host 94.6ms。
- 第六批再补 9：`app_ui_allows_recording_start`、fast-interval reassert timer、idle-slow timer 一组
  移入 app_power；`s_app_ui_state` 改 extern。**main.c 2,059 → 1,982 行（−77；累计 4,204 →
  1,982，−52.9%）**，bin 0x1cd690。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 10：`elapsed_button_ms` / `primary_button_source_tag` 移入 app_power；
  `s_primary_press_source` 改 extern。**main.c 1,982 → 1,961 行（−21；累计 4,204 → 1,961，−53.4%）**，
  bin 0x1cd410。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 11：主页图标回调包装 `home_icon_apply_cb` / `home_icon_reset_cb` 移入 app_control，
  app_control 补 esp_err.h / ui_status.h include 与声明。**main.c 1,961 → 1,951 行（−10；累计
  4,204 → 1,951，−53.6%）**，bin 0x1cd420。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 12：`apply_app_ui_state` / `apply_interaction_mode` 移入 app_control；
  `s_interaction_mode` 改 extern，app_control 增 app_ota/app_power 依赖与 include。
  **main.c 1,951 → 1,879 行（−72；累计 4,204 → 1,879，−55.3%）**，bin 0x1cd420。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 13：front/side button + ble connection 的 5 个薄回调包装移入 app_control。
  **main.c 1,879 → 1,846 行（−33；累计 4,204 → 1,846，−56.1%）**，bin 0x1cd3d0。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 14：侧键双击窗口/`handle_side_up`/init 移入 app_control；暴露 4 个侧键状态，
  补 gateway_mode include + DOUBLE_CLICK_WINDOW_MS。**main.c 1,846 → 1,783 行（−63；累计
  4,204 → 1,783，−57.6%）**，bin 0x1cd3e0。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 15：`init_gpio_button` 移入 app_control；app_control 补 button_gpio.h / iot_button.h /
  button REQUIRES。**main.c 1,783 → 1,771 行（−12；累计 4,204 → 1,771，−57.9%）**，
  bin 0x1cd400。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第六批再补 16：`update_display_orientation` + orientation enum/宏/2 个状态移入 app_control。
  **main.c 1,771 → 1,734 行（−37；累计 4,204 → 1,734，−58.7%）**，bin 0x1cd400。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第七批：`app_event_t` + 全部 queue_*（queue_app_event、with_ota、from_isr、primary down/up、
  encoder rotate、ui_state）及 retry state 移入 app_control；s_app_event_queue 改 extern。
  **main.c 1,734 → 1,563 行（−171；累计 4,204 → 1,563，−62.8%）**，bin 0x1cd450。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第八批：`app_event_task`（352 行，全事件 switch）移入 app_control；导出其 15 个状态依赖、
  start/stop_recording + primary 手势 handlers；补 mini_encoder_c/stick_s3_board include 与重试宏。
  **main.c 1,563 → 1,211 行（−352；累计 4,204 → 1,211，−71.2%）**，bin 0x1cd400。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第八批补：`init_buttons` 也移入 app_control；外露 front/side button handle 与
  s_sensor_task_handle、sensor_poll_task；**main.c 1,211 → 1,159 行（−52；累计 4,204 → 1,159，
  −72.4%）**，bin 0x1cd400。build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第九批：304 行 sensor polling 域（sensor_poll_kick/task + pickup/tap/encoder/air_mouse/imu
  timer callbacks + init/set 入口）移入 app_control；外露 5 个状态与 sensor 周期/bit 宏。
  **main.c 1,159 → 855 行（−304；累计 4,204 → 855，−79.7%）**，bin 0x1cd4c0。
  build、9 host、size guard、release_guard 全过（本轮未烧真机）。
- 第十批：`start_recording` / `stop_recording` / `handle_primary_down` / `handle_primary_up` /
  `finish_primary_release` / `sensor_poll_power_log` 再移入 app_control；`s_session_id` 改 extern，
  补 gesture timing 宏。**main.c 855 → 380 行（−475；累计 4,204 → 380，−91.0%）**，
  bin 0x1cd4b0。build、9 host、size guard、release_guard 全过（本轮未烧真机）。


## 3. 验证

- `idf.py build`（ESP-IDF 5.5.1）通过；app_logic 抽取后 main.c 唯一新增 warning 已随 unused
  `s_rollback_signoff_timer` 清理掉。
- `python3 firmware/components/gateway/test/run_tests.py` → 9 个 host 目标全过。
- `python3 scripts/test_firmware_size_guard.py` → 7 例全过；size guard PASS（batch 4 后 total 1,889,891）。
- 未做真机验证（本轮改动是编译级 + 纯逻辑；运行态 A/B 需要设备与测量脚本）。

## 4. 后续（未做）

1. **继续拆 main.c**：剩 `app_event_loop` / 按键手势 / 电源定时器（NVS 设置、gateway 桥、control 执行域已拆）；
   每步新增 host 向量并保持协议契约 fixture 全绿。目标 main.c 只留 `app_main` 装配。
2. **延迟基线/预算**：已建立 `Doc/Plan/firmware-latency-baseline-2026-12-23.md`（引用既有真机值 + 日志特征 + 暂定阈值）；P50/P95 与 heap 高水位分布仍待真机采集。
3. **真机 A/B**：已做初测（§2.9，N=5，boot/i2s/codec）；CPU/功耗与更大样本 P50/P95 仍待补。
