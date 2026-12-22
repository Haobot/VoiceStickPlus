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

这块板在全部功能就绪后只剩约 20KB 内部堆；`esp_wifi_init` 约需 45–55KB，并且 esp_wifi
必须在 UI（LVGL draw buffer）之后初始化，否则 `ui_status_init` 分不到 buffer 会
`ESP_ERROR_CHECK` abort，形成重启循环。本轮按真机日志（`heap after ui_status_init` →
`heap after voice_net_init` → `Voice Stick booted`）调过以下配置，改任何一项都要重新看这三个数：

| 配置 | 原值 | 现值 | 原因 |
| --- | --- | --- | --- |
| `CONFIG_LV_MEM_SIZE_KILOBYTES` | 64 | 16 | LVGL 内置堆是 64KB 静态 BSS；UI 余量仍够（boot 无 lv_malloc 失败） |
| `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` | 10 | 4 | 省 ~9.6KB 静态内部 RAM |
| `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` / `DYNAMIC_TX_BUFFER_NUM` | 32 / 32 | 16 / 16 | 只做配网 + 1.3MB OTA，够用 |
| `CONFIG_ESP_WIFI_RX_MGMT_BUF_NUM_DEF` / `MGMT_SBUF_NUM` | 5 / 32 | 2 / 8 | STA 管理帧缓冲够用 |
| `CONFIG_ESP_WIFI_TX_BA_WIN` / `RX_BA_WIN` | 16 / 16 | 4 / 4 | 与 4 个 static RX buffer 匹配 |
| `CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT` | y | n | 只用个人/开放网络（WPA2/WPA3-Personal） |
| `CONFIG_ESP_WIFI_SOFTAP_SUPPORT` | y | n | 只用 STA（含 `sae_pwe_h2e` 的 WPA3-Personal 仍开） |
| `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` | n | y | TLS 运行期缓冲放 PSRAM，避免占内部堆 |
| `CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN` | 16384 | 8192 | 配合 dynamic buffer 降 TLS 峰值 |

实测（最终固件）：`heap after ui_status_init: free=105327/largest=32768` →
`heap after voice_net_init: free=60147/largest=31744` → `Voice Stick booted: internal heap free=35703/largest=19456`。
`voice_net_init` 的调用点固定在 `ui_status_init` 之后（在 `app_main` 最末尾会只剩 ~21KB，
`esp_wifi_init` 报 `ESP_ERR_NO_MEM`）。曾试过 `SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`：它把
TX 改为 16 个 static + 32 个 cache buffer，占用反而更大、在 ui 之后仍失败，已回退。

## 5. 验证

- `idf.py build`（ESP-IDF 5.5.1）：通过，`voice_stick.bin` 0x1cf230 / 3MB 槽（40% 空闲）；
- `python3 firmware/components/gateway/test/run_tests.py`：8 个 host 目标全过（新 `voice_net_ota_policy`
  含真实 COS manifest 字段、URL/长度/SHA/JSON 转义正反用例；contract 样本 54 条、22 个 control）；
- `python3 tests/contract/generate_fixtures.py` + 三端契约：固件 host 通过；macOS `swift build` +
  `swift run VoiceStickTests`（PASSED 2628/2628，contract 54 样本）；Windows BLE protocol 模块用 clang++
  单独编译并跑过新控制帧/解析 smoke（整包 C++ 仍走 CI/Windows 机 ctest，本机 macOS 不可编 Win32）；
