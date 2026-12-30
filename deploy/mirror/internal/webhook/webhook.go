package webhook

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	HeaderTimestamp = "X-ArkEPass-Timestamp"
	HeaderSignature = "X-ArkEPass-Signature-256"
	MaxClockSkew    = 300 * time.Second
	maxBodyBytes    = 1 * 1024 * 1024
)

var (
	ErrSecretUnconfigured = errors.New("webhook secret not configured")
	ErrMissingHeaders     = errors.New("missing timestamp or signature header")
	ErrInvalidTimestamp   = errors.New("invalid timestamp")
	ErrTimestampExpired   = errors.New("timestamp outside replay window")
	ErrInvalidSignature   = errors.New("invalid signature")
)

// ComputeSignature returns "sha256=<hex>" for HMAC-SHA256(secret, "<ts>.<body>").
func ComputeSignature(secret, timestamp string, body []byte) string {
	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write([]byte(timestamp))
	mac.Write([]byte("."))
	mac.Write(body)
	return "sha256=" + hex.EncodeToString(mac.Sum(nil))
}

// VerifySignature validates replay window (±300s) and constant-time HMAC-SHA256 signature.
func VerifySignature(secret, timestamp string, body []byte, sigHeader string, now time.Time) error {
	if strings.TrimSpace(secret) == "" {
		return ErrSecretUnconfigured
	}
	tsStr := strings.TrimSpace(timestamp)
	sig := strings.TrimSpace(sigHeader)
	if tsStr == "" || sig == "" {
		return ErrMissingHeaders
	}
	tsUnix, err := strconv.ParseInt(tsStr, 10, 64)
	if err != nil {
		return ErrInvalidTimestamp
	}
	delta := now.Sub(time.Unix(tsUnix, 0))
	if delta < 0 {
		delta = -delta
	}
	if delta > MaxClockSkew {
		return ErrTimestampExpired
	}
	if !strings.HasPrefix(strings.ToLower(sig), "sha256=") {
		return ErrInvalidSignature
	}
	gotHex := strings.ToLower(strings.TrimSpace(sig[len("sha256="):]))
	gotBytes, err := hex.DecodeString(gotHex)
	if err != nil || len(gotBytes) != sha256.Size {
		return ErrInvalidSignature
	}

	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write([]byte(tsStr))
	mac.Write([]byte("."))
	mac.Write(body)
	wantBytes := mac.Sum(nil)
	if !hmac.Equal(gotBytes, wantBytes) {
		return ErrInvalidSignature
	}
	return nil
}

// SyncRunner executes Hub local synchronization.
type SyncRunner func(ctx context.Context, reason string) error

// CoordinatorOptions configures webhook handling, debouncing, scheduled fallback, and Server B notifications.
type CoordinatorOptions struct {
	WebhookSecret        string
	DebounceWindow       time.Duration
	SyncInterval         time.Duration
	AssetNodeInternalURL string
	InternalSyncToken    string
	HTTPClient           *http.Client
	Now                  func() time.Time
	Runner               SyncRunner
}

// SyncStatus exposes coordinator runtime status for /api/admin/sync/status.
type SyncStatus struct {
	Running            bool   `json:"running"`
	Pending            bool   `json:"pending"`
	LastTrigger        string `json:"last_trigger,omitempty"`
	LastStartedAt      string `json:"last_started_at,omitempty"`
	LastFinishedAt     string `json:"last_finished_at,omitempty"`
	LastError          string `json:"last_error,omitempty"`
	LastAssetNotifyAt  string `json:"last_asset_notify_at,omitempty"`
	LastAssetNotifyErr string `json:"last_asset_notify_error,omitempty"`
}

// Coordinator manages webhook verification, 5-second debounced local sync, async Server B notification,
// and periodic fallback syncing.
type Coordinator struct {
	opts   CoordinatorOptions
	client *http.Client
	nowFn  func() time.Time

	mu                 sync.Mutex
	debounceTimer      *time.Timer
	debounceReason     string
	running            bool
	pending            bool
	pendingReason      string
	lastTrigger        string
	lastStartedAt      time.Time
	lastFinishedAt     time.Time
	lastError          string
	lastAssetNotifyAt  time.Time
	lastAssetNotifyErr string
	baseCtx            context.Context
}

func NewCoordinator(baseCtx context.Context, opts CoordinatorOptions) *Coordinator {
	if opts.DebounceWindow <= 0 {
		opts.DebounceWindow = 5 * time.Second
	}
	if opts.SyncInterval <= 0 {
		opts.SyncInterval = 6 * time.Hour
	}
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 15 * time.Second}
	}
	nowFn := opts.Now
	if nowFn == nil {
		nowFn = time.Now
	}
	opts.AssetNodeInternalURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodeInternalURL), "/")
	return &Coordinator{
		opts:    opts,
		client:  c,
		nowFn:   nowFn,
		baseCtx: baseCtx,
	}
}

// HandleWebhook serves POST /api/v1/webhook/github.
func (c *Coordinator) HandleWebhook(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, maxBodyBytes+1))
	if err != nil {
		http.Error(w, "failed to read body", http.StatusBadRequest)
		return
	}
	if len(body) > maxBodyBytes {
		http.Error(w, "payload too large", http.StatusRequestEntityTooLarge)
		return
	}
	ts := r.Header.Get(HeaderTimestamp)
	sig := r.Header.Get(HeaderSignature)
	if err := VerifySignature(c.opts.WebhookSecret, ts, body, sig, c.nowFn()); err != nil {
		status := http.StatusUnauthorized
		if errors.Is(err, ErrSecretUnconfigured) {
			status = http.StatusServiceUnavailable
		}
		http.Error(w, err.Error(), status)
		return
	}

	reason := "webhook"
	var payload struct {
		Event string `json:"event"`
	}
	if err := json.Unmarshal(body, &payload); err == nil {
		if ev := strings.ToLower(strings.TrimSpace(payload.Event)); ev != "" {
			reason = "webhook:" + ev
		}
	}

	c.ScheduleDebounced(reason)
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusAccepted)
	_ = json.NewEncoder(w).Encode(map[string]any{
		"accepted":          true,
		"reason":            reason,
		"debounced_seconds": int(c.opts.DebounceWindow.Seconds()),
	})
}

