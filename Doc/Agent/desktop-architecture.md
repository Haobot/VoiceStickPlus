# 桌面端架构（macOS / Windows 模块）

本文承载桌面端架构细节，2026-08 由根目录 `AGENTS.md`/`CLAUDE.md` 的「桌面端职责」章节迁入；根指南只保留职责边界一句话与指向本文的指针。

桌面端是状态唯一可信源，负责 BLE 配对和多设备连接、交互状态机、Opus→Ogg Opus 封装、ASR WebSocket、LLM 翻译与精修、悬浮窗/字幕、文本注入、体感鼠标、配置管理和自动更新。

## macOS

代码分三个 SwiftPM target：

- `Sources/VoiceStickCore/`：平台无关纯逻辑，全部可单测——BLE 协议帧、ATVV 会话状态机（`XiaomiAtvvSession`，自 Windows `xiaomi_atvv_session` 逐行移植）、IMA-ADPCM 解码、PCM 后处理、Opus 重编码封装、Ogg Opus mux、ASR 帧格式、配置解析、体感鼠标运动学（v2.4.7 `AirMouseKin`，自 Windows `air_mouse_kin` 逐行移植：sigmoid 增益曲线/方向锁/亚像素累积/angle+rate 双模式）、OpenAI SSE 行解析（`LlmSseParser`）、热词评分裁剪（`HotwordSelector`，与 Windows `hotword_selector` 同模型）、腾讯 Hy-ASR 引擎能力表与 PCM 切片（`TencentAsrEngine`，与 Windows `tencent_asr_engine` 同构：归一化 / 上行格式 / 回退计划 / 冷却 / 滚动判据）、语音能量门控（`SpeechEnergyGate`，与 Windows `speech_energy_gate` 同向量）。新增核心行为优先放这里。
- `Sources/COpus/`：vendored libopus C target（Windows 侧 Opus 编码在 app 层，macOS 侧收到 COpus 供 Core 调用）。
- `Sources/CRnnoise/`：vendored xiph/rnnoise C target（BSD-2，仅推理最小集）；`VoiceStickCore/AudioEnhancer.swift` 经它做 ASR 前 RNNoise 人声增强/降噪（`audio_noise_suppression` 开关，默认关；Opus 解码@48k → RNNoise 4×480 → 48tap FIR+3:1 抽取回 16k → 重编码，仅主输入路径，失败回退透传）。
- `Sources/VoiceStickApp/`：AppKit/CoreBluetooth 平台外壳——`VoiceStickCoordinator`（状态机，含编码器按键/敲击/旋转事件分发、设备交互与编码器设置逐台下发）、`EncoderRotateSpeedEstimator`（旋转快慢 EWMA 分档，对齐 Windows `encoder_speed.h`）、`BleCentral` / `BleProtocol`（CoreBluetooth 与协议帧，含小米 0x180F/0x2A19 电量读取合成 `battery_status`、power_log/power_mgmt 分发）、`OggOpusMuxer` / `ASRWebSocketClient` / `TencentASRClient`（+`TencentASRVocabClient` 热词表；腾讯默认引擎 `Hy-ASR` 的握手后回退、270s 滚动会话与能量门控在客户端，判据在 Core）（音频封装与火山/腾讯双 ASR；精修客户端 v2.4.7 起走 SSE 流式 `refineStream`，失败自动回退非流式）、`LLMRefinementClient` / `LLMTranslationClient`（精修/翻译）、`InputInjector` / `KeySpec`（粘贴/回车/热键语法按键注入；远控窗口的异步剪贴板 settle/restore 计时由 Core `RemoteDesktopClipboard` 判据决定；远控窗口语音编辑的字段/光标经 `RemoteDesktopFieldProbe` 双向剪贴板探针读取，2026-12-23）、`GlobalHotkeyManager`（全局热键→`remote_button`）、`XiaomiF5Suppressor`（CGEvent tap 抑制遥控器附带 F5）、`OverlayController` / `SubtitleController` / `StatusController`（悬浮窗/字幕/托盘菜单，含按设备子菜单、电量显示与体感鼠标开关）、体感鼠标链路（v2.4.7：`InputInjector.moveMouse/clickLeftButton` CGEvent 鼠标注入 + 协调器 60Hz `airMouseTick` 与体感态语义门控，Core 侧运动学见下）、`FirmwareManifest` / `FirmwareUpdateWindowController`（固件更新，含本地文件 OTA）、`SettingsWindowController` 与配对/设备交互/编码器/遥控器/电池电压监测等窗口控制器。`AppFileLog`（2026-10-11）：进程入口 dup2 stderr→`~/Library/Application Support/VoiceStick/VoiceStickApp.log` 文件日志（8MB 轮转一代）——统一日志对 NSLog 脱敏 `<private>` 不可读，排障入口与 Windows `log.cc` 对齐。

