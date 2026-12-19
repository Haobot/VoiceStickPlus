# VoiceStick 后端接口落地方案（微信云托管）

> 状态：**M1 代码已落地（未上云）**——`server/voicestick-api/` 反馈接口 + 健康检查 + 管理端最小面已实现并全绿单测/本机冒烟；云端环境创建、真机联调、域名切换（清单第 1/7/8 步）待办，见文末「M1 实施记录」。2026-12-19 已确认：**本期（M1）只做反馈接口**；遥测改为分钟级批次上报；已有企业主体 + 已备案域名，走绑定自定义域名路线。输入文档：[cloud-feedback-server.md](./cloud-feedback-server.md)（反馈接口，客户端已接入）、[cloud-device-management-backend-plan.md](./cloud-device-management-backend-plan.md)（设备管理后台，未实施）。本文只回答一个问题：**把这两份方案的后端放到「微信云托管」上，哪些能做、怎么做、哪些做不了、怎么绕。**

## 一、结论先行

| 能力 | 云托管可行性 | 说明 |
|---|---|---|
| 反馈接口 `POST /voicestick/feedback` | ✅ 完全可行 | 低频 HTTPS + 幂等 + 限流，云托管典型场景 |
| 管理后台 API（列表/详情/趋势/活动/导出/SSE） | ✅ 可行 | SSE 走长连接 HTTP，量级低；导出文件走 COS |
| 设备台账 + 当前状态（控制面数据） | ✅ 可行 | 云托管内置 MySQL 足够 |
| **10 万设备 WSS 长连接网关 + 1 万条/秒心跳 + 12 万连接压测** | ❌ **不可行** | 见 §二，是**平台硬边界**而非配置问题 |
| Kafka 削峰、ClickHouse 历史库 | ⚠️ 云托管不提供 | 只能 VPC 内网互联腾讯云 CKafka / 数仓，或自建 |

**因此推荐：云托管作为控制面（反馈 + 管理后台 + 设备台账）的一期落点，数据面（高频遥测）先降级为 HTTPS 批量上报，规模上来后再按 §五 迁到腾讯云原生。**

### 本期范围决策（2026-12-19 已确认）

1. **一期只做反馈接口**：云托管环境 + `POST /voicestick/feedback` + 管理端最小列表/详情。设备台账（M2 起）延后，见 §六。
2. **遥测形态**：接受把「10 秒心跳」放宽为「60~300 秒批次上报 + 变化即时上报」（M2 生效），因此云托管可长期承载遥测链路。
3. **域名与主体**：已有企业主体 + 已备案域名 → 走 §四.2 选项 1（绑定自定义域名到云托管），客户端只需同步默认 URL，代码零改动。

## 二、云托管的能力与硬边界（已核实的证据）

### 可用能力

- 任意语言容器化部署（Java/PHP/NodeJS/Python/Go…），需 Dockerfile，监听端口须与控制台一致。
- **支持 WebSocket**：官方提供容器版与函数版 WebSocket 示例，默认域名把 `https://` 换成 `wss://` 即可（浏览器/Node 客户端均有示例）。
- 内置 MySQL，数据库规格自动弹性伸缩，无需手动指定。
- 服务内支持**定时触发**（定时执行命令或访问 URL）→ 可替代离线判定/retention 的独立调度。
- 支持 VPC / 内网互联与腾讯云其他资源打通（也支持云联网跨地域、跨账号）。
- 可按量计费（精确到秒 / 100 毫秒），首个环境赠 3 个月免费额度；**2026-12-21 起流水线构建开始计费**。
- 自定义域名支持绑定（HTTP/HTTPS，默认 HTTPS），也可直接用系统分配的默认公网域名。

### 硬边界（决定架构的部分）

| 限制 | 数值 | 影响 |
|---|---|---|
| **单环境总实例数上限** | **28 个，官方注明「不可特殊申请」** | 直接封死 10 万长连接网关的横向扩展空间 |
| **单环境下所有服务 QPS 上限** | **500，超出需工单特殊申请** | 1 万条/秒心跳（=1 万 QPS 量级）不可谈判 |
| 服务副本数 | 最小 0（30 分钟无流量缩容到 0）、最大 50 | 缩容到 0 有冷启动延迟，请求型服务须 min ≥ 1 |
| 每个小程序/公众号账号 | 最多 3 个环境，仅第 1 个有免费额度 | 环境规划需一次想清楚（dev/prod 分开） |
| 自定义域名 | 必须已 ICP 备案 | 无备案域名只能用默认域名 |
| 环境主体 | 依托「小程序/公众号」主体建立腾讯云账号 | 需有可用的小程序或公众号（企业主体更顺） |

