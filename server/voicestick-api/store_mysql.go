package main

import (
	"context"
	"database/sql"
	_ "embed"
	"errors"
	"fmt"
	"time"

	"github.com/go-sql-driver/mysql"
)

// schemaDDL 与 migrations/001_voicestick_feedback.sql 同源（go:embed 保证二者不会漂移）。
//
//go:embed migrations/001_voicestick_feedback.sql
var schemaDDL string

// mysqlStore 连接微信云托管内置 MySQL（内网地址，不暴露公网）。
type mysqlStore struct {
	db *sql.DB
}

// Migrate 幂等建表（CREATE TABLE IF NOT EXISTS），单条语句，无需 multiStatements。
func (s *mysqlStore) Migrate(ctx context.Context) error {
	if _, err := s.db.ExecContext(ctx, schemaDDL); err != nil {
		return fmt.Errorf("migrate schema: %w", err)
	}
	return nil
}

func OpenMySQLStore(ctx context.Context, dsn string) (Store, error) {
	db, err := sql.Open("mysql", dsn)
	if err != nil {
		return nil, fmt.Errorf("open mysql: %w", err)
	}
	db.SetMaxOpenConns(16)
	db.SetMaxIdleConns(8)
	db.SetConnMaxLifetime(30 * time.Minute)

	store := &mysqlStore{db: db}
	var pingErr error
	for attempt := 1; attempt <= 3; attempt++ {
		pingErr = store.Ping(ctx)
		if pingErr == nil {
			return store, nil
		}
		time.Sleep(time.Duration(attempt) * time.Second)
	}
	db.Close()
	return nil, fmt.Errorf("ping mysql: %w", pingErr)
}

const feedbackColumns = "id, public_id, request_id, schema_version, content, device_id, app_version, firmware_version, platform, client_time, received_at, auth_subject, status"

func (s *mysqlStore) InsertFeedback(ctx context.Context, rec FeedbackRecord) (FeedbackRecord, bool, error) {
	const query = `INSERT INTO voicestick_feedback
        (public_id, request_id, schema_version, content, device_id, app_version, firmware_version, platform, client_time, received_at, auth_subject, status)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`
	_, err := s.db.ExecContext(ctx, query,
		rec.PublicID, rec.RequestID, rec.SchemaVersion, rec.Content,
		nullableString(rec.DeviceID), nullableString(rec.AppVersion), nullableString(rec.FirmwareVersion),
		rec.Platform, rec.ClientTime, rec.ReceivedAt.UTC(), nullableString(rec.AuthSubject), rec.Status)
	if err != nil {
		var mysqlErr *mysql.MySQLError
		if errors.As(err, &mysqlErr) && mysqlErr.Number == 1062 {
			existing, found, lookupErr := s.GetFeedbackByRequestID(ctx, rec.RequestID)
			if lookupErr != nil {
				return FeedbackRecord{}, false, lookupErr
			}
			if found {
				return existing, false, nil
			}
		}
		return FeedbackRecord{}, false, fmt.Errorf("insert feedback: %w", err)
	}
	stored, found, err := s.GetFeedbackByRequestID(ctx, rec.RequestID)
	if err != nil {
		return FeedbackRecord{}, false, err
	}
	if !found {
		return FeedbackRecord{}, false, fmt.Errorf("insert feedback: row not found after insert")
	}
	return stored, true, nil
}

func (s *mysqlStore) GetFeedback(ctx context.Context, publicID string) (FeedbackRecord, bool, error) {
	query := `SELECT ` + feedbackColumns + ` FROM voicestick_feedback WHERE public_id = ?`
	return s.queryOne(ctx, query, publicID)
}

func (s *mysqlStore) GetFeedbackByRequestID(ctx context.Context, requestID string) (FeedbackRecord, bool, error) {
	query := `SELECT ` + feedbackColumns + ` FROM voicestick_feedback WHERE request_id = ?`
	return s.queryOne(ctx, query, requestID)
}

func (s *mysqlStore) queryOne(ctx context.Context, query string, args ...any) (FeedbackRecord, bool, error) {
	rows, err := s.db.QueryContext(ctx, query, args...)
	if err != nil {
		return FeedbackRecord{}, false, fmt.Errorf("query feedback: %w", err)
	}
	defer rows.Close()
	records, err := scanFeedback(rows)
	if err != nil {
		return FeedbackRecord{}, false, err
	}
	if len(records) == 0 {
		return FeedbackRecord{}, false, nil
	}
	return records[0], true, nil
}

func (s *mysqlStore) ListFeedback(ctx context.Context, status string, limit int, before *FeedbackCursor) ([]FeedbackRecord, error) {
	query := `SELECT ` + feedbackColumns + ` FROM voicestick_feedback WHERE 1 = 1`
	args := []any{}
	if status != "" {
		query += ` AND status = ?`
		args = append(args, status)
	}
	if before != nil {
		query += ` AND (received_at < ? OR (received_at = ? AND id < ?))`
		args = append(args, before.ReceivedAt.UTC(), before.ReceivedAt.UTC(), before.ID)
	}
	query += ` ORDER BY received_at DESC, id DESC LIMIT ?`
	args = append(args, limit)

	rows, err := s.db.QueryContext(ctx, query, args...)
	if err != nil {
		return nil, fmt.Errorf("list feedback: %w", err)
	}
	defer rows.Close()
	return scanFeedback(rows)
}

func (s *mysqlStore) UpdateFeedbackStatus(ctx context.Context, publicID, status string) (bool, error) {
	result, err := s.db.ExecContext(ctx, `UPDATE voicestick_feedback SET status = ? WHERE public_id = ?`, status, publicID)
	if err != nil {
		return false, fmt.Errorf("update feedback status: %w", err)
	}
	affected, err := result.RowsAffected()
	if err != nil {
		return false, fmt.Errorf("update feedback status: %w", err)
	}
	return affected > 0, nil
}

func (s *mysqlStore) Ping(ctx context.Context) error {
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	return s.db.PingContext(ctx)
}

func (s *mysqlStore) Close() error { return s.db.Close() }

func scanFeedback(rows *sql.Rows) ([]FeedbackRecord, error) {
	records := []FeedbackRecord{}
	for rows.Next() {
		var (
			rec             FeedbackRecord
			deviceID        sql.NullString
			appVersion      sql.NullString
			firmwareVersion sql.NullString
			clientTime      sql.NullTime
			authSubject     sql.NullString
		)
		if err := rows.Scan(&rec.ID, &rec.PublicID, &rec.RequestID, &rec.SchemaVersion, &rec.Content,
			&deviceID, &appVersion, &firmwareVersion, &rec.Platform, &clientTime, &rec.ReceivedAt,
			&authSubject, &rec.Status); err != nil {
			return nil, fmt.Errorf("scan feedback: %w", err)
		}
		rec.DeviceID = deviceID.String
		rec.AppVersion = appVersion.String
		rec.FirmwareVersion = firmwareVersion.String
		rec.AuthSubject = authSubject.String
		if clientTime.Valid {
			value := clientTime.Time.UTC()
			rec.ClientTime = &value
		}
		rec.ReceivedAt = rec.ReceivedAt.UTC()
		records = append(records, rec)
	}
	if err := rows.Err(); err != nil {
		return nil, fmt.Errorf("scan feedback: %w", err)
	}
	return records, nil
}

func nullableString(value string) any {
	if value == "" {
		return nil
	}
	return value
}