测试在 `Tests/VoiceStickTests/`：CLT-only 环境无 XCTest 可用，用 executable runner（自写断言主程序，v2.4.7 起 540 断言）经 `swift run VoiceStickTests` 执行。

## Windows

Windows 端在 `desktop/windows/CMakeLists.txt` 中拆成五个源码目标（另有 `winsparkle_lib` 导入库）：

- `voicestick_core`：可测试核心库，包含配置解析（含 `Active*()` 内置凭据回退访问器）、BLE 协议（含 `DeviceClass` 设备类与 `VS-`/`RC-` 双前缀设备 ID）、Ogg Opus mux、ASR 帧格式、腾讯 Hy-ASR 纯逻辑（`tencent_asr_engine`：引擎能力表 + PCM 切片；`speech_energy_gate`：能量门控；与 macOS Core 同向量）、LLM 翻译/精修（含热词 few-shot 与改坏回退守卫）、热词候选挖掘（`hotword_candidate_miner`）、调试音频缓存、固件清单解析、日志、本地化和协调器状态机；VoiceStickFlash 的烧录逻辑（`com_port_selector` / `esptool_flash_command` / `esptool_progress` / `voice_stick_flash_tool`）也在此。小米遥控器接入同为 core 纯逻辑模块（全部可单测）：`xiaomi_atvv_protocol`（UUID/opcode 常量、GET_CAPS/ACK/MIC_CLOSE 构造、CAPS 解析含旧版布局兼容）、`xiaomi_atvv_session`（ATVV 会话状态机：RC003 无 SYNC 硬重置、150ms 尾包宽限、300ms 重开拒绝、双击时序检测）、`ima_adpcm_decoder`、`pcm_postprocessor`（后处理链：三点平滑 → HPF(120Hz) → 增益限幅 → 软件 AGC(-12dBFS 目标/+12dB 上限、0.8FS 限幅)，算法逐字移植固件 audio_pipeline，级间 int16 量化三端 bit 级对齐；`hpf`/`agc` 开关与按会话 Reset 防状态泄漏；按协商帧长切帧）、`audio_opus_encoder`（16kHz/mono/40ms，参数对齐固件 audio_pipeline）、`audio_enhancer`（RNNoise 人声增强 PoC：Opus 解码@48k → rnnoise → 48tap FIR+3:1 抽取回 16k → 重编码；`audio_noise_suppression` 开关默认关，失败回退透传；与 macOS `AudioEnhancer.swift` 逐项镜像，vendored rnnoise 在 `third_party/rnnoise`）；`PairedDeviceEntry.hardware` 派生能力集（has_screen/has_ota/has_encoder/has_imu/has_battery）驱动 `Send*` 跳过与托盘菜单显隐。2026-12-24 补 `remote_desktop_clipboard`（远控进程名/延时/state 纯逻辑）与 `remote_desktop_field_probe`（Windows ToDesk 字段探针：Ctrl+C 选区 → Ctrl+A/C 全文 → Ctrl+End；对齐 macOS `RemoteDesktopFieldProbe`）。
- `VoiceStickApp`：Win32 平台外壳，包含托盘、窗口、BLE 中央、剪贴板/`SendInput` 注入、全局热键、腾讯 ASR WebSocket 客户端（`asr_client_tencent`，依赖 WinHTTP；含 Hy-ASR 握手回退 / 滚动会话 / 能量门控；`tencent_asr_vocab_client` 热词表）、WinSparkle、配对/设置/固件更新等对话框。
- `VoiceStickFlash`：独立 COM 口固件烧录小工具（BLE OTA 之外的用户级兜底链路），Win32 GUI 外壳只做 UI + esptool 子进程；设计见 `Doc/Plan/windows-com-flash-tool.md`。
- `voicestick_windows_tests`：基于 `assert` 的单元测试，源码在 `desktop/windows/tests/core_tests.cc`，用自定义 Fake/Mock 不联网验证核心库；由 CTest 注册为同名测试，不支持按测试函数名过滤。
- `voicestick_integration_tests`：L1 ASR 链路集成测试，源码在 `desktop/windows/tests/integration_tests.cc`，用真实 `AsrClientWin` 连火山 ASR（需 `%APPDATA%\VoiceStick\config.toml` 配 `volcengine_api_key` 且联网），无 key 时返回 77 被 CTest 标记为 SKIP，不伪造结果。

新增核心行为优先放入 `voicestick_core`，并在 `desktop/windows/tests/core_tests.cc` 覆盖；跨链路验证可补到 `integration_tests.cc`。