- `python3 scripts/release_guard.py`：13 项全过（protocol-events、control-frame-schema 等）；
- `python3 scripts/e2e_test/wifi_provision_ota.py --self-test`：脚本离线逻辑自测通过；
- 宿主机对 live COS：取到 manifest 2.6.0、下载 ota bin 1304016 字节，`ota_size` 与 SHA-256 均与清单一致；
- **真机 VS-53A8（USB 烧录本轮固件）**：boot 正常（含 voice_net init，30s 无 panic）；BLE 下发
  `wifi_provision` 后收到 `disabled → connecting → connecting(radio_on) → error(no_ssid)`；
  `wifi_clear` 后回 `disabled`；无凭据时 `wifi_ota` 回 `wifi_ota_status.failed/wifi_not_provisioned`；
  非 HTTPS `manifest_url` 回 `failed/invalid_manifest_url`。没有 OOM、重启或失联。
  （验证期间清除了 Wi-Fi 凭据，NVS 中无测试密码残留。）
- **未完成**：真机连真实 AP → HTTPS 拉 manifest → 下载 → SHA 校验 → 重启新版本这条全链路。
  原因：现场没有可用的 2.4GHz AP 凭据（已保存网络在 System Keychain 中且无权读取，无法创建
  临时热点），也没有可写 COS 的凭据去放一个“新版本”固件；这部分见 §6 命令，需现场补跑。

## 6. 验收操作（真机）

1. 构建并烧录：`cd firmware && source /Users/hwp/esp/v5.5.1/esp-idf/export.sh && idf.py build`，
   `python3 scripts/idf_cli.py -u --idf-path /Users/hwp/esp/v5.5.1/esp-idf`（串口烧录后按提示）。
2. 跑 `python3 scripts/e2e_test/wifi_provision_ota.py --ssid <SSID> --password <PWD>`：
   连 BLE → 发 `wifi_provision` → 等 `wifi_status.state=="connected"` → 发 `wifi_ota` →
   等 `wifi_ota_status.ota_state=="success"` → 等设备重启 → 重新订阅 `device_info` 核对
   `firmware_version == manifest.version`。
3. 失败恢复验收：传错密码看 `wifi_status.state=="error"/last_error=="auth_failed"`，再传正确凭据
   能恢复连接；让 `wifi_ota` 指向 404 清单看 `failed`，旧版本仍能启动并再次 `wifi_ota` 成功。
4. Windows 无 UI 入口时可用既有 `--control` 透传，例如：
   `VoiceStick.exe --control "{\"event\":\"wifi_provision\",\"ssid\":\"SSID\",\"password\":\"PWD\"}"`，
   随后 `VoiceStick.exe --control "{\"event\":\"wifi_ota\",\"manifest_url\":\"https://dl.davenger.cloud/firmware/latest/manifest.json\"}"`。

## 7. 已知边界

- SNTP 需要能解析/访问 `ntp.aliyun.com`；完全离线局域网需改服务器（当前硬编码），否则 HTTPS 证书
  有效期检查失败会报 `time_sync_failed`（不会绕过 TLS 校验）。
- `wifi_status` 不包含目标分区 label（为守 240B 预算省略）；`wifi_ota_status` 不带 URL。
- Windows 端目前只有既有 `--control <json>` 透传入口与 `BleProtocol` 构建器/解析器，尚未
  加托盘 UI（macOS 已加设备子菜单入口）；两端的状态日志都来自 coordinator 的统一日志。
  设备协议与自动化验收工具（`scripts/e2e_test/wifi_provision_ota.py`）已覆盖全流程。
- 真实 AP 的 WPA2/WPA3 兼容性、射频共存与 1.3MB 下载耗时按现场实测为准。WPA3-Personal（SAE）代码保留
  但本轮未连过 WPA3 AP。
- 内存收紧后 LVGL 内置堆只剩 16KB；本轮上电/屏显正常，未做长时间多屏切换压力测试。
- 真机全链路（成功连 AP → HTTPS → 重启新版本）本轮未验；`scripts/e2e_test/wifi_provision_ota.py`
  的 `--self-test` 只测纯逻辑，不替代真机。macOS 网关模式下系统 HOGP 会保留连接、设备停止广播，
  脚本优先用 CoreBluetooth `retrieveConnectedPeripheralsWithServices` 找到已连接设备再回退扫描。
