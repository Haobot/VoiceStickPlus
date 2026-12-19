package main

import (
	"sync"
	"time"
)

// Limiter 是进程内滑动窗口计数限流器。M1 只有单个常驻实例量级的流量，
// 不引入 Redis；多实例部署时需改为共享存储（见 README 的「已知限制」）。
type Limiter struct {
	mu      sync.Mutex
	buckets map[string]*window
	now     func() time.Time
}

type window struct {
	stamps []time.Time
}

func NewLimiter(now func() time.Time) *Limiter {
	if now == nil {
		now = time.Now
	}
	return &Limiter{buckets: map[string]*window{}, now: now}
}

// Peek 判断 key 在 window 内的计数是否未达 limit；返回放行结果与建议重试间隔。
// 不计数，配合 Add 使用可让「幂等重放」之类的请求不消耗配额。
func (l *Limiter) Peek(key string, limit int, span time.Duration) (bool, time.Duration) {
	if limit <= 0 {
		return false, span
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	w := l.buckets[key]
	if w == nil {
		return true, 0
	}
	w.stamps = prune(w.stamps, now, span)
	if len(w.stamps) < limit {
		return true, 0
	}
	retry := w.stamps[0].Add(span).Sub(now)
	if retry < time.Second {
		retry = time.Second
	}
	return false, retry
}

// Add 记一次计数。
func (l *Limiter) Add(key string, span time.Duration) {
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	w := l.buckets[key]
	if w == nil {
		w = &window{}
		l.buckets[key] = w
	}
	w.stamps = append(prune(w.stamps, now, span), now)
}

// AddUnlessLimited 是「计数并判断」的原子版本，用于按请求计数的尝试限流。
func (l *Limiter) AddUnlessLimited(key string, limit int, span time.Duration) (bool, time.Duration) {
	if limit <= 0 {
		return false, span
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	w := l.buckets[key]
	if w == nil {
		w = &window{}
		l.buckets[key] = w
	}
	w.stamps = prune(w.stamps, now, span)
	if len(w.stamps) >= limit {
		retry := w.stamps[0].Add(span).Sub(now)
		if retry < time.Second {
			retry = time.Second
		}
		return false, retry
	}
	w.stamps = append(w.stamps, now)
	return true, 0
}

// Sweep 清理窗口外的桶，避免 key 无限增长。
func (l *Limiter) Sweep(span time.Duration) {
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	for key, w := range l.buckets {
		w.stamps = prune(w.stamps, now, span)
		if len(w.stamps) == 0 {
			delete(l.buckets, key)
		}
	}
}

func prune(stamps []time.Time, now time.Time, span time.Duration) []time.Time {
	cutoff := now.Add(-span)
	idx := 0
	for idx < len(stamps) && !stamps[idx].After(cutoff) {
		idx++
	}
	return stamps[idx:]
}

// StartSweeper 起一个后台清理协程，进程退出时无需显式停止。
func (l *Limiter) StartSweeper(interval, span time.Duration) {
	go func() {
		ticker := time.NewTicker(interval)
		defer ticker.Stop()
		for range ticker.C {
			l.Sweep(span)
		}
	}()
}
