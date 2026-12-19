package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func newTestServer(cfg Config) (*server, Store) {
	store := NewMemoryStore()
	if cfg.AnonPerHour == 0 {
		cfg.AnonPerHour = 5
	}
	if cfg.AuthPerHour == 0 {
		cfg.AuthPerHour = 20
	}
	if cfg.AttemptsPerMinute == 0 {
		cfg.AttemptsPerMinute = 10
	}
	cfg.TrustProxyHeaders = true
	return newServer(store, NewLimiter(nil), cfg), store
}

func feedbackBody(requestID, content string) string {
	payload := map[string]any{
		"schema_version":   1,
		"request_id":       requestID,
		"content":          content,
		"device_id":        "091C",
		"app_version":      "2.4.10",
		"firmware_version": "0.5.3",
		"platform":         "windows",
		"client_time":      "2026-12-19T10:30:00Z",
	}
	raw, _ := json.Marshal(payload)
	return string(raw)
}

func postFeedback(t *testing.T, h http.Handler, body string, headers map[string]string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, "/voicestick/feedback", strings.NewReader(body))
	req.RemoteAddr = "203.0.113.7:5555"
	req.Header.Set("Content-Type", "application/json")
	for key, value := range headers {
		req.Header.Set(key, value)
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func decodeBody(t *testing.T, rec *httptest.ResponseRecorder) map[string]any {
	t.Helper()
	var out map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("decode response body %q: %v", rec.Body.String(), err)
	}
	return out
}

func TestSubmitCreatesFeedback(t *testing.T) {
	srv, store := newTestServer(Config{})
	rec := postFeedback(t, srv.handler(), feedbackBody("11111111-1111-4111-8111-111111111111", "设备连接后偶尔无法开始录音。"), nil)

	if rec.Code != http.StatusCreated {
		t.Fatalf("status = %d, body = %s", rec.Code, rec.Body.String())
	}
	body := decodeBody(t, rec)
	id, _ := body["id"].(string)
	if !strings.HasPrefix(id, "fb_") || len(id) != 29 {
		t.Fatalf("unexpected id %q", id)
	}
	if body["status"] != "received" {
		t.Fatalf("unexpected status %v", body["status"])
	}

	stored, found, err := store.GetFeedback(t.Context(), id)
	if err != nil || !found {
		t.Fatalf("record not stored: found=%v err=%v", found, err)
	}
	if stored.Status != statusNew {
		t.Fatalf("stored status = %q, want %q", stored.Status, statusNew)
	}
	if stored.Platform != "windows" || stored.Content != "设备连接后偶尔无法开始录音。" {
		t.Fatalf("unexpected stored record: %+v", stored)
	}
	if stored.ClientTime == nil {
		t.Fatal("client_time should be parsed")
	}
}

func TestSubmitIdempotentReplay(t *testing.T) {
	srv, store := newTestServer(Config{})
	handler := srv.handler()
	body := feedbackBody("22222222-2222-4222-8222-222222222222", "same request")

	first := postFeedback(t, handler, body, nil)
	if first.Code != http.StatusCreated {
		t.Fatalf("first status = %d", first.Code)
	}
	second := postFeedback(t, handler, body, nil)
	if second.Code != http.StatusOK {
		t.Fatalf("second status = %d, body = %s", second.Code, second.Body.String())
	}
	if decodeBody(t, first)["id"] != decodeBody(t, second)["id"] {
		t.Fatal("replay must return the first generated id")
	}

	records, err := store.ListFeedback(t.Context(), "", 10, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(records) != 1 {
		t.Fatalf("replay created %d records, want 1", len(records))
	}
}

func TestSubmitValidationErrors(t *testing.T) {
	cases := []struct {
		name string
		body string
		want int
	}{
		{"empty content", `{"schema_version":1,"request_id":"a-1","content":"","platform":"windows"}`, http.StatusBadRequest},
		{"whitespace content", `{"schema_version":1,"request_id":"a-2","content":"   ","platform":"windows"}`, http.StatusBadRequest},
		{"bad schema", `{"schema_version":2,"request_id":"a-3","content":"hi","platform":"windows"}`, http.StatusBadRequest},
		{"bad platform", `{"schema_version":1,"request_id":"a-4","content":"hi","platform":"linux"}`, http.StatusBadRequest},
		{"bad client_time", `{"schema_version":1,"request_id":"a-5","content":"hi","platform":"windows","client_time":"yesterday"}`, http.StatusBadRequest},
		{"long request_id", fmt.Sprintf(`{"schema_version":1,"request_id":%q,"content":"hi","platform":"windows"}`, strings.Repeat("x", 65)), http.StatusBadRequest},
		{"long device_id", fmt.Sprintf(`{"schema_version":1,"request_id":"a-6","content":"hi","platform":"windows","device_id":%q}`, strings.Repeat("d", 33)), http.StatusBadRequest},
		{"malformed json", `{"schema_version":1,`, http.StatusBadRequest},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			srv, _ := newTestServer(Config{AttemptsPerMinute: 1000})
			rec := postFeedback(t, srv.handler(), tc.body, nil)
			if rec.Code != tc.want {
				t.Fatalf("status = %d, want %d, body = %s", rec.Code, tc.want, rec.Body.String())
			}
			if decodeBody(t, rec)["error"] != "invalid_request" {
				t.Fatalf("unexpected error body: %s", rec.Body.String())
			}
		})
	}
}

