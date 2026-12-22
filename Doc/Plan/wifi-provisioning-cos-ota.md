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

### 4.4 内部 RAM 预算（2026-12-22 真机实测，必须保留）

这台 Stick S3 在全部功能就绪后内部堆余量很小（原固件约 20KB）；`esp_wifi_init` 本身要
占用几十 KB，且必须等 UI/LVGL draw buffer 先分配完，否则 `ui_status_init()` 会因为
`ESP_ERR_NO_MEM` 走 `ESP_ERROR_CHECK` abort，形成重启循环（本轮实测过）。按真机串口日志
`heap after ui_status_init` → `heap after voice_net_init` → `Voice Stick booted` 逐项调过：

| 配置 | 原值 | 最终值 | 原因 |
| --- | --- | --- | --- |
| LVGL malloc | builtin（`LV_MEM_SIZE_KILOBYTES=64` 静态 BSS） | `CONFIG_LV_USE_CLIB_MALLOC=y`（CLIB） | 64KB 静态堆太贵；内置 16KB 时实测 `lv_mem_monitor` used≈7964，改 CLIB 把它放堆上。16KB builtin 也能 boot，但 CLIB 多点弹性 |
| `ESP_WIFI_STATIC_RX_BUFFER_NUM` | 10 | 4 | 省约 9.6KB |
| `ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` / `DYNAMIC_TX_BUFFER_NUM` | 32 / 32 | 8 / 8 | 只用配网 + 单条 HTTPS OTA 流，够用 |
| `ESP_WIFI_RX_MGMT_BUF_NUM_DEF` / `MGMT_SBUF_NUM` | 5 / 32 | 2 / 8 | 管理帧缓冲 |
| `ESP_WIFI_TX_BA_WIN` / `RX_BA_WIN` | 16 / 16 | 4 / 4 | 与 4 个 static RX buffer 匹配 |
| `ESP_WIFI_ENTERPRISE_SUPPORT` | y | n | 仅个人/开放网络 |
| `ESP_WIFI_SOFTAP_SUPPORT` | y | n | 仅 STA |
| `ESP_WIFI_ENABLE_WPA3_SAE` / SAE_PK / SAE_H2E / WPA3_OWE | y | n | 现场 AP 是 WPA2-PSK；省 SAE 表。**代价：WPA3 未再验证** |
| `LWIP_TCP_WND_DEFAULT` / `TCP_SND_BUF_DEFAULT` | 65535 / 65535 | 16384 / 16384 | 单个 OTA 连接的 lwIP 接收/发送缓冲 |
| `MBEDTLS_EXTERNAL_MEM_ALLOC` | n | y | mbedTLS 动态内存优先 PSRAM |
| `MBEDTLS_SSL_IN_CONTENT_LEN` | 16384 | **16384** | 曾试 8192：第二次 TLS 握手报 `-0x7200 MBEDTLS_ERR_SSL_INVALID_RECORD`，恢复 16384 后成功，**不能再降** |

最终 boot 实测（约值，随 UI 动态分配小幅波动）：`heap after ui_status_init: free=113107/largest=40960`
→ `heap after voice_net_init: free=71007/largest=31744` → `Voice Stick booted: free≈46.6KB`。
`voice_net_init` 的调用点固定在 `ui_status_init` 之后。另试过 `SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`：
它强制把 TX 改成 16 个 static + 32 个 cache buffer，占用反而更大、在 ui 之后仍失败，已回退不用。

**OTA 的第二个 TLS 连接是内存最紧的点**。原实现把 8KB 的 manifest 文本缓冲保留到 task 结束；
解析完 manifest 立刻 `free(manifest_buf)` 后再打开镜像 HTTPS 连接（成功那次：after manifest
`int=35531 largest=11776` → fetch_headers 后 25KB）。不释放时观察过 mbedTLS read error。
最终成功的 COS 2.6.0（1,304,016B，约 65s）与 jsDelivr 2.6.1（1,870,976B，约 288s）实测通过。

## 5. 验证（2026-12-22，真机 VS-53A8 + 宿主机）

- `idf.py build`（ESP-IDF 5.5.1）：通过，`voice_stick.bin` 0x1c8bd0 / 3MB 槽（41% 空闲）。
- `python3 firmware/components/gateway/test/run_tests.py`：8 个 host 目标全过（`voice_net_ota_policy`
  含真实 COS manifest 字段、URL/长度/SHA/JSON 转义正反用例；contract 54 样本 / 22 control）。
- `swift build` + `swift run VoiceStickTests`：`PASSED 2628/2628`，contract 54 样本；
  Windows BLE protocol 模块 `clang++` 编译 + 独立 smoke 通过（整包 Windows ctest 不在本机）。
