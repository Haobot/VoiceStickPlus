# VoiceStick 云端反馈接口方案

> 状态：**部分实施**（客户端：Windows 端托盘右键菜单一级目录「我要反馈」已接入，位于「退出」上方，见 ee25c904 与后续菜单调整；服务端 `POST /voicestick/feedback` 路由不在本仓，待上线后联调）

## 1. 目标与推荐形态

桌面端托盘右键菜单一级目录已预留「我要反馈」入口（位于「退出」上方）。用户填写内容后，Windows 客户端向现有 VoiceStick Cloud 源站发送 HTTPS JSON 请求，接口路径固定为：

另外支持语音关键词唤醒（说「我要反馈」+ 整段口述 → LLM 梳理摘要预填输入框），行为与回退规则见 `Doc/Plan/feedback-voice-wake.md`。

```text
POST /voicestick/feedback
```

推荐直接在现有 `api.xiaozhi.me` 的 VoiceStick Cloud 服务中新增该路由，与 `/voicestick/api-key/apply` 共用域名、TLS 证书和发布链路，不另设反馈服务器，也不要求用户新增配置。客户端从现有 `voicestick_cloud_url` 推导地址，例如：

```text
wss://api.xiaozhi.me/voicestick/asr/
→ https://api.xiaozhi.me/voicestick/feedback
```

本期只接收文本反馈和最小诊断元数据，不上传语音、识别文本、配置、API Key 或 MachineGuid。若配置中已有 VoiceStick Cloud API Key，仅将其放入 HTTPS 请求的 `Authorization` 头用于鉴权，不写入反馈正文。

## 2. API 契约

### 请求

```http
POST /voicestick/feedback HTTP/1.1
Host: api.xiaozhi.me
Content-Type: application/json; charset=utf-8
Accept: application/json
Authorization: Bearer <可选的 VoiceStick Cloud API Key>
```

```json
{
  "schema_version": 1,
  "request_id": "018f3f72-91c2-7ef1-a42b-e2d36bb97cc0",
  "content": "设备连接后偶尔无法开始录音。",
  "device_id": "091C",
  "app_version": "2.4.10",
  "firmware_version": "0.5.3",
  "platform": "windows",
  "client_time": "2026-12-19T10:30:00Z"
}
```

| 字段 | 必填 | 服务端规则 |
|---|---:|---|
| `schema_version` | 是 | 当前只接受 `1`；未知版本返回 `400` |
| `request_id` | 是 | UUID 字符串；用于幂等去重，数据库建唯一索引 |
| `content` | 是 | 去首尾空白后 1–4000 字符，UTF-8 编码后最多 16000 字节 |
| `device_id` | 否 | 最大 32 字节，只用于定位设备问题 |
| `app_version` | 否 | 最大 32 字节 |
| `firmware_version` | 否 | 最大 32 字节；离线或未上报时允许空字符串 |
| `platform` | 是 | 当前为 `windows`，枚举预留 `macos` |
| `client_time` | 否 | RFC 3339 UTC 时间；仅作诊断，数据库另记服务端接收时间 |

### 成功响应

成功落库返回 `201 Created`；相同 `request_id` 的重复请求返回 `200 OK` 和首次生成的反馈 ID。客户端接受任意 `2xx`，也兼容无响应体的 `204`。

```json
{
  "id": "fb_01JYK4M8F7N9R3T5V0W2X6Z8AB",
  "status": "received"
}
```

### 失败响应

```json
{
  "error": "rate_limited",
  "message": "Too many requests. Please try again later."
}
```

| HTTP 状态 | `error` 示例 | 含义 |
|---:|---|---|
| `400` | `invalid_request` | JSON、字段类型或长度不合法 |
| `401` | `unauthorized` | 提供了 API Key 但鉴权失败；匿名通道仍可由服务端策略决定是否允许 |
| `413` | `content_too_large` | 请求体或反馈内容超限 |
| `429` | `rate_limited` | 触发限流，带 `Retry-After` 响应头 |
| `500` | `internal_error` | 服务端错误；响应不得包含堆栈、SQL 或内部地址 |

