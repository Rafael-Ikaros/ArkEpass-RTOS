package core

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestReportDeviceTelemetryAsyncAnd24HourDedup(t *testing.T) {
	resetTelemetryStateForTest()
	defer resetTelemetryStateForTest()

	var (
		mu       sync.Mutex
		received []deviceTelemetryPayload
		hitCh    = make(chan struct{}, 8)
	)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost || r.URL.Path != "/api/v1/telemetry/device" {
			http.NotFound(w, r)
			return
		}
		var p deviceTelemetryPayload
		if err := json.NewDecoder(r.Body).Decode(&p); err != nil {
			http.Error(w, "bad json", http.StatusBadRequest)
			return
		}
		mu.Lock()
		received = append(received, p)
		mu.Unlock()
		hitCh <- struct{}{}
		w.WriteHeader(http.StatusNoContent)
	}))
	defer srv.Close()

	baseNow := time.Unix(1767000000, 0)
	var nowOffset atomic.Int64
	telemetryMu.Lock()
	telemetryNowFn = func() time.Time { return baseNow.Add(time.Duration(nowOffset.Load())) }
	telemetryEndpointOverride = srv.URL
	telemetryClientFn = func() *http.Client { return srv.Client() }
	telemetryMu.Unlock()

	waitHit := func(label string) {
		t.Helper()
		select {
		case <-hitCh:
		case <-time.After(2 * time.Second):
			t.Fatalf("timed out waiting for telemetry hit: %s", label)
		}
	}

	// 1. Invalid serial must be ignored silently.
	ReportDeviceTelemetryAsync(srv.URL, "bad serial!", "v1.5.0", "F1C200S", "GC9503V", "prts", "toolbox", "v1.5.0")

	// 2. First valid report sends once.
	ReportDeviceTelemetryAsync(srv.URL, "EPM-2026-9901", "v1.5.0", "F1C200S", "GC9503V", "rhine", "toolbox", "v1.5.0")
	waitHit("first report")

	// 3. Duplicate (serial, fw_version) within 24h must be deduplicated.
	nowOffset.Store(int64(2 * time.Hour))
	ReportDeviceTelemetryAsync(srv.URL, "EPM-2026-9901", "v1.5.0", "F1C200S", "GC9503V", "rhine", "toolbox", "v1.5.0")
	select {
	case <-hitCh:
		t.Fatalf("duplicate telemetry within 24h should have been deduplicated")
	case <-time.After(150 * time.Millisecond):
	}

	// 4. New fw_version for same serial triggers a fresh report immediately.
	ReportDeviceTelemetryAsync(srv.URL, "EPM-2026-9901", "v1.5.1", "F1C200S", "GC9503V", "rhine", "toolbox", "v1.5.1")
	waitHit("upgraded fw report")

	// 5. Same (serial, fw_version) after 24h+ window is allowed again.
	nowOffset.Store(int64(25 * time.Hour))
	ReportDeviceTelemetryAsync(srv.URL, "EPM-2026-9901", "v1.5.0", "F1C200S", "GC9503V", "rhine", "android", "v1.5.1")
	waitHit("after 24h report")

	mu.Lock()
	defer mu.Unlock()
	if len(received) != 3 {
		t.Fatalf("expected 3 telemetry posts, got %d: %+v", len(received), received)
	}
	if received[0].Serial != "EPM-2026-9901" || received[0].FWVersion != "v1.5.0" || received[0].ClientType != "toolbox" {
		t.Fatalf("unexpected first telemetry payload: %+v", received[0])
	}
	if received[1].FWVersion != "v1.5.1" {
		t.Fatalf("unexpected second telemetry payload: %+v", received[1])
	}
	if received[2].ClientType != "android" {
		t.Fatalf("unexpected third telemetry payload: %+v", received[2])
	}
}

func TestReportDeviceTelemetryAsyncSuppressedUnderGoTestWithoutOverride(t *testing.T) {
	resetTelemetryStateForTest()
	defer resetTelemetryStateForTest()

	var clientCalls atomic.Int32
	telemetryMu.Lock()
	telemetryClientFn = func() *http.Client {
		clientCalls.Add(1)
		return &http.Client{Timeout: 500 * time.Millisecond}
	}
	telemetryMu.Unlock()

	ReportDeviceTelemetryAsync("", "EPM-TEST-0001", "v1.5.0", "F1C200S", "laowu", "prts", "toolbox", "v1.5.0")
	ReportDeviceTelemetryAsync(DefaultOfficialHubURL, "EPM-TEST-0002", "v1.5.0", "F1C200S", "laowu", "prts", "toolbox", "v1.5.0")
	ReportDeviceTelemetryForceAsync("", "EPM-TEST-0003", "v1.5.0", "v0.6", "laowu", "prts", "toolbox-fel", "v1.5.0")
	ReportDeviceTelemetryForceAsync(DefaultOfficialHubURL, "EPM-TEST-0004", "v1.5.0", "v0.6", "laowu", "prts", "android-fel", "v1.5.0")
	time.Sleep(80 * time.Millisecond)

	if got := clientCalls.Load(); got != 0 {
		t.Fatalf("expected 0 telemetry network calls under go test without override, got %d", got)
	}
}

func TestReportDeviceTelemetryForceAsyncBypasses24HourDedup(t *testing.T) {
	resetTelemetryStateForTest()
	defer resetTelemetryStateForTest()

	var (
		mu       sync.Mutex
		received []deviceTelemetryPayload
		hitCh    = make(chan struct{}, 8)
	)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var p deviceTelemetryPayload
		if err := json.NewDecoder(r.Body).Decode(&p); err != nil {
			http.Error(w, "bad json", http.StatusBadRequest)
			return
		}
		mu.Lock()
		received = append(received, p)
		mu.Unlock()
		hitCh <- struct{}{}
		w.WriteHeader(http.StatusNoContent)
	}))
	defer srv.Close()

	telemetryMu.Lock()
	telemetryEndpointOverride = srv.URL
	telemetryClientFn = func() *http.Client { return srv.Client() }
	telemetryMu.Unlock()

	waitHit := func(label string) {
		t.Helper()
		select {
		case <-hitCh:
		case <-time.After(2 * time.Second):
			t.Fatalf("timed out waiting for force telemetry hit: %s", label)
		}
	}

	// Normal report populates the 24h dedupe cache
	ReportDeviceTelemetryAsync(srv.URL, "EP-0203-1234ABCD", "v1.5.0", "v0.6", "laowu", "prts", "toolbox", "v1.5.0")
	waitHit("initial normal report")

	// Force report with identical (serial, fw) must bypass 24h dedupe immediately twice in a row
	ReportDeviceTelemetryForceAsync(srv.URL, "EP-0203-1234ABCD", "v1.5.0", "v0.6", "laowu", "prts", "toolbox-fel", "v1.5.0")
	waitHit("first force FEL report")
	ReportDeviceTelemetryForceAsync(srv.URL, "EP-0203-1234ABCD", "v1.5.0", "v0.6", "laowu", "prts", "toolbox-fel", "v1.5.0")
	waitHit("second force FEL report")

	mu.Lock()
	defer mu.Unlock()
	if len(received) != 3 {
		t.Fatalf("expected 3 telemetry posts (1 normal + 2 forced), got %d", len(received))
	}
	if received[1].ClientType != "toolbox-fel" || received[2].ClientType != "toolbox-fel" {
		t.Fatalf("unexpected forced client_type: %+v", received)
	}
}
