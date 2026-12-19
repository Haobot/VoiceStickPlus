package main

import (
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"log/slog"
	"net"
	"net/http"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"
)

// 契约上限（来源：Doc/Plan/cloud-feedback-server.md §2/§4）。
const (
	maxBodyBytes     = 20 * 1024
	maxContentRunes  = 4000
	maxContentBytes  = 16000
	maxShortFieldLen = 32
	maxRequestIDLen  = 64
	defaultListLimit = 50
	maxListLimit     = 200
	hourWindow       = time.Hour
	minuteWindow     = time.Minute
)

var (
	errInvalidJSON  = errors.New("invalid json")
	errBodyTooLarge = errors.New("body too large")
)

type server struct {
	store   Store
	limiter *Limiter
	cfg     Config
	now     func() time.Time
}

func newServer(store Store, limiter *Limiter, cfg Config) *server {
	return &server{store: store, limiter: limiter, cfg: cfg, now: time.Now}
}

func (s *server) handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /voicestick/healthz", s.handleHealthz)
	mux.HandleFunc("POST /voicestick/feedback", s.handleSubmitFeedback)
	mux.HandleFunc("GET /voicestick/admin/feedback", s.handleAdminListFeedback)
	mux.HandleFunc("GET /voicestick/admin/feedback/{publicID}", s.handleAdminGetFeedback)
	mux.HandleFunc("POST /voicestick/admin/feedback/{publicID}/status", s.handleAdminUpdateStatus)
	return mux
}

// ---------- 健康检查 ----------

func (s *server) handleHealthz(w http.ResponseWriter, r *http.Request) {
	state := "ok"
	if err := s.store.Ping(r.Context()); err != nil {
		state = "degraded"
	}
	writeJSON(w, http.StatusOK, map[string]string{"status": state})
}

// ---------- 提交反馈（R1，客户端已接入） ----------

type feedbackRequest struct {
	SchemaVersion   int    `json:"schema_version"`
	RequestID       string `json:"request_id"`
	Content         string `json:"content"`
	DeviceID        string `json:"device_id"`
	AppVersion      string `json:"app_version"`
	FirmwareVersion string `json:"firmware_version"`
	Platform        string `json:"platform"`
	ClientTime      string `json:"client_time"`
}

type feedbackResponse struct {
	ID     string `json:"id"`
	Status string `json:"status"`
}

type apiError struct {
	status  int
	code    string
	message string
}

func (s *server) handleSubmitFeedback(w http.ResponseWriter, r *http.Request) {
	ip := s.clientIP(r)

	// 1) 单 IP 每分钟尝试次数：含重放，防止扫接口。
	if ok, retry := s.limiter.AddUnlessLimited("attempt:"+ip, s.cfg.AttemptsPerMinute, minuteWindow); !ok {
		writeRateLimited(w, retry)
		return
	}

	// 2) 解析并校验请求体（需先拿到 request_id 才能把「配额已满的重放」区分出来）。
	var req feedbackRequest
	if err := decodeJSONBody(w, r, &req); err != nil {
		if errors.Is(err, errBodyTooLarge) {
			writeError(w, http.StatusRequestEntityTooLarge, "content_too_large", "Request body exceeds 20 KB.")
			return
		}
		writeError(w, http.StatusBadRequest, "invalid_request", "Request body must be valid JSON.")
		return
	}

	input, apiErr := validateFeedback(&req)
	if apiErr != nil {
		writeError(w, apiErr.status, apiErr.code, apiErr.message)
		return
	}

	// 3) 小时配额「只看不记」：幂等重放不新增记录，因此不消耗配额——
	//    Peek 判定，成功落库后才 Add。若配额已满，再按 request_id 查一次：
	//    命中说明是重放（返回首次 ID），未命中才真正拒绝。
	subject := authSubject(r)
	quotaKey := "anon:" + ip
	quotaLimit := s.cfg.AnonPerHour
	if subject != "" {
		quotaKey = "auth:" + subject
		quotaLimit = s.cfg.AuthPerHour
	}
	if ok, retry := s.limiter.Peek(quotaKey, quotaLimit, hourWindow); !ok {
		existing, found, err := s.store.GetFeedbackByRequestID(r.Context(), input.RequestID)
		if err != nil {
			slog.Error("lookup feedback by request_id failed", "error", err)
			writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
			return
		}
		if found {
			writeJSON(w, http.StatusOK, feedbackResponse{ID: existing.PublicID, Status: "received"})
			return
		}
		writeRateLimited(w, retry)
		return
	}

	record := FeedbackRecord{
		PublicID:        newPublicID(s.now()),
		RequestID:       input.RequestID,
		SchemaVersion:   input.SchemaVersion,
		Content:         input.Content,
		DeviceID:        input.DeviceID,
		AppVersion:      input.AppVersion,
		FirmwareVersion: input.FirmwareVersion,
		Platform:        input.Platform,
		ClientTime:      input.ClientTime,
		ReceivedAt:      s.now().UTC(),
		AuthSubject:     subject,
		Status:          statusNew,
	}
	stored, created, err := s.store.InsertFeedback(r.Context(), record)
	if err != nil {
		slog.Error("insert feedback failed", "error", err)
		writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
		return
	}

	if created {
		s.limiter.Add(quotaKey, hourWindow)
		writeJSON(w, http.StatusCreated, feedbackResponse{ID: stored.PublicID, Status: "received"})
		return
	}
	// 重复 request_id：返回首次生成的 ID，不再消耗配额。
	writeJSON(w, http.StatusOK, feedbackResponse{ID: stored.PublicID, Status: "received"})
}