> 为什么 28 实例能放 10 万连接却不能做：即便按 4 万连接/实例估算，28 × 4 万 = 112 万"理论够"，但这是**满负荷、零余量、零故障冗余**的状态；而原方案要求的 12 万连接压测本身就要 3 个以上 4 万连接实例，且**无任何扩容空间**、无法多可用区冗余。叠加 500 QPS 的 **HTTP 入口上限**，把心跳当 HTTP 请求发（10 万设备 / 10 秒 = 1 万 QPS）直接超限 20 倍。结论：云托管不能承载原方案的数据面。

## 三、需求拆解（两份文档提炼）

| # | 需求 | 来源 | 调用方 | 频度 | 关键约束 |
|---|---|---|---|---|---|
| R1 | `POST /voicestick/feedback` 提交反馈 | cloud-feedback-server §2 | Windows 桌面端（已接入） | 极低 | 幂等（`request_id` 唯一）、1–4000 字、匿名限流、仅 HTTPS |
| R2 | 反馈后台（列表/详情/状态流转） | cloud-feedback-server §3 | 管理员 | 极低 | 独立管理员鉴权，非匿名凭据 |
| R3 | 设备注册 / 绑定校验 | backend-plan §二.2 | 桌面端 Cloud Connector | 一次性 | 安装实例凭据（设备证明仍是 backlog C7b） |
| R4 | 设备状态上报（连接、版本、电量、快照） | backend-plan §三.3 | 桌面端 | 高频 | 需 `source_timestamp`、`snapshot_seq`、乱序处理 |
| R5 | 活动事件上报（白名单 + 脱敏摘要） | backend-plan §三.3 | 桌面端 | 中频 | `event_id` 去重、本地有界队列、不缓存音频/文本 |
| R6 | 设备列表/详情/趋势/活动时间线 API | backend-plan §三.1/§三.2 | 管理前端 | 中频 | 租户隔离、游标分页、语义版本排序、陈旧标记 |
| R7 | 实时推送（SSE） | backend-plan §二.2/§三.1 | 管理前端 | 长连接 | 1 秒合并变更、断线降级 15 秒轮询 |
| R8 | 离线判定 / retention / 归档 | backend-plan §二.2 | 调度 | 定时 | 不逐条入历史库 |
| R9 | 权限（RBAC + 租户 + 设备组）、审计 | backend-plan §五 | 管理员 | 低 | 服务端强制，越权测试 |
| R10 | 导出（COS 签名 URL） | backend-plan §七.1 | 管理员 | 低 | 短期签名、不开放公共读 |

**关键取舍**：R1/R2/R6/R7/R9/R10 是控制面（低频、HTTP、可缓存）→ 云托管友好；R4/R5/R8 的量级取决于上报形态（见 §四.1）；R3 需与客户端 Cloud Connector 一起设计。

## 四、方案设计

### 1. 目标架构（全部落在云托管；**M1 只实现反馈相关部分**，标 Ⓜ︎ 的为延后）

```text
Windows/macOS 桌面端
  ├─ 反馈（已有客户端，M1）──────────────────┐
  └─ Ⓜ︎ 遥测批次（每 60~300s 聚合一次 HTTPS POST）│
                                             ▼
                            微信云托管服务 voicestick-api（Go，标准库 net/http）
                            ├─ /voicestick/feedback         (R1，M1)
                            ├─ /voicestick/api-key/apply    (现有契约，同主机，M1 可保留)
                            ├─ /voicestick/v1/telemetry/batch (R3/R4/R5，Ⓜ︎)
                            ├─ /voicestick/v1/devices[...]  (R6，Ⓜ︎)
                            ├─ /voicestick/v1/admin/...     (R2/R9，M1 仅最小列表/详情)
                            └─ /voicestick/v1/stream        (R7 SSE，Ⓜ︎)
                                   │              │
                          云托管 MySQL      定时任务（云托管定时触发，R8 Ⓜ︎）
                                   │
                            COS（导出/归档，签名 URL，R10 Ⓜ︎）
管理前端 Vue3（静态）→ 云托管静态托管 或 COS + CDN（复用现有 COS 体系）
```

