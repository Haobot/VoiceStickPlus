-- voicestick_feedback：云端反馈接口落库表（MySQL 8.0 / 云托管内置 MySQL 适配版）。
-- 语义来源：Doc/Plan/cloud-feedback-server.md §3（PostgreSQL 定义），此处做等价 MySQL 化：
--   * request_id 原为 UUID 类型 → VARCHAR(64)（Go 侧按字符串校验长度，UUID 为 36 字符）；
--   * received_at 默认值改用 CURRENT_TIMESTAMP(6)（微秒精度，与 DATETIME(6) 对齐）；
--   * CHECK 约束自 MySQL 8.0.16 起生效，用于兜底「去空白后 1–4000 字符」。
CREATE TABLE IF NOT EXISTS voicestick_feedback (
    id               BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    public_id        VARCHAR(32)     NOT NULL,
    request_id       VARCHAR(64)     NOT NULL,
    schema_version   INT             NOT NULL,
    content          TEXT            NOT NULL,
    device_id        VARCHAR(32)     NULL,
    app_version      VARCHAR(32)     NULL,
    firmware_version VARCHAR(32)     NULL,
    platform         VARCHAR(16)     NOT NULL,
    client_time      DATETIME(6)     NULL,
    received_at      DATETIME(6)     NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    auth_subject     VARCHAR(128)    NULL,
    status           VARCHAR(16)     NOT NULL DEFAULT 'new',
    PRIMARY KEY (id),
    UNIQUE KEY uniq_voicestick_feedback_public_id (public_id),
    UNIQUE KEY uniq_voicestick_feedback_request_id (request_id),
    KEY idx_voicestick_feedback_received_at (received_at DESC, id DESC),
    KEY idx_voicestick_feedback_device_id (device_id),
    CONSTRAINT chk_voicestick_feedback_content_len CHECK (CHAR_LENGTH(content) BETWEEN 1 AND 4000)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