func TestSubmitContentTooLarge(t *testing.T) {
	srv, _ := newTestServer(Config{AttemptsPerMinute: 1000})
	rec := postFeedback(t, srv.handler(), feedbackBody("b-1", strings.Repeat("a", maxContentRunes+1)), nil)
	if rec.Code != http.StatusRequestEntityTooLarge {
		t.Fatalf("status = %d, body = %s", rec.Code, rec.Body.String())
	}
	if decodeBody(t, rec)["error"] != "content_too_large" {
		t.Fatalf("unexpected error body: %s", rec.Body.String())
	}
}

func TestSubmitBodyTooLarge(t *testing.T) {
	srv, _ := newTestServer(Config{AttemptsPerMinute: 1000})
	// 把内容塞到超过 20KB 请求体上限：MaxBytesReader 应在解码阶段拦截。
	body := feedbackBody("c-1", strings.Repeat("a", maxContentRunes)) // 4000 字符本体
	body = strings.Replace(body, `"device_id":"091C"`, `"device_id":"`+strings.Repeat("d", maxBodyBytes)+`"`, 1)
	rec := postFeedback(t, srv.handler(), body, nil)
	if rec.Code != http.StatusRequestEntityTooLarge {
		t.Fatalf("status = %d, body = %s", rec.Code, rec.Body.String())
	}
}

func TestAnonymousRateLimit(t *testing.T) {
	srv, _ := newTestServer(Config{AnonPerHour: 2, AttemptsPerMinute: 1000})
	handler := srv.handler()
	for i := 0; i < 2; i++ {
		rec := postFeedback(t, handler, feedbackBody(fmt.Sprintf("d-%d", i), "hello"), nil)
		if rec.Code != http.StatusCreated {
			t.Fatalf("request %d status = %d", i, rec.Code)
		}
	}
	rec := postFeedback(t, handler, feedbackBody("d-limit", "hello"), nil)
	if rec.Code != http.StatusTooManyRequests {
		t.Fatalf("status = %d, want 429", rec.Code)
	}
	if rec.Header().Get("Retry-After") == "" {
		t.Fatal("429 must include Retry-After header")
	}
	if decodeBody(t, rec)["error"] != "rate_limited" {
		t.Fatalf("unexpected error body: %s", rec.Body.String())
	}
}

func TestReplayDoesNotConsumeQuota(t *testing.T) {
	srv, _ := newTestServer(Config{AnonPerHour: 1, AttemptsPerMinute: 1000})
	handler := srv.handler()
	body := feedbackBody("e-1", "hello")
	if rec := postFeedback(t, handler, body, nil); rec.Code != http.StatusCreated {
		t.Fatalf("first status = %d", rec.Code)
	}
	if rec := postFeedback(t, handler, body, nil); rec.Code != http.StatusOK {
		t.Fatalf("replay status = %d", rec.Code)
	}
	if rec := postFeedback(t, handler, feedbackBody("e-2", "hello"), nil); rec.Code != http.StatusTooManyRequests {
		t.Fatalf("new request status = %d, want 429 (quota consumed by first only)", rec.Code)
	}
}

