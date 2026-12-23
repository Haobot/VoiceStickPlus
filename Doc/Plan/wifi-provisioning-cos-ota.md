# 蓝牙配网 Stick S3 后改走 WiFi 从 COS 下载固件做 OTA

> 状态：已实现（2026-12-22）；真机 Wi-Fi/COS 全链路待现场 AP + 可写 COS 环境验收。

## 1. 背景与目标

原 BLE OTA 把 1.3 MB 镜像经 GATT 分片写入（`ota_rx`，244B/包，带 24–40KB 在途窗口），
链路抖动/进度互等是历史故障源。本方案保留 BLE OTA 作为兜底，新增一条「BLE 只配网、
数据走 WiFi」的升级路径：

1. 桌面端通过既有 `control_rx` JSON 把 Wi-Fi 凭据交给 Stick S3；
2. Stick S3 连上目标 AP，经 HTTPS 从 COS 最新固件清单取 `ota_url` 并直接下载；
3. 下载时逐块写下一个 OTA 槽并累计 SHA-256，字节数 + 摘要 + 镜像校验都过才切换启动槽；
4. 任一步失败都不擦凭据、不动启动槽，可再次触发配网或升级。

协议细节以 `Doc/Ref/protocol.md`「Wi-Fi Provisioning & COS OTA」为准。

## 2. 需求里未定的细节与决定

| 待定项 | 决定 | 理由 |
| --- | --- | --- |
| COS 固件来源路径 | 默认清单 `https://dl.davenger.cloud/firmware/latest/manifest.json`，读其中的 `ota_url` / `ota_sha256` / `ota_size`；`wifi_ota.manifest_url` 可指定别的 HTTPS 清单（版本锁定/测试） | 复用现有发布流水线的 manifest 与 COS 布局（`Doc/Ref/cos-distribution.md`），不在设备端硬编码版本号；COS 主源失败时用清单里的 `ota_url_fallback` |
| 谁触发升级 | 桌面端发 `wifi_ota`（BLE `control_rx`）；设备不自行轮询清单 | 升级时机由可信的桌面端决定，避免旧设备自动升级；设备已连上 WiFi 时立即开始，未连上会先重连最多 30s |
| 怎么指定固件 | `wifi_ota` 的 `manifest_url` 缺省用 COS latest；显式给出则按该清单的版本，不比较本地版本（可重装/降级修复） | 为灰度/回退留口子，同时默认路径仍是 COS latest；版本决策在可信桌面端 |
| 只 HTTPS 吗 | 只接受 `https://`，URL ≤256 字节；用 IDF 证书包校验证书，HTTPS 前先 SNTP 校时 | 不绕过签名/证书校验（安全红线）；SNTP 是 TLS 证书有效期检查的前置条件 |
| 失败怎么处理 | 不擦 NVS 凭据；下载失败 abort OTA handle、不 `set_boot_partition`；上报 `wifi_ota_status.error`；30s 后射频回 configured；可重复 `wifi_ota` / `wifi_provision` | 旧槽保持可启动；失败后 BLE 控制、BLE OTA、USB 烧录都在；bootloader rollback 兜底 |
| 凭据存哪 | 固件 NVS 命名空间 `voicestick` 的 `sta_ssid` / `sta_pass` / `sta_en`；密码永不打印/上报 | 重启后可重连；沿用项目 NVS 约定 |
| 何时开射频 | 按需：boot 不开；`wifi_provision` / `wifi_ota` / BLE 重连且有凭据时开；连上后 60s 空闲关；录音开始立即关（OTA 进行中除外） | 省电并规避 2.4GHz 与 BLE 音频的共存干扰 |
| 与 BLE OTA 关系 | 两条路共用两个 OTA 槽，互斥：Wi-Fi OTA 在跑时 BLE OTA begin 回 `error code:"busy"`；录音/BLE OTA/图标传输中 `wifi_ota` 回 `ota_park_required` | 防止两个 writer 写同一个下一槽 |

## 3. 架构与涉及文件

