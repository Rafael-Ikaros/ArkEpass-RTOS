package webhook

import (
	"bytes"
	"context"
	"net/http"
	"net/http/httptest"
	"strconv"
	"sync/atomic"
	"testing"
	"time"
)

func TestVerifySignatureValidTamperedAndExpired(t *testing.T) {
	secret := "super-secret-hmac-key"
	now := time.Unix(1767000000, 0)
	ts := strconv.FormatInt(now.Unix(), 10)
	body := []byte(`{"event":"release","tag":"v1.5.2"}`)
	sig := ComputeSignature(secret, ts, body)

	// Valid signature within window
	if err := VerifySignature(secret, ts, body, sig, now.Add(60*time.Second)); err != nil {
		t.Fatalf("expected valid signature, got %v", err)
	}

	// Tampered body must be rejected
	if err := VerifySignature(secret, ts, []byte(`{"event":"release","tag":"v9.9.9"}`), sig, now); err == nil {
		t.Fatalf("expected tampered body to fail verification")
	}

	// Tampered signature must be rejected
	if err := VerifySignature(secret, ts, body, "sha256=0000000000000000000000000000000000000000000000000000000000000000", now); err == nil {
		t.Fatalf("expected tampered signature to fail verification")
	}

	// Expired timestamp (>300s) must be rejected (replay protection)
	oldTS := strconv.FormatInt(now.Add(-301*time.Second).Unix(), 10)
	oldSig := ComputeSignature(secret, oldTS, body)
	if err := VerifySignature(secret, oldTS, body, oldSig, now); err != ErrTimestampExpired {
		t.Fatalf("expected ErrTimestampExpired, got %v", err)
	}

	// Future timestamp (>300s) must also be rejected
	futureTS := strconv.FormatInt(now.Add(301*time.Second).Unix(), 10)
	futureSig := ComputeSignature(secret, futureTS, body)
	if err := VerifySignature(secret, futureTS, body, futureSig, now); err != ErrTimestampExpired {
		t.Fatalf("expected ErrTimestampExpired for future timestamp, got %v", err)
	}
}

func TestHandleWebhookDebounceAndAsyncAssetNotification(t *testing.T) {
	secret := "webhook-secret-123"
	internalToken := "internal-sync-token-xyz"
	var localRuns atomic.Int32
	var assetNotifies atomic.Int32
	var gotAuth atomic.Value

	assetSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/internal/sync" && r.Method == http.MethodPost {
			gotAuth.Store(r.Header.Get("Authorization"))
			assetNotifies.Add(1)
			w.WriteHeader(http.StatusAccepted)
			return
		}
		http.NotFound(w, r)
	}))
	defer assetSrv.Close()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	now := time.Unix(1767000000, 0)
	coord := NewCoordinator(ctx, CoordinatorOptions{
		WebhookSecret:        secret,
		DebounceWindow:       60 * time.Millisecond,
		AssetNodeInternalURL: assetSrv.URL,
		InternalSyncToken:    internalToken,
		HTTPClient:           assetSrv.Client(),
		Now:                  func() time.Time { return now },
		Runner: func(ctx context.Context, reason string) error {
			localRuns.Add(1)
			return nil
		},
	})

	send := func(ts string, body []byte, sig string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPost, "/api/v1/webhook/github", bytes.NewReader(body))
		req.Header.Set(HeaderTimestamp, ts)
		req.Header.Set(HeaderSignature, sig)
		rec := httptest.NewRecorder()
		coord.HandleWebhook(rec, req)
		return rec
	}

	body := []byte(`{"action":"published"}`)
	ts := strconv.FormatInt(now.Unix(), 10)
	validSig := ComputeSignature(secret, ts, body)

	// Invalid request rejected with 401
	badRec := send(ts, body, "sha256=deadbeef")
	if badRec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for bad signature, got %d", badRec.Code)
	}

	// Send 3 rapid valid webhooks within debounce window -> coalesced to 1 sync + 1 asset notify.
	for i := 0; i < 3; i++ {
		rec := send(ts, body, validSig)
		if rec.Code != http.StatusAccepted {
			t.Fatalf("expected 202 Accepted, got %d: %s", rec.Code, rec.Body.String())
		}
	}

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if localRuns.Load() >= 1 && assetNotifies.Load() >= 1 {
			break
		}
		time.Sleep(15 * time.Millisecond)
	}

	if localRuns.Load() != 1 {
		t.Fatalf("expected 1 coalesced local sync run, got %d", localRuns.Load())
	}
	if assetNotifies.Load() != 1 {
		t.Fatalf("expected 1 asset notification, got %d", assetNotifies.Load())
	}
	if gotAuth.Load() != "Bearer "+internalToken {
		t.Fatalf("unexpected asset auth header: %v", gotAuth.Load())
	}
}

func TestHandleWebhookWebOnlySkipsAssetNotification(t *testing.T) {
	secret := "webhook-secret-web"
	var localRuns atomic.Int32
	var assetNotifies atomic.Int32
	var gotReason atomic.Value

	assetSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		assetNotifies.Add(1)
		w.WriteHeader(http.StatusAccepted)
	}))
	defer assetSrv.Close()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	now := time.Unix(1767000000, 0)
	coord := NewCoordinator(ctx, CoordinatorOptions{
		WebhookSecret:        secret,
		DebounceWindow:       30 * time.Millisecond,
		AssetNodeInternalURL: assetSrv.URL,
		InternalSyncToken:    "tok",
		HTTPClient:           assetSrv.Client(),
		Now:                  func() time.Time { return now },
		Runner: func(ctx context.Context, reason string) error {
			gotReason.Store(reason)
			localRuns.Add(1)
			return nil
		},
	})

	body := []byte(`{"event":"web","ref":"main","sha":"deadbeef"}`)
	ts := strconv.FormatInt(now.Unix(), 10)
	sig := ComputeSignature(secret, ts, body)
	req := httptest.NewRequest(http.MethodPost, "/api/v1/webhook/github", bytes.NewReader(body))
	req.Header.Set(HeaderTimestamp, ts)
	req.Header.Set(HeaderSignature, sig)
	rec := httptest.NewRecorder()
	coord.HandleWebhook(rec, req)
	if rec.Code != http.StatusAccepted {
		t.Fatalf("expected 202 Accepted, got %d", rec.Code)
	}

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if localRuns.Load() >= 1 {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	// Give any stray goroutine time to fire if buggy.
	time.Sleep(50 * time.Millisecond)

	if localRuns.Load() != 1 {
		t.Fatalf("expected 1 local run, got %d", localRuns.Load())
	}
	if gotReason.Load() != "webhook:web" {
		t.Fatalf("expected reason=webhook:web, got %v", gotReason.Load())
	}
	if assetNotifies.Load() != 0 {
		t.Fatalf("expected 0 asset node notifications for web-only webhook, got %d", assetNotifies.Load())
	}
}