func TestPerMinuteAttemptLimit(t *testing.T) {
	srv, _ := newTestServer(Config{AnonPerHour: 100, AttemptsPerMinute: 2})
	handler := srv.handler()
	for i := 0; i < 2; i++ {
		if rec := postFeedback(t, handler, feedbackBody(fmt.Sprintf("f-%d", i), "hello"), nil); rec.Code != http.StatusCreated {
			t.Fatalf("request %d status = %d", i, rec.Code)
		}
	}
	if rec := postFeedback(t, handler, feedbackBody("f-3", "hello"), nil); rec.Code != http.StatusTooManyRequests {
		t.Fatalf("third attempt status = %d, want 429", rec.Code)
	}
}

func TestAnonymousQuotaIsPerIP(t *testing.T) {
	srv, _ := newTestServer(Config{AnonPerHour: 1, AttemptsPerMinute: 1000})
	handler := srv.handler()
	first := postFeedback(t, handler, feedbackBody("g-1", "hello"), map[string]string{"X-Forwarded-For": "198.51.100.1"})
	if first.Code != http.StatusCreated {
		t.Fatalf("ip1 status = %d", first.Code)
	}
	second := postFeedback(t, handler, feedbackBody("g-2", "hello"), map[string]string{"X-Forwarded-For": "198.51.100.2"})
	if second.Code != http.StatusCreated {
		t.Fatalf("ip2 status = %d (quota must be per IP)", second.Code)
	}
	third := postFeedback(t, handler, feedbackBody("g-3", "hello"), map[string]string{"X-Forwarded-For": "198.51.100.1"})
	if third.Code != http.StatusTooManyRequests {
		t.Fatalf("ip1 second status = %d, want 429", third.Code)
	}
}

func TestAuthenticatedQuotaAndSubject(t *testing.T) {
	srv, store := newTestServer(Config{AnonPerHour: 1, AuthPerHour: 5, AttemptsPerMinute: 1000})
	handler := srv.handler()
	headers := map[string]string{"Authorization": "Bearer test-api-key"}
	for i := 0; i < 3; i++ {
		rec := postFeedback(t, handler, feedbackBody(fmt.Sprintf("h-%d", i), "hello"), headers)
		if rec.Code != http.StatusCreated {
			t.Fatalf("authed request %d status = %d, body = %s", i, rec.Code, rec.Body.String())
		}
	}
	records, err := store.ListFeedback(t.Context(), "", 10, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(records) != 3 {
		t.Fatalf("stored %d records, want 3", len(records))
	}
	for _, rec := range records {
		if !strings.HasPrefix(rec.AuthSubject, "key:") || len(rec.AuthSubject) != len("key:")+16 {
			t.Fatalf("unexpected auth_subject %q", rec.AuthSubject)
		}
	}
}

func TestHealthz(t *testing.T) {
	srv, _ := newTestServer(Config{})
	req := httptest.NewRequest(http.MethodGet, "/voicestick/healthz", nil)
	rec := httptest.NewRecorder()
	srv.handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d", rec.Code)
	}
	if decodeBody(t, rec)["status"] != "ok" {
		t.Fatalf("unexpected body: %s", rec.Body.String())
	}
}

func doRequest(t *testing.T, handler http.Handler, method, target string, body string, headers map[string]string) *httptest.ResponseRecorder {
	t.Helper()
	var reader *strings.Reader
	if body == "" {
		reader = strings.NewReader("")
	} else {
		reader = strings.NewReader(body)
	}
	req := httptest.NewRequest(method, target, reader)
	req.RemoteAddr = "203.0.113.7:5555"
	for key, value := range headers {
		req.Header.Set(key, value)
	}
	rec := httptest.NewRecorder()
	handler.ServeHTTP(rec, req)
	return rec
}

func TestAdminAuth(t *testing.T) {
	srv, _ := newTestServer(Config{AdminToken: "admin-secret"})
	handler := srv.handler()

	if rec := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback", "", nil); rec.Code != http.StatusUnauthorized {
		t.Fatalf("no token status = %d, want 401", rec.Code)
	}
	if rec := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback", "", map[string]string{"Authorization": "Bearer wrong"}); rec.Code != http.StatusUnauthorized {
		t.Fatalf("wrong token status = %d, want 401", rec.Code)
	}
	if rec := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback", "", map[string]string{"Authorization": "Bearer admin-secret"}); rec.Code != http.StatusOK {
		t.Fatalf("valid token status = %d", rec.Code)
	}
}