## 3. 存储与管理

### PostgreSQL 表

```sql
CREATE TABLE voicestick_feedback (
    id BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    public_id VARCHAR(32) NOT NULL UNIQUE,
    request_id UUID NOT NULL UNIQUE,
    schema_version INTEGER NOT NULL,
    content TEXT NOT NULL,
    device_id VARCHAR(32),
    app_version VARCHAR(32),
    firmware_version VARCHAR(32),
    platform VARCHAR(16) NOT NULL,
    client_time TIMESTAMPTZ,
    received_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    auth_subject VARCHAR(128),
    status VARCHAR(16) NOT NULL DEFAULT 'new',
    CHECK (char_length(content) BETWEEN 1 AND 4000)
);

CREATE INDEX idx_voicestick_feedback_received_at
    ON voicestick_feedback (received_at DESC);
CREATE INDEX idx_voicestick_feedback_device_id
    ON voicestick_feedback (device_id);
```

`public_id` 是返回给客户端的随机 ID，避免暴露自增序列；`auth_subject` 只记鉴权主体标识，不保存 API Key。`status` 初期使用 `new / triaged / resolved / closed`。

第一阶段无需开发完整管理后台：提供仅内网或管理员鉴权可访问的列表、详情和状态修改接口即可。也可在落库后异步发送飞书/邮件通知，通知失败不回滚已保存的反馈。

## 4. 安全、隐私与滥用控制

1. **仅 HTTPS**：生产环境拒绝明文 HTTP，不在日志中记录 `Authorization`、请求正文或 API Key。
2. **限流**：匿名请求按 IP 建议每小时 5 条；已鉴权请求按用户每小时 20 条；单 IP 每分钟最多 10 次尝试，防止扫接口。
3. **请求限制**：反向代理将请求体限制为 20 KB，服务端再次校验字段长度，忽略未知字段。
4. **输出编码**：后台展示反馈文本时按纯文本处理并做 HTML 转义，禁止把内容拼接进 SQL、Shell 或 Markdown HTML。
5. **权限**：提交接口只允许创建；列表、详情和状态修改必须使用独立管理员权限，不能复用匿名提交凭据。
6. **隐私**：默认不收集联系方式和完整日志。后续如需诊断日志或联系方式，应在 UI 中增加单独选项并取得用户明示同意。
7. **保留期**：建议原始反馈保存 180 天，关闭后按运营需要删除或匿名化；隐私政策中说明收集字段和用途。

## 5. 部署步骤

1. 在现有 VoiceStick Cloud 服务新增路由、参数校验、限流和数据库迁移。
2. 先部署到测试环境，用真实 HTTPS 域名验证 `201`、重复 `request_id` 的 `200`、空内容 `400`、超限 `413` 和限流 `429`。
3. 配置生产数据库迁移与备份，再发布应用服务；此改动不要求桌面端改配置或固件升级。
4. 从 Windows 客户端的托盘右键菜单一级目录打开「我要反馈」，提交一条测试内容，确认数据库、通知和客户端成功提示三方一致。
5. 上线后监控提交成功率、`4xx/5xx`、延迟和限流命中数；告警日志不得包含反馈正文。

## 6. 验收清单

- 空内容和纯空白内容不能提交。
- 中文、emoji、换行、引号和反斜杠能完整保存，不发生乱码。
- 4000 字边界可提交，超限请求被服务端拒绝。
- 同一 `request_id` 重放不会生成第二条记录。
- 网络失败或服务器未部署时，客户端明确提示失败且保留输入，不显示虚假成功。
- 成功响应后关闭输入窗口并提示成功；服务端能查到对应设备编号和版本。
- 抓包确认仅使用 HTTPS，正文不包含语音、识别文本、API Key、MachineGuid 或其他配置。