```text
Desktop control_rx JSON
        │  wifi_provision / wifi_clear / wifi_status_request / wifi_ota
        ▼
voice_ble/control_cmd.c  ──(纯解析)──▶ main.c execute_control_cmd
                                              │
                                              ▼
                          voice_net (新组件: Wi-Fi STA 状态机)
                              ├─ voice_net_nvs.c    NVS 凭据
                              └─ voice_net_ota.c    manifest → HTTPS 镜像 → SHA256 → OTA 槽
                                              │  publish(json) 注入
                                              ▼
                       voice_ble_send_wifi_status_json → state_tx
```

为什么拆 `voice_net` 而不是继续塞 `main.c`：
- `voice_net` 不 include `voice_ble.h`（反向 `voice_ble` 也不 include 它），状态 JSON 通过注入
  的 `voice_net_publish_fn` 发布、权限通过注入的 `voice_net_park_query_fn` 查询，组件边界
  清楚，也避免 main.c 已经 4000+ 行的状态机继续膨胀；
- `voice_net_ota_policy.c` 把 manifest 校验 / URL 策略 / SHA 比对 / JSON 转义抽成零 ESP 依赖
  的纯逻辑，可进 host 单测（`voice_net_ota_policy` target）；
- 所有 `esp_wifi_*` 调用与状态迁移都在 6KB 专用 worker task，esp_event 回调/BLE 回调只投队列，
  消除双任务改同一状态；OTA 下载/TLS 在独立 10KB 栈 task；
- 复用 `APP_EVENT_OTA_*` / `s_ota_updating` / 电源锁 / `ui_status_set_ota_progress`，屏显与
  录音/休眠门控自动一致；新增 `voice_net_ota_is_active()` 直接门控 `start_recording` 等 6 处。

### 新增文件

| 文件 | 作用 |
| --- | --- |
| `firmware/components/voice_net/include/voice_net.h` | 对外 API（init/凭据/OTA/事件回调/park query） |
| `firmware/components/voice_net/include/voice_net_ota_policy.h` | manifest 结构、URL/SHA/凭据长度/JSON 转义纯逻辑声明 |
| `firmware/components/voice_net/voice_net.c` | Wi-Fi STA 状态机、按需射频、wifi_status 快照、重连与空闲定时器 |
| `firmware/components/voice_net/voice_net_nvs.c` | NVS 凭据存取/擦除 |
| `firmware/components/voice_net/voice_net_ota.c` | HTTPS manifest 拉取、流式 OTA、SHA-256/大小校验、失败清理 |
| `firmware/components/voice_net/voice_net_ota_policy.c` | 上述纯逻辑实现（cJSON） |
| `firmware/components/voice_net/test/voice_net_ota_policy_test.c` | host 单测（真实 COS manifest 样本 + 反向门） |
| `firmware/components/voice_net/CMakeLists.txt` | 组件依赖 |
| `Doc/Plan/wifi-provisioning-cos-ota.md` | 本设计记录 |
| `scripts/e2e_test/wifi_provision_ota.py` | bleak 端到端验收工具（离线 `--self-test` + 真机模式） |

### 修改文件（要点）

- `firmware/components/voice_ble/control_cmd.{h,c}`：新增 4 个 CONTROL_CMD_WIFI_* 与
  `invalid` 标志；长度/类型门在解析侧收敛（SSID ≤32、密码 ≤63、manifest_url ≤256）。
- `firmware/components/voice_ble/voice_ble.{h,c}`：`voice_ble_send_wifi_status_json()`（复用
  state JSON 发送/MTU 预算告警）、state 订阅完成回调（补推 wifi_status）、BLE OTA begin guard
  （Wi-Fi OTA 期间回 `busy`）。
- `firmware/main/main.c`：4 条 control 命令执行侧；`wifi_ota_cb` 复用 OTA app events；
  `wifi_ota_park_query`；`voice_net_init`/回调注册；BLE connected 恢复连接；断链时保留
  正在进行的 Wi-Fi OTA 状态与 UI；录音开始关射频；6 处 OTA 门控补 `voice_net_ota_is_active()`。
- `firmware/main/CMakeLists.txt`：REQUIRES 加 `voice_net`。
- `firmware/sdkconfig` + `firmware/sdkconfig.defaults`：内部 RAM 预算调整（LVGL 堆 64→16KB、Wi-Fi 缓冲下调、
  mbedTLS 缓冲放 PSRAM 等，见 §4.4）；`voice_net_init` 调用点固定在 `ui_status_init` 之后。
