package main

import (
	"testing"
	"time"
)

func seedRecord(requestID string, at time.Time) FeedbackRecord {
	return FeedbackRecord{
		PublicID:      "fb_" + requestID,
		RequestID:     requestID,
		SchemaVersion: 1,
		Content:       "content " + requestID,
		Platform:      "windows",
		ReceivedAt:    at,
		Status:        statusNew,
	}
}

func TestMemoryStoreIdempotentInsert(t *testing.T) {
	store := NewMemoryStore()
	ctx := t.Context()
	base := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)

	first, created, err := store.InsertFeedback(ctx, seedRecord("r1", base))
	if err != nil || !created {
		t.Fatalf("first insert created=%v err=%v", created, err)
	}
	second, created, err := store.InsertFeedback(ctx, seedRecord("r1", base.Add(time.Minute)))
	if err != nil {
		t.Fatal(err)
	}
	if created {
		t.Fatal("duplicate request_id must not create a new row")
	}
	if second.PublicID != first.PublicID || second.ID != first.ID {
		t.Fatalf("duplicate returned %+v, want original %+v", second, first)
	}
}

func TestMemoryStoreListOrderAndCursor(t *testing.T) {
	store := NewMemoryStore()
	ctx := t.Context()
	base := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)

	// 三条同时间戳记录：应以 id 倒序。
	for _, id := range []string{"a", "b", "c"} {
		if _, _, err := store.InsertFeedback(ctx, seedRecord(id, base)); err != nil {
			t.Fatal(err)
		}
	}
	all, err := store.ListFeedback(ctx, "", 10, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(all) != 3 || all[0].RequestID != "c" || all[2].RequestID != "a" {
		t.Fatalf("unexpected order: %+v", all)
	}

	page, err := store.ListFeedback(ctx, "", 2, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(page) != 2 || page[0].RequestID != "c" {
		t.Fatalf("unexpected page: %+v", page)
	}
	next, err := store.ListFeedback(ctx, "", 2, &FeedbackCursor{ReceivedAt: page[1].ReceivedAt, ID: page[1].ID})
	if err != nil {
		t.Fatal(err)
	}
	if len(next) != 1 || next[0].RequestID != "a" {
		t.Fatalf("unexpected next page: %+v", next)
	}
}

func TestMemoryStoreStatusFilterAndUpdate(t *testing.T) {
	store := NewMemoryStore()
	ctx := t.Context()
	base := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	rec, _, err := store.InsertFeedback(ctx, seedRecord("r1", base))
	if err != nil {
		t.Fatal(err)
	}

	updated, err := store.UpdateFeedbackStatus(ctx, rec.PublicID, statusTriaged)
	if err != nil || !updated {
		t.Fatalf("update updated=%v err=%v", updated, err)
	}
	if ok, err := store.UpdateFeedbackStatus(ctx, "fb_missing", statusClosed); err != nil || ok {
		t.Fatalf("missing update ok=%v err=%v", ok, err)
	}

	triaged, err := store.ListFeedback(ctx, statusTriaged, 10, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(triaged) != 1 {
		t.Fatalf("triaged = %d, want 1", len(triaged))
	}
	closed, err := store.ListFeedback(ctx, statusClosed, 10, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(closed) != 0 {
		t.Fatalf("closed = %d, want 0", len(closed))
	}
}

func TestCursorRoundTrip(t *testing.T) {
	cursor := FeedbackCursor{ReceivedAt: time.Date(2026, 12, 19, 10, 30, 0, 123456789, time.UTC), ID: 42}
	decoded, err := decodeCursor(encodeCursor(cursor))
	if err != nil {
		t.Fatal(err)
	}
	if decoded.ID != cursor.ID || !decoded.ReceivedAt.Equal(cursor.ReceivedAt) {
		t.Fatalf("round trip = %+v, want %+v", decoded, cursor)
	}
	if _, err := decodeCursor("not-base64!!"); err == nil {
		t.Fatal("invalid cursor should error")
	}
}