#### 上报形态：把「10 秒心跳」改成「批次上报」（M2 生效的核心设计变更）

原方案 §三.3 的「每 10 秒轻量心跳」在云托管上是 1 万 QPS 量级，超平台上限 20 倍。M2 落地时改为：

| 数据 | M2 策略 | 对原方案的偏离 |
|---|---|---|
| 保活/当前状态 | **60~300 秒一次 HTTPS 批次上报**（含快照 + 变化的电量/版本 + `source_timestamp`） | 在线判定改用「最近 N 分钟有上报 + 桌面端 BLE 连接状态」——原方案 §一.2 本就是联合判定，语义可保留 |
| 连接/断开、版本变化、错误 | 变化时**立即**上报（单条 POST），做本地合并限频 | 与原方案一致 |
| 活动事件 | 事件产生后进有界队列，随批次或立即上报（保留原 `event_id` 重发） | 与原方案一致，仅传输载体从 WSS 帧改为批次数组 |

容量核算：10 万设备 / 300 秒 = **333 QPS**（贴近 500 上限，需工单提额或按租户分区）；/ 60 秒 = 1667 QPS（**需提额**）；M2 起步规模（数千~2 万设备）下 17~67 QPS，**无压力**。

#### 服务与依赖选型

| 组件 | 选择（M1 起） | 依据 |
|---|---|---|
| 运行时 | Go + 标准库 `net/http`（M1 实做时定，未引入 Gin），单服务多路由 | 云托管支持 Go；冷启动快；唯一第三方依赖是 MySQL 驱动，供应链面更小 |
| 数据库 | 云托管内置 MySQL（自动弹性） | 免运维，够控制面用；表结构沿用 backend-plan §四 |
| 缓存 | 一期可省略；需要时 VPC 内网互联腾讯云 Redis（**云托管是否提供内置 Redis 需确认**） | 控制面 TTL 短缓存，甚至直接用 MySQL |
| 队列 | 一期省略（批次上报 + 事务写入） | 控制面量级无需 Kafka；二期数据面再引入 |
| 文件 | COS（导出、归档），签名 URL | 复用现有 `Doc/Ref/cos-distribution.md` 体系 |
| 前端 | Vue3 + TS + Vite + Element Plus + ECharts（与原方案一致），构建产物进静态托管 | 与现有网站技术栈一致 |
| SSE | 云托管原生支持（长连接 HTTP）；1 秒合并变更 | 规避 500 QPS：SSE 是长连接，不是高频请求 |

### 2. 域名与客户端配合（最容易踩坑的地方）

客户端**不是**硬编码主机，而是从 `voicestick_cloud_url` 推导 API 地址：