- `firmware/components/gateway/test/run_tests.py`：新增 `voice_net_ota_policy` host 测试 target。
- `Doc/Ref/protocol.md` + `Doc/Ref/control-frame-schema.json`：新增 state/control 事件、字段表、
  错误码、失败/恢复语义；schema 由 doc Control 示例同步（release_guard 双向门通过）。
- `tests/contract/{generate_fixtures.py,fixtures/manifest.json}`：新增 wifi_status、
  wifi_ota_status 两个 state 样本与 4 个 control 样本；三端（固件/macOS/Windows）reader 同步。
- `desktop/macos/Sources/VoiceStickCore/BleProtocol.swift` +
  `desktop/windows/src/ble_protocol.{h,cc}`：解析两个 wifi state 事件并新增 4 个 control 构建器；
  契约测试（`ContractFixtureTests.swift` / `core_tests_license_ima.cc`）添加映射。
- `desktop/macos/Sources/VoiceStickCore/VoiceStickCoordinator.swift`：wifi_status /
  wifi_ota_status 落统一日志；新增 `provisionWifi` / `updateFirmwareViaWifi` /
  `requestWifiStatus` / `clearWifiCredentials` 控制帧出口。
- `desktop/macos/Sources/VoiceStickApp/{StatusController,AppDelegate,Localization}.swift`：
  设备子菜单新增「Wi-Fi 配网...」「通过 Wi-Fi 更新固件...」；NSAlert 输入 SSID/密码
  （NSSecureTextField，浏览器不落日志）、确认 OTA；中英文文案齐全。
- `desktop/windows/src/{win32_app,win32_app_prefs,wifi_provision_dialog,voice_stick_coordinator,ble_central_win}.*`：
  Windows 端对齐——已连接 StickS3 的设备子菜单同样加入「Wi-Fi 配网...」「通过 Wi-Fi 更新固件...」；
  Wi-Fi 配网模态框（SSID/密码，`ES_PASSWORD`、长度校验，凭据不写日志）→ `wifi_provision`；
  Wi-Fi OTA 确认框 → `wifi_ota`（默认 COS manifest）；coordinator 统一日志补 `wifi_status` /
  `wifi_ota_status`。

## 4. 状态机与关键时序

### 4.1 配网

`wifi_provision` → 校验（SSID 1..32 字节、password 0..63）→ 写 NVS `sta_ssid/sta_pass/sta_en`
→ 启动 STA（`esp_wifi_set_mode(STA)` + `esp_wifi_start`）→ `esp_wifi_set_config` → connect。
连接期间每轮：30s 超时，最多 3 次 attempt（每次断连间隔 1s）；`WIFI_REASON_NO_AP_FOUND` →
`no_ssid`、auth/4way 失败 → `auth_failed`，其它 reason 1s 后重试。GOT_IP → `connected` + IP/RSSI，
清空 last_error，启 SNTP，进入 60s 空闲窗口。断开（连接中或已连接）→ 记录 `last_error`，
15s 后关射频回 `configured`；凭据始终保留。

### 4.2 Wi-Fi OTA

`wifi_ota`（控制回调里只做校验 + 入队，不阻塞 NimBLE 任务）→ worker 查 park gate / 是否已配置；
未连接则记 pending url 并 `begin_connect` 等 GOT_IP（最多 30s）。连上后启动 OTA task：

1. `wifi_ota_status` 先入 `manifest`；等 SNTP 时间（`esp_netif_sntp_sync_wait`，15s 上限）；
2. `esp_http_client` GET manifest（默认 COS latest），解析校验；
3. 查 `esp_ota_get_next_update_partition()`，`ota_size <= 分区大小`；
4. 逐块 `esp_http_client_read` → `esp_ota_write` + `mbedtls_sha256_update`；每 5% 发进度；
5. 校验 `written == ota_size` → SHA-256 等于 `ota_sha256` → `esp_ota_end`（镜像校验）→
   `esp_ota_set_boot_partition`；