func isWebOnlyReason(reason string) bool {
	r := strings.ToLower(strings.TrimSpace(reason))
	return r == "web" || r == "webhook:web"
}

func mergeSyncReason(prev, next string) string {
	if prev == "" {
		return next
	}
	if isWebOnlyReason(prev) && isWebOnlyReason(next) {
		return "webhook:web"
	}
	// If either event requires a full sync (firmware/store/all/manual), never downgrade to web-only.
	if isWebOnlyReason(next) {
		return prev
	}
	return next
}

// ScheduleDebounced coalesces bursts within DebounceWindow before executing local sync and notifying Server B.
func (c *Coordinator) ScheduleDebounced(reason string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.debounceReason = mergeSyncReason(c.debounceReason, reason)
	if c.debounceTimer != nil {
		c.debounceTimer.Reset(c.opts.DebounceWindow)
		return
	}
	c.debounceTimer = time.AfterFunc(c.opts.DebounceWindow, func() {
		c.mu.Lock()
		r := c.debounceReason
		c.debounceReason = ""
		c.debounceTimer = nil
		c.mu.Unlock()
		c.TriggerNow(r)
	})
}

// TriggerNow triggers an immediate asynchronous sync + Server B notification without waiting for debounce.
// Pure web-only events (event="web" / reason="webhook:web") skip redundant Server B notification.
func (c *Coordinator) TriggerNow(reason string) {
	if !isWebOnlyReason(reason) {
		go c.notifyAssetNode(reason)
	}

	c.mu.Lock()
	if c.running {
		c.pending = true
		c.pendingReason = mergeSyncReason(c.pendingReason, reason)
		c.mu.Unlock()
		return
	}
	c.running = true
	c.mu.Unlock()

	go c.runLoop(reason)
}

func (c *Coordinator) runLoop(initialReason string) {
	reason := initialReason
	for {
		c.mu.Lock()
		c.lastTrigger = reason
		c.lastStartedAt = c.nowFn().UTC()
		c.mu.Unlock()

		var runErr error
		if c.opts.Runner != nil {
			runErr = c.opts.Runner(c.baseCtx, reason)
		}

		c.mu.Lock()
		c.lastFinishedAt = c.nowFn().UTC()
		if runErr != nil {
			c.lastError = runErr.Error()
		} else {
			c.lastError = ""
		}
		if c.pending && c.baseCtx.Err() == nil {
			reason = c.pendingReason
			c.pending = false
			c.pendingReason = ""
			c.mu.Unlock()
			continue
		}
		c.running = false
		c.mu.Unlock()
		return
	}
}

func (c *Coordinator) notifyAssetNode(reason string) {
	if c.opts.AssetNodeInternalURL == "" {
		return
	}
	endpoint := c.opts.AssetNodeInternalURL + "/internal/sync"
	payload := strings.NewReader(fmt.Sprintf(`{"reason":%q}`, reason))
	ctx, cancel := context.WithTimeout(c.baseCtx, 15*time.Second)
	defer cancel()

	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, payload)
	if err != nil {
		c.recordAssetNotify(err)
		return
	}
	req.Header.Set("Content-Type", "application/json")
	if c.opts.InternalSyncToken != "" {
		req.Header.Set("Authorization", "Bearer "+c.opts.InternalSyncToken)
	}
	resp, err := c.client.Do(req)
	if err != nil {
		c.recordAssetNotify(err)
		return
	}
	defer resp.Body.Close()
	_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 4096))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		c.recordAssetNotify(fmt.Errorf("asset node returned HTTP %d", resp.StatusCode))
		return
	}
	c.recordAssetNotify(nil)
}

func (c *Coordinator) recordAssetNotify(err error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.lastAssetNotifyAt = c.nowFn().UTC()
	if err != nil {
		c.lastAssetNotifyErr = err.Error()
	} else {
		c.lastAssetNotifyErr = ""
	}
}

// StartScheduler runs periodic fallback synchronization until ctx is cancelled.
func (c *Coordinator) StartScheduler(ctx context.Context) {
	ticker := time.NewTicker(c.opts.SyncInterval)
	go func() {
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
				c.TriggerNow("scheduled")
			}
		}
	}()
}

// Status returns the coordinator runtime snapshot.
func (c *Coordinator) Status() SyncStatus {
	c.mu.Lock()
	defer c.mu.Unlock()
	st := SyncStatus{
		Running:            c.running,
		Pending:            c.pending,
		LastTrigger:        c.lastTrigger,
		LastError:          c.lastError,
		LastAssetNotifyErr: c.lastAssetNotifyErr,
	}
	if !c.lastStartedAt.IsZero() {
		st.LastStartedAt = c.lastStartedAt.UTC().Format(time.RFC3339)
	}
	if !c.lastFinishedAt.IsZero() {
		st.LastFinishedAt = c.lastFinishedAt.UTC().Format(time.RFC3339)
	}
	if !c.lastAssetNotifyAt.IsZero() {
		st.LastAssetNotifyAt = c.lastAssetNotifyAt.UTC().Format(time.RFC3339)
	}
	return st
}
