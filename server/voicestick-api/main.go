package main

import (
	"context"
	"errors"
	"log/slog"
	"net/http"
	"os"
	"os/signal"
	"strconv"
	"syscall"
	"time"
)

func main() {
	slog.SetDefault(slog.New(slog.NewJSONHandler(os.Stdout, &slog.HandlerOptions{Level: slog.LevelInfo})))

	cfg := loadConfig()

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	store, err := openStore(ctx, cfg)
	if err != nil {
		slog.Error("failed to open store", "error", err)
		os.Exit(1)
	}
	defer store.Close()

	if cfg.AutoMigrate {
		migrateCtx, cancel := context.WithTimeout(ctx, 30*time.Second)
		err := store.Migrate(migrateCtx)
		cancel()
		if err != nil {
			slog.Error("failed to migrate schema", "error", err)
			os.Exit(1)
		}
	}

	limiter := NewLimiter(nil)
	limiter.StartSweeper(5*time.Minute, hourWindow)

	httpServer := &http.Server{
		Addr:              ":" + strconv.Itoa(cfg.Port),
		Handler:           newServer(store, limiter, cfg).handler(),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       15 * time.Second,
		WriteTimeout:      30 * time.Second,
		IdleTimeout:       60 * time.Second,
	}

	go func() {
		// 只记录「是否配置」，绝不打印 DSN（内含密码）。
		slog.Info("voicestick-api listening",
			"port", cfg.Port,
			"store", storeKind(cfg),
			"admin_api_enabled", cfg.AdminToken != "")
		if err := httpServer.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
			slog.Error("http server failed", "error", err)
			os.Exit(1)
		}
	}()

	<-ctx.Done()
	slog.Info("shutdown signal received")

	shutdownCtx, cancel := context.WithTimeout(context.Background(), cfg.ShutdownTimeout)
	defer cancel()
	if err := httpServer.Shutdown(shutdownCtx); err != nil {
		slog.Error("graceful shutdown failed", "error", err)
	}
}

func openStore(ctx context.Context, cfg Config) (Store, error) {
	if cfg.MySQLDSN == "" {
		slog.Warn("no MySQL configured (MYSQL_DSN / MYSQL_ADDRESS); using in-memory store — development only")
		return NewMemoryStore(), nil
	}
	return OpenMySQLStore(ctx, cfg.MySQLDSN)
}

func storeKind(cfg Config) string {
	if cfg.MySQLDSN == "" {
		return "memory"
	}
	return "mysql"
}