6. 发 `success`（`wifi_ota_status`）+ `VOICE_NET_OTA_EVENT_DONE`（UI 改 Rebooting），等 2s 后
   `esp_restart()`。

主 ota_url 失败且 `ota_url_fallback` 存在 → 重试一遍（重新 begin，旧 handle abort）。都失败 →
`failed` + error；不 `set_boot_partition`。`wifi_ota_status` 帧不携带 URL（长度预算），
桌面端自己知道触发用的 manifest。

### 4.3 失败可恢复矩阵

| 失败点 | 设备行为 | 下次入口 |
| --- | --- | --- |
| SSID/密码非法/超长 | 不写 NVS；`wifi_status.last_error = invalid_ssid/payload_too_large`，保持原凭据 | 重发 `wifi_provision` |
| 没有 AP / 密码错 / 超时 | `error` + code；15s 后关射频回 `configured`，凭据还在 | `wifi_provision`、`wifi_ota`、BLE 重连 |
| OTA 时未连 WiFi / 连接失败 | `wifi_ota_status.failed` + `wifi_connect_failed`；已存凭据不动 | 重发 `wifi_ota`（先重连） |
| manifest 404/超时/非法 | 同上 + `manifest_http_failed/manifest_invalid`；不碰 OTA 槽 | 重发 `wifi_ota` |
| 下载中断/超时 | 30s 无进度 → `ota_timeout`；abort handle，不切换启动槽 | 重发 `wifi_ota` |
| 字节数 / SHA-256 / 镜像校验失败 | `ota_size_mismatch` / `ota_sha256_mismatch` / `ota_validate_failed`；abort，不切换 | 重发 `wifi_ota` |
| 新固件启动后崩溃 | 原 bootloader `PENDING_VERIFY`；15s 未签到回滚上一槽；`wifi_status.pending` 可见 | 回滚后 BLE/USB 仍可用 |

### 4.4 内部 RAM 预算（2026-12-22 最终）

初版在内存紧时靠收紧 WiFi 缓冲 / TCP 窗口 / 关闭 WPA3 换得启动；当时 boot 内部堆只有
`voice_net_init` 后 71KB、boot 后 46.6KB（约值）。**本轮把 NimBLE host 堆搬到 PSRAM**
（`CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y`，含 200×256B msys 池）后，内部堆
`after ui_status_init free=175779 → after voice_net_init free=118779 → booted free=94547`
（full WiFi buffers + WPA3 已重开）。因此恢复了 IDF 默认 WiFi buffer/TCP window，并重新打开
WPA3。现在仍需保留的约束：

| 项 | 最终值 | 说明 |
| --- | --- | --- |
| LVGL malloc | `CONFIG_LV_USE_CLIB_MALLOC=y` | 不用 64KB builtin 静态 BSS（内置 16KB 时实测 used≈7964，CLIB 也 OK） |
| `BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL` | y | NimBLE host（含 msys 池）放 PSRAM；本轮省约 48KB 内部堆，WPA3 也重新有空间 |
| `ESP_WIFI_STATIC_RX_BUFFER_NUM` / `DYNAMIC_RX` / `DYNAMIC_TX` | 10 / 32 / 32（恢复 IDF 默认） | 上一轮曾收紧到 4/8/8；搬 NimBLE 后安全恢复 |
| `RX_MGMT_BUF_NUM_DEF` / `MGMT_SBUF_NUM` / `TX_BA_WIN` / `RX_BA_WIN` | 5 / 32 / 16 / 16（恢复默认） | 同上 |
| `ESP_WIFI_ENTERPRISE_SUPPORT` / `SOFTAP_SUPPORT` | 仍 n / n | 只用 STA + 个人/开放网络 |
| `ESP_WIFI_ENABLE_WPA3_SAE` / SAE_PK / SAE_H2E / WPA3_OWE | **y（重新开启）** | 上一轮为省 RAM 关了；现在搬 NimBLE 后有空间。**实际 SAE 握手未验，见 §5** |
| `LWIP_TCP_WND_DEFAULT` / `TCP_SND_BUF_DEFAULT` | 65535 / 65535（恢复默认） | 上一轮曾 16384/16384、甚至 SND 4096；恢复默认后 OTA 可成功（吞吐见 §5） |
| `MBEDTLS_EXTERNAL_MEM_ALLOC` | y | mbedTLS 动态内存优先 PSRAM |
| `MBEDTLS_SSL_IN_CONTENT_LEN` | **16384** | 曾试 8192：第二次 TLS 握手报 `-0x7200 MBEDTLS_ERR_SSL_INVALID_RECORD`；不要再降 |

