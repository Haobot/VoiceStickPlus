package main

import (
	"fmt"
	"log/slog"
	"os"
	"strconv"
	"strings"
	"time"
)

// Config 全部来自环境变量，便于微信云托管「服务设置 → 环境变量」注入。
// 生产环境不落任何凭据到仓库；本地未配置 MySQL 时退化为内存存储，只用于开发与测试。
type Config struct {
	Port              int
	MySQLDSN          string
	AdminToken        string
	AutoMigrate       bool
	TrustProxyHeaders bool
	AnonPerHour       int
	AuthPerHour       int
	AttemptsPerMinute int
	ShutdownTimeout   time.Duration
}

func loadConfig() Config {
	cfg := Config{
		Port:              envInt("PORT", 80),
		MySQLDSN:          mysqlDSNFromEnv(),
		AdminToken:        strings.TrimSpace(os.Getenv("ADMIN_TOKEN")),
		AutoMigrate:       envBool("AUTO_MIGRATE", true),
		TrustProxyHeaders: envBool("TRUST_PROXY_HEADERS", true),
		AnonPerHour:       envInt("RATE_LIMIT_ANON_PER_HOUR", 5),
		AuthPerHour:       envInt("RATE_LIMIT_AUTH_PER_HOUR", 20),
		AttemptsPerMinute: envInt("RATE_LIMIT_ATTEMPTS_PER_MINUTE", 10),
		ShutdownTimeout:   10 * time.Second,
	}
	return cfg
}

// mysqlDSNFromEnv 优先使用完整 DSN；否则按微信云托管内置 MySQL 注入的
// MYSQL_ADDRESS / MYSQL_USERNAME / MYSQL_PASSWORD / MYSQL_DATABASE 组装。
func mysqlDSNFromEnv() string {
	if dsn := strings.TrimSpace(os.Getenv("MYSQL_DSN")); dsn != "" {
		return dsn
	}
	address := strings.TrimSpace(os.Getenv("MYSQL_ADDRESS"))
	if address == "" {
		return ""
	}
	user := os.Getenv("MYSQL_USERNAME")
	password := os.Getenv("MYSQL_PASSWORD")
	database := strings.TrimSpace(os.Getenv("MYSQL_DATABASE"))
	if database == "" {
		database = "voicestick"
	}
	return fmt.Sprintf("%s:%s@tcp(%s)/%s?charset=utf8mb4&parseTime=true&loc=UTC&timeout=5s",
		user, password, address, database)
}

func envInt(key string, fallback int) int {
	value := strings.TrimSpace(os.Getenv(key))
	if value == "" {
		return fallback
	}
	parsed, err := strconv.Atoi(value)
	if err != nil {
		slog.Warn("invalid integer env var; using default", "key", key, "value", value, "default", fallback)
		return fallback
	}
	return parsed
}

func envBool(key string, fallback bool) bool {
	value := strings.ToLower(strings.TrimSpace(os.Getenv(key)))
	if value == "" {
		return fallback
	}
	return value == "1" || value == "true" || value == "yes" || value == "on"
}