type feedbackInput struct {
	SchemaVersion   int
	RequestID       string
	Content         string
	DeviceID        string
	AppVersion      string
	FirmwareVersion string
	Platform        string
	ClientTime      *time.Time
}

func validateFeedback(req *feedbackRequest) (feedbackInput, *apiError) {
	if req.SchemaVersion != 1 {
		return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "Unsupported schema_version; expected 1."}
	}

	requestID := strings.TrimSpace(req.RequestID)
	if requestID == "" || len(requestID) > maxRequestIDLen {
		return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "request_id is required and must be at most 64 bytes."}
	}

	content := strings.TrimSpace(req.Content)
	if content == "" {
		return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "content must not be empty."}
	}
	if !utf8.ValidString(content) {
		return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "content must be valid UTF-8."}
	}
	if utf8.RuneCountInString(content) > maxContentRunes || len(content) > maxContentBytes {
		return feedbackInput{}, &apiError{http.StatusRequestEntityTooLarge, "content_too_large", "content exceeds the 4000 characters / 16000 bytes limit."}
	}

	platform := strings.TrimSpace(req.Platform)
	if platform != "windows" && platform != "macos" {
		return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "platform must be one of: windows, macos."}
	}

	for name, value := range map[string]string{
		"device_id":        req.DeviceID,
		"app_version":      req.AppVersion,
		"firmware_version": req.FirmwareVersion,
	} {
		if len(strings.TrimSpace(value)) > maxShortFieldLen {
			return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", name + " must be at most 32 bytes."}
		}
	}

	var clientTime *time.Time
	if raw := strings.TrimSpace(req.ClientTime); raw != "" {
		parsed, err := time.Parse(time.RFC3339, raw)
		if err != nil {
			return feedbackInput{}, &apiError{http.StatusBadRequest, "invalid_request", "client_time must be an RFC 3339 timestamp."}
		}
		utc := parsed.UTC()
		clientTime = &utc
	}

	return feedbackInput{
		SchemaVersion:   req.SchemaVersion,
		RequestID:       requestID,
		Content:         content,
		DeviceID:        strings.TrimSpace(req.DeviceID),
		AppVersion:      strings.TrimSpace(req.AppVersion),
		FirmwareVersion: strings.TrimSpace(req.FirmwareVersion),
		Platform:        platform,
		ClientTime:      clientTime,
	}, nil
}

// ---------- 管理端（独立管理员鉴权，区别于匿名提交凭据） ----------

type adminListItem struct {
	ID              string     `json:"id"`
	Status          string     `json:"status"`
	Platform        string     `json:"platform"`
	DeviceID        string     `json:"device_id,omitempty"`
	AppVersion      string     `json:"app_version,omitempty"`
	FirmwareVersion string     `json:"firmware_version,omitempty"`
	Content         string     `json:"content"`
	ClientTime      *time.Time `json:"client_time,omitempty"`
	ReceivedAt      time.Time  `json:"received_at"`
}