内存紧张阶段的 OTA 第二 TLS 连接经验（仍保留代码）：解析完 manifest 立刻 `free(manifest_buf)`
再打开镜像 HTTPS 连接；4KB OTA 写缓冲挪到 `fetch_headers` 之后才分配（当时读头峰值会因
它只有 10~15KB 内部堆而 mbedTLS read error）。现在 boot 有 94.5KB，OTA start 84899 →
after manifest 83783 → fetch_headers 59255，余量充足。曾试 `SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`：
强制把 TX 改成 static/cache buffer，占用更大且失败，已回退不用。`voice_net_init` 仍固定在
`ui_status_init` 之后（已验证顺序）。

### 4.5 2026-12-22 续调：吞吐与 WPA3 实测

- **吞吐**：上一轮最终为 COS 1.3MB 约 65s / 20kB/s。本轮加了 OTA 期间 `WIFI_PS_NONE`
  （旧版 Wi-Fi OTA f4fb07e1 的经验）、HT40 尝试、延迟缓冲分配和 `ota download done:
  bytes/time/throughput` 统计日志。同 AP（RSSI -52…-58）先后跑出 48.4s/26、42.2s/30、
  65s/19、63s/20、60.6s/20、55.8s/22（时间 / kB/s，实测仍 **19–30 kB/s、42–66s 波动**）；
  其中多轮在内存边缘出现过 mbedTLS read error。**不能把某次 42s 归因于配置**；可能主要是
  AP/环境波动。结论：未得到可复现的显著提速。
- **试过并回退**：把 BLE 连接间隔在整个 OTA 期间压到慢档（`voice_ble_request_slow_interval`）
  实测反而 63–65s（比 fast 的 42–48s 慢），所有 slow-interval 改动已撤回；
  把 OTA 读缓冲降到 2KB / HTTP buffer 1KB 后虽能过但常 60s；恢复 4KB/2KB 后仍在内存紧时
  偶发 TLS read error。
- **有效改进**：NimBLE host 堆搬 PSRAM 把 boot 内部堆 46.6→94.5KB；恢复 WiFi 默认 buffer +
  64KB TCP 窗口，且 WPA3 可重开。保留的吞吐代码只有 PS_NONE/HT40 尝试、延迟分配和统计日志。
- **WPA3 兼容性**：CoreWLAN 扫描称 `newhome_iot` 为 WPA2/WPA3 transition。重开 WPA3-SAE 后
  用原 threshold=`WIFI_AUTH_OPEN` 配网仍协商为 **WPA2-PSK**（连接成功）；为强制 SAE 把
  threshold 设为 `WIFI_AUTH_WPA3_PSK` 或 `WIFI_AUTH_WPA2_WPA3_PSK` 后，ESP 断开原因均为
  **211 NO_AP_FOUND_IN_AUTHMODE_THRESHOLD**（另见 201），没有完成 SAE 握手。现场无 WPA3-only AP
  及其凭据，**WPA3 实际连接尚未验证**（只能确认配置已开、普通 WPA2 路径仍通过；threshold 已
  恢复 `WIFI_AUTH_OPEN`）。**2026-12-23 用户决定：WPA3-SAE 补测暂缓，不阻塞 Wi-Fi OTA 验收。**
- **connecting 时再次 `wifi_provision` 的 race（本轮已修）**：旧路径直接 `esp_wifi_set_config`
  会返回 `ESP_ERR_WIFI_STATE/wifi_config_failed`。现在 worker 在
  `state==CONNECTING && s_radio_on` 时先 `stop_radio(true)` 再 `begin_connect(true)`，用新凭据
  重启连接。真机实测：disabled→第一次 provision→connecting→立刻第二次 provision→
  radio stopped/started→`connected/192.168.3.199` 成功，随后 `wifi_clear` 回 disabled。

