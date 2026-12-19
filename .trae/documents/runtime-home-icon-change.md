# 运行时更换设备主页图标 + 背景色（.ico → StickS3）

## Context

当前 StickS3 主页图标（海晶灯，112×112 ARGB8888）与浅蓝背景（0xD8E6F0）都是编译期内嵌资源，换图标必须改代码重烧固件。目标：用户在 Windows 托盘菜单点「更换设备图标...」，弹出文件对话框选 .ico，app 自动解码为 112×112 像素、采样图标背景色，经 BLE 推送到设备，固件持久化到 SPIFFS 并立即生效，重启保持。另加「恢复默认图标」回退项。

## 协议设计（新增 3 Control + 1 State 事件）

- Control（control_rx，JSON）：`{"event":"home_icon_begin","size":50192}` → 二进制 chunk 裸写 ota_rx（icon 会话激活期间 voice_ble 路由到 SPIRAM 缓冲）→ `{"event":"home_icon_end","crc32":N}` → `{"event":"home_icon_reset"}`
- State（state_tx）：`{"event":"home_icon_status","result":"<ok|crc|size|io|timeout|busy>"}`（短码控预算）
- 文件头（16B，小端，与固件 `home_icon_header_t` 同布局，见 `firmware/components/ui_status/ui_status.c`）：`magic "VSI1"(4) + version(1) + bg(RGB888,3) + width(2) + height(2) + data_size(4)`，后接 50176B ARGB8888 像素
- bg 采样：图标边框像素众数（跳过 alpha<16）；全透明 → 保持默认 0xD8E6F0

## 实施步骤

### 1. 协议文档
- [Doc/Ref/protocol.md](file:///e:/coding/VoiceStickPlus/Doc/Ref/protocol.md)：Control Event 增 3 个示例、State Event 增 `home_icon_status`；豁免表加 macOS 行
- 重生成 [Doc/Ref/control-frame-schema.json](file:///e:/coding/VoiceStickPlus/Doc/Ref/control-frame-schema.json)（release_guard 第 12 检查强制）

### 2. 固件 voice_ble
- [control_cmd.h/.c](file:///e:/coding/VoiceStickPlus/firmware/components/voice_ble/control_cmd.c)：按 `encoder_led_color`（L177）模式加 3 个 kind + host 单测样本
- [voice_ble.c](file:///e:/coding/VoiceStickPlus/firmware/components/voice_ble/voice_ble.c)：icon 会话状态机——begin 校验 size（=50192、≤64KB、OTA 不活跃，反向拒绝 ota_begin）；`ota_access_cb`（L499）在头部解析**之前**把激活会话的写整包路由 icon 缓冲（`heap_caps_malloc(size, MALLOC_CAP_SPIRAM)`）；15s 无活动 esp_timer 超时释放；断连清理；`voice_ble_set_icon_cb` 完成回调；status 走 `send_state_json`

### 3. 固件持久化 + 应用
- [main.c](file:///e:/coding/VoiceStickPlus/firmware/main/main.c)：`ble_control_cb` 按 L1417 encoder_led_color 分支克隆；end 时 `esp_rom_crc32_le` 校验 → 写 `/spiffs/home_icon.bin`（.tmp + rename）→ 调 `ui_status_home_icon_apply(data,bg)` → 回 status；`start_recording`（L973）加 icon 传输中拒绝
- [ui_status_icons.c](file:///e:/coding/VoiceStickPlus/firmware/components/ui_status/ui_status_icons.c)：静态 `s_custom` lv_image_dsc（data 指 SPIRAM 缓冲，静态生命周期）+ `s_custom_loaded`，create/apply 二选一；启动时尝试加载 `/spiffs/home_icon.bin` 恢复
- [ui_status.c](file:///e:/coding/VoiceStickPlus/firmware/components/ui_status/ui_status.c)：自定义 bg 替换 L190/L225 的 `0xd8e6f0`（resting 深色保留）
- SPIFFS 复用 power_log 已有挂载（power_log.c L363-390 已容忍重复注册），ui_status 不再注册，直接 fopen

### 4. 桌面端
- [ble_protocol.h/.cc](file:///e:/coding/VoiceStickPlus/desktop/windows/src/ble_protocol.cc)：3 个 Payload 构造器（L358-411 模式）+ `home_icon_status` 解析（ParseStateEvent L176）
- [ble_central_win.h/.cc](file:///e:/coding/VoiceStickPlus/desktop/windows/src/ble_central_win.cc)：`SendHomeIcon(device_id, bytes)`——begin → 逐块 `WriteValueAsync` ota_rx（chunk = `OtaChunkSizeForPdu(MaxPduSize)`，xiaomi.cc L397-519 模板，逐块 await 即节拍）→ end → 等 status，10s 总超时
- ico 解码：复用 `SharedWicFactory()`（overlay_window.cc L156）——`CreateDecoderFromFilename`（ICO 多帧取最大 frame）→ `IWICBitmapScaler` Fant 到 112×112 BGRA；CRC32 与固件同多项式

### 5. UI 入口
- [win32_app.cc](file:///e:/coding/VoiceStickPlus/desktop/windows/src/win32_app.cc)：菜单 ID `kMenuHomeIconBase=5910`（参照 kMenuUpdateFirmwareFromFileBase=5900），连接时启用
- [win32_app_prefs.cc](file:///e:/coding/VoiceStickPlus/desktop/windows/src/win32_app_prefs.cc)：`GetOpenFileNameW`（.ico 筛选）+ 解码推送 + 托盘气泡进度/结果提示（复用 OTA 通知样式）；「恢复默认图标」发 reset
- 文案：localization.h/.cc 中英两表

### 6. 验证
- 固件：`idf.py build`（或 `python scripts/idf_cli.py -c`）；voice_ble host 单测（`firmware/components/gateway/test/run_tests.py` 若涉及）
- 桌面：`build_win.bat` + `ctest --test-dir desktop\windows\build-x64 --output-on-failure`（先杀 VoiceStick.exe）
- 真机：换图生效、重启保持、恢复默认、传输中录音被拒、CRC 篡改失败路径；烧录用 BLE OTA 或 COM6
- 提交：desktop/windows/ 全部 `git add -f` + `git ls-files` 验证

## 风险
- `home_icon_status` 41B 超 MTU23 的 16B 预算——短码缓解，回执避开初始化早期（MTU 未协商窗口）
- LVGL9 data 指 SPIRAM 常规可行，但缓冲生命周期必须静态（不可释放）
- SPIFFS 写失败只回 `io`，不崩溃；与 power_log 共写分区
- 畸形 .ico：WIC 异常全捕获，用户提示，不崩