func TestAdminDisabled(t *testing.T) {
	srv, _ := newTestServer(Config{})
	rec := doRequest(t, srv.handler(), http.MethodGet, "/voicestick/admin/feedback", "", map[string]string{"Authorization": "Bearer anything"})
	if rec.Code != http.StatusServiceUnavailable {
		t.Fatalf("status = %d, want 503", rec.Code)
	}
}

func TestAdminFlowAndPagination(t *testing.T) {
	srv, _ := newTestServer(Config{AdminToken: "admin-secret", AttemptsPerMinute: 1000})
	handler := srv.handler()
	auth := map[string]string{"Authorization": "Bearer admin-secret"}

	ids := make([]string, 0, 3)
	for i := 0; i < 3; i++ {
		rec := postFeedback(t, handler, feedbackBody(fmt.Sprintf("i-%d", i), fmt.Sprintf("feedback %d", i)), nil)
		if rec.Code != http.StatusCreated {
			t.Fatalf("seed %d status = %d", i, rec.Code)
		}
		ids = append(ids, decodeBody(t, rec)["id"].(string))
	}

	// 分页：limit=2 应返回 2 条 + next_cursor；再取一页得到剩余 1 条。
	first := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback?limit=2", "", auth)
	if first.Code != http.StatusOK {
		t.Fatalf("list status = %d, body = %s", first.Code, first.Body.String())
	}
	page := decodeBody(t, first)
	items, _ := page["items"].([]any)
	if len(items) != 2 {
		t.Fatalf("first page items = %d, want 2", len(items))
	}
	cursor, _ := page["next_cursor"].(string)
	if cursor == "" {
		t.Fatal("expected next_cursor")
	}

	second := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback?limit=2&cursor="+cursor, "", auth)
	secondItems, _ := decodeBody(t, second)["items"].([]any)
	if len(secondItems) != 1 {
		t.Fatalf("second page items = %d, want 1", len(secondItems))
	}

	// 详情。
	detail := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback/"+ids[0], "", auth)
	if detail.Code != http.StatusOK {
		t.Fatalf("detail status = %d", detail.Code)
	}
	if decodeBody(t, detail)["id"] != ids[0] {
		t.Fatalf("unexpected detail: %s", detail.Body.String())
	}
	if rec := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback/fb_missing", "", auth); rec.Code != http.StatusNotFound {
		t.Fatalf("missing detail status = %d, want 404", rec.Code)
	}

	// 状态流转。
	if rec := doRequest(t, handler, http.MethodPost, "/voicestick/admin/feedback/"+ids[0]+"/status", `{"status":"bogus"}`, auth); rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid status = %d, want 400", rec.Code)
	}
	updated := doRequest(t, handler, http.MethodPost, "/voicestick/admin/feedback/"+ids[0]+"/status", `{"status":"triaged"}`, auth)
	if updated.Code != http.StatusOK {
		t.Fatalf("update status = %d, body = %s", updated.Code, updated.Body.String())
	}
	if decodeBody(t, updated)["status"] != "triaged" {
		t.Fatalf("unexpected updated body: %s", updated.Body.String())
	}
	if rec := doRequest(t, handler, http.MethodPost, "/voicestick/admin/feedback/fb_missing/status", `{"status":"closed"}`, auth); rec.Code != http.StatusNotFound {
		t.Fatalf("update missing = %d, want 404", rec.Code)
	}

	// 非法 status 过滤条件。
	if rec := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback?status=bogus", "", auth); rec.Code != http.StatusBadRequest {
		t.Fatalf("bad filter = %d, want 400", rec.Code)
	}

	// 过滤：triaged 只剩 1 条。
	filtered := doRequest(t, handler, http.MethodGet, "/voicestick/admin/feedback?status=triaged", "", auth)
	filteredItems, _ := decodeBody(t, filtered)["items"].([]any)
	if len(filteredItems) != 1 {
		t.Fatalf("triaged items = %d, want 1", len(filteredItems))
	}
}