## 5. 验证（2026-12-22，真机 VS-53A8 + 宿主机）

- `idf.py build`（ESP-IDF 5.5.1）：通过，`voice_stick.bin` 0x1cf670 / 3MB 槽（40% 空闲）。
  （2026-12-23 -O2 / 组件拆分优化后为 0x1cd730，见 `Doc/Plan/firmware-optimization-2026-12-23.md`。）
- `python3 firmware/components/gateway/test/run_tests.py`：8 个 host 目标全过（`voice_net_ota_policy`
  含真实 COS manifest 字段、URL/长度/SHA/JSON 转义正反用例；contract 54 样本 / 22 control）。
- `swift build` + `swift run VoiceStickTests`：`PASSED 2628/2628`，contract 54 样本；
  Windows BLE protocol 模块 `clang++` 编译 + 独立 smoke 通过（整包 Windows ctest 不在本机）。
- `python3 scripts/release_guard.py`：13 项全过；`wifi_provision_ota.py --self-test`：ALL PASS。
- 宿主 live COS：取到 manifest 2.6.0、ota bin 1,304,016B，size/SHA-256 与清单一致。
- **真机配网成功**：BLE `wifi_provision` (2.4GHz SSID `newhome_iot`) → `wifi_status.state="connected"`，
  IP 192.168.3.199，RSSI -52…-64；脚本退出码 0。把 SSID 误写为带连字符的 `newhome-iot` 时
  正确收到 `error/no_ssid`（配网失败路径）。
- **真机 COS OTA（默认清单，2.6.0 同版本重装）**：默认 manifest → HTTPS 证书校验 → ota_url
  1,304,016B 进度 5%…100% → SHA-256 校验通过 → 写 ota_1 → `ota_state=success` → 重启加载
  `partition offset 0x310000`、`App version: 2.6.0`。本轮在 NimBLE PSRAM + 默认 WiFi buffer +
  WPA3 开启配置下再次通过：`ota download done: bytes=1304016 time=55791 ms throughput=22 kB/s`。
- **真机新版本 OTA（2.6.1）**：COS latest 仍是 2.6.0 且本机无 COS 写凭据，故临时把
  `VERSION`/`firmware/version.txt` 改 2.6.1 构建，将 bin+manifest 放到临时 GitHub 分支
  用 jsDelivr HTTPS 托管，再用 `wifi_ota.manifest_url` 指定：下载 1,870,976B → 进度 5%…100%
  → `success` → 重启 App version 2.6.1 → 脚本重连读 `device_info.firmware_version="2.6.1"`，
  输出 `ACCEPTED ... new version (2.6.1)`，退出码 0。**“新版本”这轮是通过 manifest_url
  指定的替代 HTTPS 源；COS 路径由上一项默认清单同版本 OTA 单独验证**。临时分支已删；
  续调用的临时测试 GitHub 仓库因 gh token 无 delete_repo scope 未能删除，已 **转为 private**。
- **BLE 回归（NimBLE host 搬 PSRAM 后）**：`remote_button_down` 3s → 收到 75 个 audio_tx Opus
  帧（seq 0–74，payload 11,840B，end 帧 1，session=1；`sent=74 dropped=0`、`overflow_drops=0`）。
  用 bleak 直接走 `ota_rx`：1,898,032B、chunk 232，并用 CoreBluetooth
  `canSendWriteWithoutResponse()` 做流控 → ready/progress/done → 重启
  `Loaded app from partition at offset 0x310000` → 重新读 `device_info.firmware_version="2.6.0"`。
  耗时约 181s（~10.4kB/s）。
- **真机失败保持**：用 `ota_size=12345`（实际 1,870,976）的 manifest 触发：进度到 99% 后
  `wifi_ota_status.failed/ota_size_mismatch`，`esp_ota_abort`，不 `set_boot_partition`；
  重新 BLE 连接读 `device_info=2.6.1`，设备仍可操作。另验证过 `no_ssid` → `wifi_clear` →
  `disabled`、无凭据 `wifi_ota` → `wifi_not_provisioned`、非 HTTPS URL →
  `invalid_manifest_url`；开发过程中多次失败后重发成功。