- Windows：`VoiceStickCloudApiUrl()` 取 WSS URL 的 scheme/host，再拼 `api_path`，见 [voice_stick_cloud_api_win.h](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/windows/src/voice_stick_cloud_api_win.h#L33-L43)；反馈打 `/voicestick/feedback`，见 [voice_stick_cloud_api_win.cc](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/windows/src/voice_stick_cloud_api_win.cc#L278)。
- macOS：`applyURL(from:)` 把路径改成 `/voicestick/api-key/apply`，见 [VoiceStickCloudAPI.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickApp/VoiceStickCloudAPI.swift#L69-L87)。
- 当前默认值：`wss://api.xiaozhi.me/voicestick/asr/`，见 [AppConfig.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/AppConfig.swift#L116)。

**已定：走选项 1（绑定自定义域名到云托管）。** 三种选择留档备查：

1. **绑定自定义域名到云托管**（已选，需已备案域名）：只改 `voicestick_cloud_url` 默认值，客户端代码零改动。
2. **直接用云托管默认域名**（`wss://<env>-<svc>.ap-shanghai.run.tcloudbase.com`）：零域名成本，但形态不美观，且默认域名可否长期承载生产流量需与腾讯云确认。
3. **继续沿用 `api.xiaozhi.me`**：仅在该域名归属本项目、且现有服务可反代到云托管时才成立——**归属与现状需先确认**（原反馈方案默认走这条路）。

**切换域名时需同步的 8 个位置（M1 落地清单第 8 步）**：

| 位置 | 现值 |
|---|---|
| macOS 默认值 [AppConfig.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/AppConfig.swift#L116) | `wss://api.xiaozhi.me/voicestick/asr/` |
| macOS 示例 [config.example.toml](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Config/config.example.toml#L9) | 同上 |
| Windows 默认值 [app_config.h](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/windows/src/app_config.h#L343) | 同上 |
| Windows 模板 `desktop/windows/resources/config.template.toml` | 同上 |
| 便携包 [package-portable.ps1](file:///Users/hwp/Dev/DVG/VoiceStickPlus/scripts/package-portable.ps1#L70) | 同上 |
| 协议文档 [protocol.md](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Ref/protocol.md#L805) | 同上 |
| 配置文档 `Doc/Ref/desktop-config.md` | 同上 |
| README 双语 | 同上 |

> 注意：只换域名时 `/voicestick/api-key/apply`、`/voicestick/asr/`（ASR 中继）也随主机一起迁移。若 ASR 中继仍留在原服务，则**新域名只承载 `/voicestick/feedback`**，客户端 `voicestick_cloud_url` 就不能整体替换——需要在客户端支持「API 主机与 ASR 主机分离」，或让新域名反代回原 ASR 服务。**这是 M1 必须先定的一处**（推荐：新域名做全量 `/voicestick/*` 反代，客户端零改动）。

客户端超时是 `5s 连接 / 5s 发送 / 5s 接收 / 10s 总计`（[voice_stick_cloud_api_win.cc](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/windows/src/voice_stick_cloud_api_win.cc#L167)）→ **服务端接口 P99 必须远低于 10 秒**，且必须 min 副本 ≥ 1（否则缩容到 0 的冷启动直接超时）。

### 3. 数据模型（**M1 只建反馈表 + 管理端最小表**，其余为 M2/M3 范围）

直接沿用 backend-plan §四。M1 只建 `voicestick_feedback`（照抄 cloud-feedback-server §3 的 DDL）+ 管理员/审计最小表；以下设备相关表为 M2 起范围：

- `device_base`（设备档案 + `enrollment_key_fingerprint`）
- `device_current`（当前状态，含 `cloud_online`、`local_link_state`、`battery_pct`、`battery_source_at`、`firmware_version_sort`、`last_heartbeat_at`、`snapshot_seq`）
- `activity_log`（M2/M3 放 MySQL，按上述排序键建索引；规模化后再迁 ClickHouse）
- `status_history`（只记变化点 + 5 分钟基准采样）
- 租户/用户/角色/设备组授权表 + 审计表（M1 只建管理员与审计最小表）

### 4. 安全与合规（沿用两份文档，补云托管特有项）

- 反馈限流：匿名按 IP（**客户端真实 IP 的取值头需实测**：公网访问下看 `X-Forwarded-For`，微信链路下有 `X-WX-*` 系列头）；单 IP 每分钟 10 次尝试。
- 日志不得包含 `Authorization`、反馈正文、API Key；集成测试与 E2E 坚持「无凭据/无设备即 SKIP」，不 mock 真实链路。
- 云托管公网访问默认开启即对外，**必须**在网关层做鉴权（管理端）+ 限流（匿名反馈）。
- 环境隔离：dev / prod 独立环境（账号上限 3 个环境，规划时预留）。

## 五、规模化路径（哪天要做 10 万设备）

一期控制面代码与契约**不要与云托管强耦合**（只用标准 HTTP/JSON + MySQL，不依赖云托管专有调用协议），这样二期可按需迁移：

| 阶段 | 设备接入 | 控制面 | 触发条件 |
|---|---|---|---|
| 一期 | 云托管 HTTPS 批次上报 | 云托管 | 现在 |
| 二期 A | 云托管 + WSS（仅作事件通道，规模 ≤ 数千连接，**需先实测 WS 空闲/时长限制与单实例连接数**） | 云托管 | 需要秒级事件推送 |
| 二期 B | 腾讯云原生：CLB + TKE/容器 + CKafka 削峰 | 云托管保留管理后台，或整体迁 TKE | 设备数 > 数万 / 需要 1 万条每秒 |
| 三期 | CKafka + 消费服务 + ClickHouse（或云数仓）+ TDSQL-C/PostgreSQL + Redis | 自建或 TKE | 需要原方案 §五 的 12 万连接、4 万条/秒验收 |

也就是说：**原方案 §五/§八 的容量验收目标，只能在二期 B/三期 达成；一期验收指标必须重写**（见 §六）。

## 六、里程碑与验收

**当前只做 M1（反馈接口）**，M2 起全部延后、待重新确认后再开工。

| 里程碑 | 交付物 | 退出标准 | 状态 |
|---|---|---|---|
| **M1 反馈接口上线** | 云托管环境 + 服务骨架 + `/voicestick/feedback` + 幂等 + 限流 + 管理端最小列表/详情 | Windows 客户端「我要反馈」全链路真机通过；重复 `request_id` 只落一条；空内容 400 / 超限 413 / 限流 429 均验证；抓包确认仅 HTTPS 且正文无隐私字段 | **本期** |
| M2 设备台账 | 注册接口 + 批次上报接口 + `device_base`/`device_current` + 列表/详情 API + Cloud Connector 最小实现（双端） | 双端真实设备能注册并上报；断线重连不重复注册；乱序/陈旧数据展示正确（保留最后已知值 + 「最后上报时间」） | 延后 |
| M3 管理功能 | 筛选排序、活动时间线、趋势图、SSE、RBAC、审计、COS 导出、定时任务（离线判定/retention） | 跨租户与越权测试通过；SSE 断线降级轮询生效；导出仅签名 URL | 延后 |
| M4 规模化评审 | 压测报告（云托管实例/QPS/连接水位）+ 迁移决策 | 明确二期 B/三期是否启动；若继续云托管，需已拿到 QPS 提额 | 延后 |

### M1 落地清单（可直接执行）

1. **环境与账号**：用企业主体小程序/公众号创建云托管环境（prod + dev，账号上限 3 个，仅第 1 个有 3 个月免费额度）；绑定腾讯云账号；开通公网访问；记录环境 ID 与默认域名。
2. **代码落位**：本仓新增 `server/voicestick-api/`（Go + 标准库 `net/http`，与本文档同仓便于契约同步），含 `Dockerfile`、`.dockerignore`、`README`（部署命令）。若后端最终变大再拆独立仓。
3. **服务骨架**：监听端口与控制台一致；`GET /voicestick/healthz` 供健康检查；DB 连接串走环境变量/云托管环境变量，不入仓；日志统一 JSON、**禁止**输出 `Authorization` 与正文。
4. **数据库**：按 cloud-feedback-server §3 建 `voicestick_feedback`（`request_id` 唯一索引 + `public_id` 唯一 + `received_at` 索引），加版本化迁移表；云托管内置 MySQL 直接连（内网），不做公网暴露。
5. **接口实现**（照抄 cloud-feedback-server §2 契约）：字段校验（`schema_version=1`、内容去空白后 1–4000 字、UTF-8 ≤ 16000 字节）、幂等（首次 201 / 重复 200 且返回首次 ID）、错误码（400/401/413/429/500，500 不吐堆栈）、限流（匿名 5 条/时/IP、鉴权 20 条/时/用户、单 IP 10 次/分）、请求体上限 20 KB；P95 < 500ms。
6. **管理端最小面**：独立管理员凭据（不复用匿名提交通道）；反馈列表/详情/状态流转（`new/triaged/resolved/closed`）；文本按纯文本 + HTML 转义展示。
7. **客户端联调**：真机跑 Windows「我要反馈」，逐项验证 201 / 重复 200 / 空内容 400 / 超限 413 / 限流 429 / 服务不可达时明确失败且保留输入；抓包确认仅 HTTPS、正文无语音/识别文本/API Key/MachineGuid。
8. **域名切换**（可后置到 M1 尾段）：按 §四.2 的 8 处同步默认 URL；**必须先定 ASR 中继归属**（新域名是否反代 `/voicestick/asr/`）；注意**存量用户 `config.toml` 已被写入旧 URL，改默认值不会覆盖它**——要么新域名全量反代 `/voicestick/*`（客户端零改动，推荐），要么在桌面端加一次性迁移。

### M1 实施记录（2026-12-19）

已落地 `server/voicestick-api/`（Go 1.24 + 标准库 `net/http` + `go-sql-driver/mysql`）：

- 路由：`POST /voicestick/feedback`、`GET /voicestick/healthz`、`GET /voicestick/admin/feedback`（列表，游标分页）、`GET /voicestick/admin/feedback/{id}`、`POST /voicestick/admin/feedback/{id}/status`。
- 契约（对齐 cloud-feedback-server §2）：`400/401/413/429/500` 与 `429` 带 `Retry-After`；`request_id` 幂等（首次 `201` / 重放 `200` 且返回首次 ID）；请求体 20 KB 上限；内容去空白后 1–4000 字且 UTF-8 ≤ 16000 字节。
- 限流：进程内滑动窗口（匿名 5 条/时/IP、鉴权 20 条/时/主体、单 IP 10 次/分），可用 `RATE_LIMIT_*` 覆盖；**重放不消耗配额**（配额满时先按 `request_id` 查一次，命中即返回首次 ID）。
- 迁移：`migrations/001_voicestick_feedback.sql`（`go:embed` 执行，`CREATE TABLE IF NOT EXISTS` 单语句）。
- 验证：`go vet ./...` + `go test -race ./...` 全绿；本机冒烟实测 `healthz=200` / 首次 `201` / 重放 `200`（同 ID）/ 空内容 `400` / 管理端无凭据 `401` / 带凭据列表 `200`。

与清单的 3 处偏差（已在 `README.md`「已知限制」记录）：

1. 清单第 4 步的「版本化迁移表」未做——一期只有 1 张表，用 `CREATE TABLE IF NOT EXISTS` + `go:embed` 保证代码与 DDL 不漂移；表结构超过 1 张再引入版本化迁移。
2. 清单第 5 步的 `401`：M1 无 API Key 校验后端，携带 `Authorization: Bearer` 的请求一律按已鉴权处理（只记其 SHA-256 前 8 字节为 `auth_subject` 并给更高配额），**不返回 401**；待密钥校验链路接入后补齐。
3. 限流是单进程内存实现，多副本部署时实际放行量 ≈ 配额 × 副本数 → 一期按单副本运行，扩容前改共享存储或入口网关限流。

未做（需云环境 / 真机）：清单第 1 步（云托管环境与账号）、第 7 步（Windows 真机联调）、第 8 步（域名切换）。
未验证：本机无 `docker`，`Dockerfile` 镜像构建未在本地跑通，需在云托管控制台构建时确认。

### 一期验收（替代原方案 §五 的容量项）

- 反馈接口：100% 幂等，限流生效，P95 < 500ms，无隐私字段上云。
- 云托管侧：常驻 min 副本 ≥ 1（避免冷启动超客户端 10 秒超时）；实例水位与 QPS 有充足余量、无 5xx。
- 降级：云端不可用时桌面端本地语音输入与其它本地功能完全不受影响。

## 七、待确认前置条件

已具备：企业主体、已备案域名。仍需确认/实测：

1. **域名具体取值与 ASR 中继归属**（决定 §四.2 是「整体迁移」还是「新域名只承载 feedback」）。
2. **管理端登录方式**：微信扫码（云托管生态天然支持）还是接现有 OIDC/企业身份源；仅内网可达 + 独立凭据是 M1 的最小可接受形态。
3. **实测项**（云托管官方文档未明确）：
   - 客户端真实 IP 的取值头，用于反馈限流；
   - 云托管 MySQL 的规格/上限与实际 QPS 表现；
   - 云托管是否提供内置 Redis（还是必须内网互联腾讯云 Redis）；
   - 公网访问下 WebSocket 是否有空闲/连接时长上限、单实例可承载长连接数（**仅 M2 若走 WS 才需要**，见 §五 二期 A）。
4. **代码落位**：已定 —— 后端进本仓 `server/voicestick-api/`（M1 已落地）。


## 参考来源

- 微信云托管产品页：https://cloud.weixin.qq.com/
- 环境创建和管理（28 实例 / 500 QPS / 3 环境 / 免费额度）：https://developers.weixin.qq.com/miniprogram/dev/wxcloudservice/wxcloudrun/src/guide/env/
- 服务设置（副本数 0–50、缩容到 0 规则、扩缩容条件）：https://developers.weixin.qq.com/minigame/dev/wxcloudrun/src/guide/service/pipeline.html
- 云托管概念说明（副本数上限 50、冷却 15 秒）：https://developers.weixin.qq.com/minigame/dev/wxcloud/guide/container/concept.html
- WebSocket 用法（容器/函数云托管 + 默认域名 wss://）：https://docs.cloudbase.net/run/develop/access/websocket
- 自定义域名（需备案）：https://cloud.tencent.com/developer/article/1866155
- 产品定价（按量计费、免费额度、增值服务）：https://developers.weixin.qq.com/miniprogram/dev/wxcloudservice/wxcloudrun/src/Billing/price
- 方案调研指南（VPC/内网互联、云联网）：https://developers.weixin.qq.com/minigame/dev/wxcloudrun/src/quickstart/plan/
