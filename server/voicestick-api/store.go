package main

import (
	"context"
	"sort"
	"sync"
	"time"
)

// FeedbackRecord 是 voicestick_feedback 一行的内存映射。
type FeedbackRecord struct {
	ID              int64
	PublicID        string
	RequestID       string
	SchemaVersion   int
	Content         string
	DeviceID        string
	AppVersion      string
	FirmwareVersion string
	Platform        string
	ClientTime      *time.Time
	ReceivedAt      time.Time
	AuthSubject     string
	Status          string
}

// Store 抽象存储，便于用内存实现跑单测。
type Store interface {
	// InsertFeedback 幂等落库：request_id 已存在时返回已有记录且 created=false。
	InsertFeedback(ctx context.Context, rec FeedbackRecord) (FeedbackRecord, bool, error)
	GetFeedback(ctx context.Context, publicID string) (FeedbackRecord, bool, error)
	GetFeedbackByRequestID(ctx context.Context, requestID string) (FeedbackRecord, bool, error)
	ListFeedback(ctx context.Context, status string, limit int, before *FeedbackCursor) ([]FeedbackRecord, error)
	UpdateFeedbackStatus(ctx context.Context, publicID, status string) (bool, error)
	Migrate(ctx context.Context) error
	Ping(ctx context.Context) error
	Close() error
}

// FeedbackCursor 是列表分页的稳定游标（received_at 倒序 + id 倒序）。
type FeedbackCursor struct {
	ReceivedAt time.Time
	ID         int64
}

// ---------- 内存实现（本地开发与单测） ----------

type memoryStore struct {
	mu      sync.Mutex
	records []FeedbackRecord
	nextID  int64
}

func NewMemoryStore() Store {
	return &memoryStore{}
}

func (s *memoryStore) InsertFeedback(_ context.Context, rec FeedbackRecord) (FeedbackRecord, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, existing := range s.records {
		if existing.RequestID == rec.RequestID {
			return existing, false, nil
		}
	}
	s.nextID++
	rec.ID = s.nextID
	if rec.Status == "" {
		rec.Status = statusNew
	}
	s.records = append(s.records, rec)
	return rec, true, nil
}

func (s *memoryStore) GetFeedback(_ context.Context, publicID string) (FeedbackRecord, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, rec := range s.records {
		if rec.PublicID == publicID {
			return rec, true, nil
		}
	}
	return FeedbackRecord{}, false, nil
}

func (s *memoryStore) GetFeedbackByRequestID(_ context.Context, requestID string) (FeedbackRecord, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, rec := range s.records {
		if rec.RequestID == requestID {
			return rec, true, nil
		}
	}
	return FeedbackRecord{}, false, nil
}

func (s *memoryStore) ListFeedback(_ context.Context, status string, limit int, before *FeedbackCursor) ([]FeedbackRecord, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	matched := make([]FeedbackRecord, 0, len(s.records))
	for _, rec := range s.records {
		if status != "" && rec.Status != status {
			continue
		}
		if before != nil {
			if rec.ReceivedAt.After(before.ReceivedAt) {
				continue
			}
			if rec.ReceivedAt.Equal(before.ReceivedAt) && rec.ID >= before.ID {
				continue
			}
		}
		matched = append(matched, rec)
	}
	sort.Slice(matched, func(i, j int) bool {
		if matched[i].ReceivedAt.Equal(matched[j].ReceivedAt) {
			return matched[i].ID > matched[j].ID
		}
		return matched[i].ReceivedAt.After(matched[j].ReceivedAt)
	})
	if limit > 0 && len(matched) > limit {
		matched = matched[:limit]
	}
	return matched, nil
}

func (s *memoryStore) UpdateFeedbackStatus(_ context.Context, publicID, status string) (bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for i := range s.records {
		if s.records[i].PublicID == publicID {
			s.records[i].Status = status
			return true, nil
		}
	}
	return false, nil
}

func (s *memoryStore) Ping(context.Context) error { return nil }
func (s *memoryStore) Migrate(context.Context) error {
	return nil
}
func (s *memoryStore) Close() error { return nil }