type adminListResponse struct {
	Items      []adminListItem `json:"items"`
	NextCursor string          `json:"next_cursor,omitempty"`
}

func (s *server) handleAdminListFeedback(w http.ResponseWriter, r *http.Request) {
	if apiErr := s.requireAdmin(r); apiErr != nil {
		writeError(w, apiErr.status, apiErr.code, apiErr.message)
		return
	}

	status := strings.TrimSpace(r.URL.Query().Get("status"))
	if status != "" && !isValidStatus(status) {
		writeError(w, http.StatusBadRequest, "invalid_request", "Unknown status filter.")
		return
	}

	limit := defaultListLimit
	if raw := strings.TrimSpace(r.URL.Query().Get("limit")); raw != "" {
		parsed, err := strconv.Atoi(raw)
		if err != nil || parsed < 1 {
			writeError(w, http.StatusBadRequest, "invalid_request", "limit must be a positive integer.")
			return
		}
		limit = parsed
		if limit > maxListLimit {
			limit = maxListLimit
		}
	}

	var before *FeedbackCursor
	if raw := strings.TrimSpace(r.URL.Query().Get("cursor")); raw != "" {
		cursor, err := decodeCursor(raw)
		if err != nil {
			writeError(w, http.StatusBadRequest, "invalid_request", "cursor is invalid.")
			return
		}
		before = &cursor
	}

	// 多取一条用于判断是否还有下一页。
	records, err := s.store.ListFeedback(r.Context(), status, limit+1, before)
	if err != nil {
		slog.Error("list feedback failed", "error", err)
		writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
		return
	}

	response := adminListResponse{Items: make([]adminListItem, 0, len(records))}
	for i, rec := range records {
		if i == limit {
			last := records[limit-1]
			response.NextCursor = encodeCursor(FeedbackCursor{ReceivedAt: last.ReceivedAt, ID: last.ID})
			break
		}
		response.Items = append(response.Items, toAdminListItem(rec))
	}
	writeJSON(w, http.StatusOK, response)
}

func (s *server) handleAdminGetFeedback(w http.ResponseWriter, r *http.Request) {
	if apiErr := s.requireAdmin(r); apiErr != nil {
		writeError(w, apiErr.status, apiErr.code, apiErr.message)
		return
	}
	publicID := r.PathValue("publicID")
	rec, found, err := s.store.GetFeedback(r.Context(), publicID)
	if err != nil {
		slog.Error("get feedback failed", "error", err)
		writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
		return
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "Feedback not found.")
		return
	}
	writeJSON(w, http.StatusOK, toAdminListItem(rec))
}

type statusUpdateRequest struct {
	Status string `json:"status"`
}

func (s *server) handleAdminUpdateStatus(w http.ResponseWriter, r *http.Request) {
	if apiErr := s.requireAdmin(r); apiErr != nil {
		writeError(w, apiErr.status, apiErr.code, apiErr.message)
		return
	}
	publicID := r.PathValue("publicID")

	var req statusUpdateRequest
	if err := decodeJSONBody(w, r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_request", "Request body must be valid JSON.")
		return
	}
	status := strings.TrimSpace(req.Status)
	if !isValidStatus(status) {
		writeError(w, http.StatusBadRequest, "invalid_request", "status must be one of: new, triaged, resolved, closed.")
		return
	}

	found, err := s.store.UpdateFeedbackStatus(r.Context(), publicID, status)
	if err != nil {
		slog.Error("update feedback status failed", "error", err)
		writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
		return
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "Feedback not found.")
		return
	}
	rec, _, err := s.store.GetFeedback(r.Context(), publicID)
	if err != nil {
		slog.Error("reload feedback failed", "error", err)
		writeError(w, http.StatusInternalServerError, "internal_error", "Internal server error.")
		return
	}
	writeJSON(w, http.StatusOK, toAdminListItem(rec))
}

func toAdminListItem(rec FeedbackRecord) adminListItem {
	return adminListItem{
		ID:              rec.PublicID,
		Status:          rec.Status,
		Platform:        rec.Platform,
		DeviceID:        rec.DeviceID,
		AppVersion:      rec.AppVersion,
		FirmwareVersion: rec.FirmwareVersion,
		Content:         rec.Content,
		ClientTime:      rec.ClientTime,
		ReceivedAt:      rec.ReceivedAt,
	}
}

