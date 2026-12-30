package telemetry

import (
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestTelemetryRateLimiterPerIP(t *testing.T) {
	store, err := OpenStore(filepath.Join(t.TempDir(), "devices.db"))
	if err != nil {
		t.Fatalf("open store: %v", err)
	}
	defer store.Close()

	h := NewHandler(store, 60, 2) // burst 2
	fixedNow := time.Unix(1767000000, 0)
	h.nowFn = func() time.Time { return fixedNow }

	send := func(ip string) int {
		req := httptest.NewRequest(http.MethodPost, "/api/v1/telemetry/device", strings.NewReader(`{"serial":"EPM-RATE-001","fw_version":"v1.5.0"}`))
		req.RemoteAddr = ip + ":12345"
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec.Code
	}

	if code := send("198.51.100.1"); code != http.StatusNoContent {
		t.Fatalf("1st req want 204, got %d", code)
	}
	if code := send("198.51.100.1"); code != http.StatusNoContent {
		t.Fatalf("2nd req want 204, got %d", code)
	}
	if code := send("198.51.100.1"); code != http.StatusTooManyRequests {
		t.Fatalf("3rd req want 429, got %d", code)
	}
	// Different IP has independent bucket.
	if code := send("198.51.100.2"); code != http.StatusNoContent {
		t.Fatalf("other IP want 204, got %d", code)
	}
}