- 吞吐：见 §4.5；同 AP 19–30kB/s、42–66s 波动，无可复现显著提速。最终配置 boot 内部堆
  94.5KB，OTA start 84.9KB。
- 测试结束后已 USB 烧回最终 2.6.0 固件；测试用的 WiFi 凭据已 `wifi_clear` 清除。

## 6. 验收操作（真机）

1. 构建并烧录：`cd firmware && source /Users/hwp/esp/v5.5.1/esp-idf/export.sh && idf.py build`，
   `python3 scripts/idf_cli.py -u --idf-path /Users/hwp/esp/v5.5.1/esp-idf`（串口烧录后按提示）。
2. 跑 `python3 scripts/e2e_test/wifi_provision_ota.py --ssid <SSID> --password <PWD>`（或
   `VOICESTICK_WIFI_PASSWORD=...`；默认 OTA 超时 600s 足够弱 2.4GHz 链路）：
   连 BLE → 发 `wifi_provision` → 等 `wifi_status.state=="connected"` → 发 `wifi_ota` →
   等 `wifi_ota_status.ota_state=="success"` → 等设备重启 → 重新订阅 `device_info` 核对
   `firmware_version == manifest.version`。macOS 网关模式下系统 HOGP 可能让设备停止广播，
   脚本会自动用 CoreBluetooth `retrieveConnectedPeripheralsWithServices` 找已连接设备再回退扫描。
3. 失败恢复验收：传错密码看 `wifi_status.state=="error"/last_error=="auth_failed"`，再传正确凭据
   能恢复连接；让 `wifi_ota` 的 manifest 给错 `ota_size` 看 `failed/ota_size_mismatch`，旧版本
   仍能启动并再次 `wifi_ota` 成功。测试时不要把 VoiceStick.app 留在运行中（会占用 BLE 控制链）。
4. Windows 端也可从托盘设备子菜单「Wi-Fi 配网...」「通过 Wi-Fi 更新固件...」操作；
   自动化仍可用既有 `--control` 透传，例如：
   `VoiceStick.exe --control "{\"event\":\"wifi_provision\",\"ssid\":\"SSID\",\"password\":\"PWD\"}"`，
   随后 `VoiceStick.exe --control "{\"event\":\"wifi_ota\",\"manifest_url\":\"https://dl.davenger.cloud/firmware/latest/manifest.json\"}"`。

## 7. 已知边界

- SNTP 需要能解析/访问 `ntp.aliyun.com`；完全离线局域网需改服务器（当前硬编码），否则 HTTPS 证书
  有效期检查失败会报 `time_sync_failed`（不会绕过 TLS 校验）。
- `wifi_status` 不包含目标分区 label（为守 240B 预算省略）；`wifi_ota_status` 不带 URL。
- Windows 端已与 macOS 对齐：设备子菜单入口、配网模态框与 OTA 确认框均已加入，
  coordinator 同样把 `wifi_status` / `wifi_ota_status` 落到统一日志；`--control <json>` 透传仍保留。
- WPA3-SAE 已重新开启，但现场只有 transition AP 且 forcing threshold 碰到 211，实际 SAE
  握手未验；WPA2-PSK 路径已验证。企业级(WPA-Enterprise)、SoftAP 关闭（本功能只用 STA）。
  **WPA3-SAE 补测 2026-12-23 暂缓（不阻塞 OTA）；恢复条件：有 WPA3-only AP 的 SSID/密码。**
- 吞吐同链路 19–30kB/s 波动；NimBLE 放 PSRAM 后内存不再紧，但未找到可复现的提速配置。
- 未做 `ota_sha256_mismatch` 真机（完整下载 1.3MB 约 56s）；已真机验 `ota_size_mismatch`
  与 SHA 校验 host 用例 / 真实下载后 SHA 一致。`wifi_ota` 对 GitHub fallback 的 302
  没跟随（主 COS 正常）；`ota_url_fallback` 仅宜填最终 HTTPS 直链。
- 真机下载完成后未做长时间多屏切换/多 AP 兼容性/弱信号压力测试。