// ---------- 辅助 ----------

func (s *server) requireAdmin(r *http.Request) *apiError {
	if s.cfg.AdminToken == "" {
		return &apiError{http.StatusServiceUnavailable, "admin_disabled", "Admin API is not configured."}
	}
	token := bearerToken(r)
	if token == "" || subtle.ConstantTimeCompare([]byte(token), []byte(s.cfg.AdminToken)) != 1 {
		return &apiError{http.StatusUnauthorized, "unauthorized", "Invalid or missing admin credentials."}
	}
	return nil
}

// clientIP 在信任代理头时优先取 X-Forwarded-For 首个地址（云托管入口会写入真实客户端 IP）。
func (s *server) clientIP(r *http.Request) string {
	if s.cfg.TrustProxyHeaders {
		if xff := r.Header.Get("X-Forwarded-For"); xff != "" {
			if first := strings.TrimSpace(strings.Split(xff, ",")[0]); first != "" {
				return first
			}
		}
		if realIP := strings.TrimSpace(r.Header.Get("X-Real-IP")); realIP != "" {
			return realIP
		}
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

// authSubject 从 Authorization Bearer 头派生不可逆的鉴权主体标识，
// 只用于限流配额与审计，不落库明文 API Key（来源：cloud-feedback-server.md §3）。
// 返回空串表示匿名通道。M1 不校验 Key 有效性（无校验后端），详见 README「已知限制」。
func authSubject(r *http.Request) string {
	token := bearerToken(r)
	if token == "" {
		return ""
	}
	sum := sha256.Sum256([]byte(token))
	return "key:" + hex.EncodeToString(sum[:8])
}

func bearerToken(r *http.Request) string {
	header := strings.TrimSpace(r.Header.Get("Authorization"))
	const prefix = "Bearer "
	if !strings.HasPrefix(header, prefix) {
		return ""
	}
	return strings.TrimSpace(strings.TrimPrefix(header, prefix))
}

func decodeJSONBody(w http.ResponseWriter, r *http.Request, dst any) error {
	r.Body = http.MaxBytesReader(w, r.Body, maxBodyBytes)
	if err := json.NewDecoder(r.Body).Decode(dst); err != nil {
		var maxErr *http.MaxBytesError
		if errors.As(err, &maxErr) {
			return errBodyTooLarge
		}
		return errInvalidJSON
	}
	return nil
}

func encodeCursor(cursor FeedbackCursor) string {
	raw := fmt.Sprintf("%d:%d", cursor.ReceivedAt.UTC().UnixNano(), cursor.ID)
	return base64.RawURLEncoding.EncodeToString([]byte(raw))
}

func decodeCursor(raw string) (FeedbackCursor, error) {
	decoded, err := base64.RawURLEncoding.DecodeString(raw)
	if err != nil {
		return FeedbackCursor{}, err
	}
	parts := strings.SplitN(string(decoded), ":", 2)
	if len(parts) != 2 {
		return FeedbackCursor{}, errors.New("cursor malformed")
	}
	nanos, err := strconv.ParseInt(parts[0], 10, 64)
	if err != nil {
		return FeedbackCursor{}, err
	}
	id, err := strconv.ParseInt(parts[1], 10, 64)
	if err != nil {
		return FeedbackCursor{}, err
	}
	return FeedbackCursor{ReceivedAt: time.Unix(0, nanos).UTC(), ID: id}, nil
}

func writeJSON(w http.ResponseWriter, code int, payload any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(code)
	if payload != nil {
		_ = json.NewEncoder(w).Encode(payload)
	}
}

func writeError(w http.ResponseWriter, code int, errCode, message string) {
	writeJSON(w, code, map[string]string{"error": errCode, "message": message})
}

func writeRateLimited(w http.ResponseWriter, retry time.Duration) {
	seconds := int(retry.Seconds())
	if seconds < 1 {
		seconds = 1
	}
	w.Header().Set("Retry-After", strconv.Itoa(seconds))
	writeError(w, http.StatusTooManyRequests, "rate_limited", "Too many requests. Please try again later.")
}
