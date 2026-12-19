package main

import (
	"strings"
	"testing"
)

func TestMySQLDSNFromEnvAssembly(t *testing.T) {
	t.Setenv("MYSQL_DSN", "")
	t.Setenv("MYSQL_ADDRESS", "10.0.0.5:3306")
	t.Setenv("MYSQL_USERNAME", "root")
	t.Setenv("MYSQL_PASSWORD", "s3cret")
	t.Setenv("MYSQL_DATABASE", "voicestick")

	dsn := mysqlDSNFromEnv()
	want := "root:s3cret@tcp(10.0.0.5:3306)/voicestick?charset=utf8mb4&parseTime=true&loc=UTC&timeout=5s"
	if dsn != want {
		t.Fatalf("dsn = %q, want %q", dsn, want)
	}
}

func TestMySQLDSNPrefersExplicitDSN(t *testing.T) {
	t.Setenv("MYSQL_DSN", "user:pass@tcp(127.0.0.1:3306)/custom?parseTime=true")
	t.Setenv("MYSQL_ADDRESS", "10.0.0.5:3306")

	if got := mysqlDSNFromEnv(); !strings.HasPrefix(got, "user:pass@tcp(127.0.0.1:3306)/custom") {
		t.Fatalf("explicit MYSQL_DSN must win, got %q", got)
	}
}

func TestMySQLDSNDefaultsDatabase(t *testing.T) {
	t.Setenv("MYSQL_DSN", "")
	t.Setenv("MYSQL_ADDRESS", "db:3306")
	t.Setenv("MYSQL_USERNAME", "u")
	t.Setenv("MYSQL_PASSWORD", "p")
	t.Setenv("MYSQL_DATABASE", "")

	if got := mysqlDSNFromEnv(); !strings.Contains(got, ")/voicestick?") {
		t.Fatalf("empty database should default to voicestick, got %q", got)
	}
}

func TestMySQLDSNEmptyWithoutAddress(t *testing.T) {
	t.Setenv("MYSQL_DSN", "")
	t.Setenv("MYSQL_ADDRESS", "")
	if got := mysqlDSNFromEnv(); got != "" {
		t.Fatalf("dsn = %q, want empty", got)
	}
}

func TestEnvHelpers(t *testing.T) {
	t.Setenv("VS_INT", "42")
	if got := envInt("VS_INT", 7); got != 42 {
		t.Fatalf("envInt = %d, want 42", got)
	}
	t.Setenv("VS_INT", "not-a-number")
	if got := envInt("VS_INT", 7); got != 7 {
		t.Fatalf("envInt fallback = %d, want 7", got)
	}
	t.Setenv("VS_BOOL", "true")
	if !envBool("VS_BOOL", false) {
		t.Fatal("envBool should parse true")
	}
	t.Setenv("VS_BOOL", "0")
	if envBool("VS_BOOL", true) {
		t.Fatal("envBool should parse 0 as false")
	}
}

func TestLoadConfigDefaults(t *testing.T) {
	for _, key := range []string{
		"PORT", "MYSQL_DSN", "MYSQL_ADDRESS", "ADMIN_TOKEN", "AUTO_MIGRATE",
		"TRUST_PROXY_HEADERS", "RATE_LIMIT_ANON_PER_HOUR", "RATE_LIMIT_AUTH_PER_HOUR",
		"RATE_LIMIT_ATTEMPTS_PER_MINUTE",
	} {
		t.Setenv(key, "")
	}
	cfg := loadConfig()
	if cfg.Port != 80 {
		t.Fatalf("port = %d, want 80", cfg.Port)
	}
	if cfg.AnonPerHour != 5 || cfg.AuthPerHour != 20 || cfg.AttemptsPerMinute != 10 {
		t.Fatalf("unexpected rate limits: %+v", cfg)
	}
	if !cfg.AutoMigrate || !cfg.TrustProxyHeaders {
		t.Fatalf("unexpected booleans: %+v", cfg)
	}
}