- `python3 scripts/release_guard.py`：13 项全过；`wifi_provision_ota.py --self-test`：ALL PASS。
- 宿主 live COS：取到 manifest 2.6.0、ota bin 1,304,016B，size/SHA-256 与清单一致。
- **真机配网成功**：BLE `wifi_provision` (2.4GHz SSID `newhome_iot`) → `wifi_status.state="connected"`，
  IP 192.168.3.199，RSSI -53…-64；脚本退出码 0。把 SSID 误写为带连字符的 `newhome-iot` 时
  正确收到 `error/no_ssid`（配网失败路径）。
- **真机 COS OTA（默认清单，2.6.0 同版本重装）**：默认 manifest → HTTPS 证书校验证书
  → ota_url 1,304,016B 进度 5%…100% → SHA-256 校验通过 → 写 ota_1 → `ota_state=success`
  → 重启加载 `partition offset 0x310000`、`App version: 2.6.0`。确认默认 COS 成功路径。
  （首次脚本返回 4：macOS 复用完重启前缓存的 CBPeripheral 导致重连失败；已修脚本的
  connected-peripheral 重置与重试，随后 2.6.1 路径脚本完整通过。）
- **真机新版本 OTA（2.6.1）**：COS latest 仍是 2.6.0 且本机无 COS 写凭据，故临时把
  `VERSION`/`firmware/version.txt` 改 2.6.1 构建，将 bin+manifest 放到临时 GitHub 分支
  用 jsDelivr HTTPS 托管，再用 `wifi_ota.manifest_url` 指定：下载 1,870,976B → 进度 5%…100%
  → `success` → 重启 App version 2.6.1 → 脚本重连读 `device_info.firmware_version="2.6.1"`，
  输出 `ACCEPTED ... new version (2.6.1)`，退出码 0。**“新版本”这轮是通过 manifest_url
  指定的替代 HTTPS 源；COS 路径由上一项默认清单同版本 OTA 单独验证**。临时分支已删除。
- **真机失败保持**：用 `ota_size=12345`（实际 1,870,976）的 manifest 触发：进度到 99% 后
  `wifi_ota_status.failed/ota_size_mismatch`，`esp_ota_abort`，不 `set_boot_partition`；
  重新 BLE 连接读 `device_info=2.6.1`，设备仍可操作。另验证过 `no_ssid` → `wifi_clear` →
  `disabled`、无凭据 `wifi_ota` → `wifi_not_provisioned`、非 HTTPS URL →
  `invalid_manifest_url`；开发过程中多次失败后重发成功。
- 吞吐：本轮收紧缓冲后 COS 1.3MB 约 65s、jsDelivr 1.87MB 约 288s。能通过验收但明显偏慢，
  后续可在内存允许时调大 RX buffer / BA / TCP window 或用更多 PSRAM 缓冲。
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
4. Windows 无 UI 入口时可用既有 `--control` 透传，例如：
   `VoiceStick.exe --control "{\"event\":\"wifi_provision\",\"ssid\":\"SSID\",\"password\":\"PWD\"}"`，
   随后 `VoiceStick.exe --control "{\"event\":\"wifi_ota\",\"manifest_url\":\"https://dl.davenger.cloud/firmware/latest/manifest.json\"}"`。

## 7. 已知边界

- SNTP 需要能解析/访问 `ntp.aliyun.com`；完全离线局域网需改服务器（当前硬编码），否则 HTTPS 证书
  有效期检查失败会报 `time_sync_failed`（不会绕过 TLS 校验）。
- `wifi_status` 不包含目标分区 label（为守 240B 预算省略）；`wifi_ota_status` 不带 URL。
- Windows 端目前只有既有 `--control <json>` 透传入口与 `BleProtocol` 构建器/解析器，尚未
  加托盘 UI（macOS 已加设备子菜单入口）；两端的状态日志都来自 coordinator 的统一日志。
- 本轮现场 AP 是 WPA2-PSK；为省内部 RAM 关闭了 WPA3-SAE，故 WPA3 AP 未验证。企业级
  (WPA-Enterprise)、SoftAP 也已关闭（本功能只用 STA）。
- 小缓冲/小 TCP 窗口换来了 RAM，代价是 OTA 吞吐偏低（见 §5）；后续可在确认内存余量后调大。
- 未做 `ota_sha256_mismatch` 真机（同版本完整下载 1.3MB 耗时 65s）；已真机验 `ota_size_mismatch`
  与 SHA 校验逻辑的 host 用例 / 真实下载后 SHA 一致。`wifi_ota` 对 GitHub fallback 的 302
  没跟随（主 COS 正常）；`ota_url_fallback` 仅宜填最终 HTTPS 直链。
- 真机下载完成后未做长时间多屏切换/多 AP 兼容性/弱信号压力测试。
