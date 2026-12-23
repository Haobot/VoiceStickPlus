# 固件架构（组件、引脚、电源）

本文承载固件侧架构细节，2026-08 由根目录 `AGENTS.md`/`CLAUDE.md` 的「固件职责」章节迁入；根指南只保留职责边界一句话与指向本文的指针。

固件只负责硬件 I/O、音频编码、BLE 通信、电源管理和显示主机下发的 UI 状态，不持有桌面交互状态机。关键组件（`firmware/components/` 下共 15 个）：

- `firmware/main/main.c`：主循环，编排按键、BLE、录音会话、UI 状态、电源管理和 OTA 事件。
- `components/audio_pipeline/`：从 ES8311 读取 16 kHz 单声道 PCM，经 HPF 与软件 AGC（v2.1.2 起：target -6 dBFS、max +20 dB、噪声门、0.8FS 瞬时限幅，硬件 ALC 已关闭）后编码为 Opus 交给 BLE 层；开头 60ms 静音+淡入、drain 尾帧淡出以消除按键音。
 - `components/gateway/`：小米遥控器网关（central）：HOGP/HID 报告、ATVV 语音会话、按键路由；纯逻辑部分有 host 单测。
 - `components/voice_net/`：Wi-Fi STA 配网 / 状态上报 / COS HTTPS OTA（与 BLE OTA 互斥、共用 OTA 槽）。
- `components/voice_ble/`：GATT 服务、通知、控制写入、BLE OTA。
- `components/ui_status/`：ST7789/LVGL 渲染、亮度、休眠、OTA 进度、右下角固件版本号（`esp_app_get_description()->version`）。
- `components/bmi270/`：BMI270 IMU 驱动。
- `components/mini_encoder_c/`：MiniEncoderC 编码器驱动（I2C @0x42，顶部 Hat 排针 SDA=G8/SCL=G0 第二路总线，按钮/旋转增量/SK6812 LED，轮询式；探测失败优雅降级）。
- `components/stick_s3_board/`：板级初始化，引脚定义在 `include/stick_s3_board.h`。
- `components/power_log/`：分模式功耗记账——纯观察组件，不改动电源状态机行为；记录模式切换事件与 60s VBAT 周期采样（RAM 环形缓冲 + SPIFFS `/storage/power_log.bin` 环形文件，M5PM1 RTC RAM 存跨 S3 关机锚点），经 `control_rx`/`state_tx` 的 `power_log` 命令导出，协议见 `Doc/Ref/protocol.md`，设计见 `Doc/Plan/power-mode-energy-profiling.md`。
 - `components/app_logic/`：从 `main.c` 抽出的纯决策函数（UI 状态名、关键事件判定、输入源→owner、编码器色名）；无 ESP-IDF 依赖，`run_tests.py` 有 host 单测。
- `components/app_gateway/`：原 main.c 的网关接线域（按键路由持久化、ATVV/HID 回调、模式应用），2026-12-23 拆出。
- `components/app_control/`：原 main.c 的 control_rx 命令执行域（execute_control_cmd / ble_control_cb），2026-12-23 拆出。
- `components/app_ota/`：原 main.c 的 OTA 回调桥接域（BLE/Wi-Fi OTA 事件→app_event、wifi_ota park gate、state_tx 订阅补推）及 A6 rollback 签到定时器，2026-12-23 第五批拆出。
- `components/app_power/`：原 main.c 的显示/电源空闲定时器域（display dim/off、poweroff、disc poweroff、host response、double click、battery refresh callbacks 与 restart/init）、电源状态推导 helper（is_external_powered/display_keep_awake/power_log_refresh_mode/poweroff_allowed_now）、enter_power_off 与 note_activity，2026-12-23 第六批拆出。
- `components/app_settings/`：`g_app_settings` 单一设置状态 + NVS 读写（`voicestick` 命名空间，key 不变）；纯数值收敛在 app_logic。

## 板级硬件映射

| 硬件 | 引脚/接口 | 说明 |
|---|---|---|
| 主键（正面） | GPIO11 | 协议 `primary`，push-to-talk 与深度睡眠唤醒 |
| 侧键 | GPIO12 | 协议 `secondary`，取消/体感鼠标/恢复上一次输入确认 |
| PMIC IRQ | GPIO13 | 电源管理芯片中断 |
| LCD 背光 | GPIO38 | PWM 调光 |
| IMU | BMI270 | I2C，体感鼠标与敲击检测 |
| MiniEncoderC 编码器 | I2C @0x42，顶部 Hat 排针 SDA=G8 / SCL=G0（第二路 I2C 总线） | 按钮等价主键，旋转映射方向键，录音时亮红灯；不能作为深睡唤醒源 |
| 音频 codec | ES8311 | I2S，16 kHz / 16 bit / mono |
| 显示屏 | ST7789 | 135 × 240 竖屏，SPI |
