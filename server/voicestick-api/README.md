# voicestick-api（反馈接口）

VoiceStick 云端控制面的一期实现：**只做反馈接口**（来源：[Doc/Plan/cloud-feedback-server.md](../../Doc/Plan/cloud-feedback-server.md)）。
落地方案与平台边界分析见 [Doc/Plan/cloud-backend-wechat-cloudrun-2026-12-19.md](../../Doc/Plan/cloud-backend-wechat-cloudrun-2026-12-19.md)。

- 语言/依赖：Go 1.24，标准库 `net/http` + 唯一第三方依赖 `go-sql-driver/mysql`（未引入 Web 框架，减小供应链与冷启动开销）。
- 无 MySQL 配置时自动退化为**内存存储**（仅本地开发/单测；进程重启即丢）。

## 接口

| 方法 | 路径 | 鉴权 | 说明 |
|---|---|---|---|
| POST | `/voicestick/feedback` | 可选 Bearer | 提交反馈（客户端已接入）。首次 `201`，同 `request_id` 重放 `200` |
| GET | `/voicestick/healthz` | 无 | 存活检查，`{"status":"ok"}` |
| GET | `/voicestick/admin/feedback` | 管理员 Bearer | 列表（`status`/`limit`/`cursor` 过滤与分页） |
| GET | `/voicestick/admin/feedback/{id}` | 管理员 Bearer | 详情 |
| POST | `/voicestick/admin/feedback/{id}/status` | 管理员 Bearer | 状态流转（`new`/`triaged`/`resolved`/`closed`） |

错误码与请求/响应契约严格对齐 `cloud-feedback-server.md` §2：
`400 invalid_request`、`401 unauthorized`、`413 content_too_large`、`429 rate_limited`（带 `Retry-After`）、`500 internal_error`。

## 环境变量

| 变量 | 默认 | 说明 |
|---|---|---|
| `PORT` | `80` | 监听端口，须与控制台「监听端口」一致 |
| `MYSQL_DSN` | 空 | 完整 DSN；优先级最高 |
| `MYSQL_ADDRESS` / `MYSQL_USERNAME` / `MYSQL_PASSWORD` / `MYSQL_DATABASE` | — | 未给 `MYSQL_DSN` 时用云托管内置 MySQL 注入的变量组装 |
| `ADMIN_TOKEN` | 空 | 管理员 Bearer；**为空则管理端返回 503**（关闭而非放行） |
| `AUTO_MIGRATE` | `true` | 启动时执行 `CREATE TABLE IF NOT EXISTS` |
| `TRUST_PROXY_HEADERS` | `true` | 取 `X-Forwarded-For` 首个地址作为限流 IP（云托管入口会写入真实客户端 IP） |
| `RATE_LIMIT_ANON_PER_HOUR` | `5` | 匿名每 IP 每小时条数 |
| `RATE_LIMIT_AUTH_PER_HOUR` | `20` | 已鉴权每主体每小时条数 |
| `RATE_LIMIT_ATTEMPTS_PER_MINUTE` | `10` | 每 IP 每分钟尝试次数（防扫接口） |

## 本地开发与测试

```bash
cd server/voicestick-api
go build ./...
go test ./...
PORT=8080 go run .        # 无 MySQL → 内存存储
```

冒烟（跑起来后）：

```bash
curl -sS -X POST http://127.0.0.1:8080/voicestick/feedback \
  -H 'Content-Type: application/json' \
  -d '{"schema_version":1,"request_id":"11111111-1111-4111-8111-111111111111","content":"测试反馈","platform":"windows"}'
```

## 部署（微信云托管）

1. 在云托管控制台新建服务（如 `voicestick-api`），选择「本地代码 / 自有仓库」并指向本目录（`server/voicestick-api`，内含 `Dockerfile`）。
2. 「监听端口」填 **80**（与 `PORT` 默认一致）。
3. 开启内置 MySQL，按控制台提示把 `MYSQL_ADDRESS` 等变量注入服务环境变量；`ADMIN_TOKEN` 填入强随机串。
4. 「服务设置 → 最小副本数」设为 **≥ 1**（缩容到 0 会带来冷启动延迟并影响健康检查）。
5. 绑定已 ICP 备案的自定义域名（平台边界见方案文档 §二）。
6. 部署后用 `cloud-feedback-server.md` §5 的验收步骤联调：`201`、重放 `200`、空内容 `400`、超限 `413`、限流 `429`。

## 已知限制（M1）

1. **限流是单进程内存实现**：多副本部署时每个副本各算一份配额，实际放行量约为「配额 × 副本数」。反馈接口流量极低，一期按单副本运行即可；扩容前需改为共享存储（Redis）或改由入口网关限流。
2. **不校验 API Key 有效性**：M1 无 Key 校验后端，携带 `Authorization: Bearer` 的请求一律视为已鉴权主体（按其哈希记 `auth_subject` 与配额），不返回 `401`。待密钥校验链路接入后补 `401`。
3. **不落库客户端 IP**：IP 仅用于进程内限流，不入库、不进日志。
4. `auth_subject` 存的是 API Key 的 SHA-256 前 8 字节（16 位十六进制），不是明文。
5. 保留期（建议 180 天）与异步通知（飞书/邮件）尚未实现。
