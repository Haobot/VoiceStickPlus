package main

import (
	"testing"
	"time"
)

func TestLimiterPeekDoesNotCount(t *testing.T) {
	now := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	clock := now
	limiter := NewLimiter(func() time.Time { return clock })

	if ok, _ := limiter.Peek("k", 1, time.Hour); !ok {
		t.Fatal("empty bucket should be allowed")
	}
	limiter.Add("k", time.Hour)
	if ok, _ := limiter.Peek("k", 1, time.Hour); ok {
		t.Fatal("bucket at limit should be blocked")
	}
	// Peek 不计数，重复 Peek 结果稳定。
	if ok, _ := limiter.Peek("k", 1, time.Hour); ok {
		t.Fatal("Peek must not consume quota")
	}
}

func TestLimiterWindowRolls(t *testing.T) {
	now := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	clock := now
	limiter := NewLimiter(func() time.Time { return clock })
	limiter.Add("k", time.Hour)

	if ok, _ := limiter.Peek("k", 1, time.Hour); ok {
		t.Fatal("should be blocked inside the window")
	}
	clock = now.Add(time.Hour + time.Second)
	if ok, _ := limiter.Peek("k", 1, time.Hour); !ok {
		t.Fatal("window should have rolled over")
	}
}

func TestLimiterRetryAfter(t *testing.T) {
	now := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	clock := now
	limiter := NewLimiter(func() time.Time { return clock })
	limiter.Add("k", time.Hour)

	ok, retry := limiter.Peek("k", 1, time.Hour)
	if ok {
		t.Fatal("expected blocked")
	}
	if retry != time.Hour {
		t.Fatalf("retry = %v, want 1h", retry)
	}
}

func TestLimiterAddUnlessLimited(t *testing.T) {
	limiter := NewLimiter(nil)
	if ok, _ := limiter.AddUnlessLimited("k", 2, time.Minute); !ok {
		t.Fatal("first call should pass")
	}
	if ok, _ := limiter.AddUnlessLimited("k", 2, time.Minute); !ok {
		t.Fatal("second call should pass")
	}
	ok, retry := limiter.AddUnlessLimited("k", 2, time.Minute)
	if ok {
		t.Fatal("third call should be blocked")
	}
	if retry <= 0 {
		t.Fatalf("retry = %v, want positive", retry)
	}
}

func TestLimiterZeroLimitBlocks(t *testing.T) {
	limiter := NewLimiter(nil)
	if ok, _ := limiter.AddUnlessLimited("k", 0, time.Minute); ok {
		t.Fatal("limit<=0 should block")
	}
	if ok, _ := limiter.Peek("k", 0, time.Minute); ok {
		t.Fatal("limit<=0 should block")
	}
}

func TestLimiterSweep(t *testing.T) {
	now := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	clock := now
	limiter := NewLimiter(func() time.Time { return clock })
	limiter.Add("a", time.Minute)
	limiter.Add("b", time.Minute)
	if len(limiter.buckets) != 2 {
		t.Fatalf("buckets = %d, want 2", len(limiter.buckets))
	}

	clock = now.Add(2 * time.Minute)
	limiter.Sweep(time.Minute)
	if len(limiter.buckets) != 0 {
		t.Fatalf("buckets = %d, want 0 after sweep", len(limiter.buckets))
	}
}
