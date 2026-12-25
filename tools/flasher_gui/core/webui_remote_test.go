package core

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

func TestExecRemoteCommandPrefersEPMWithoutHTTPStall(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return newMockEPMDevice(), nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppState()
	defer app.shutdown()

	// Point targetIP at RFC 5737 TEST-NET-1 blackhole so any HTTP attempt would stall.
	app.mu.Lock()
	app.targetIP = "192.0.2.1"
	app.rndis.Online = false
	app.mu.Unlock()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("mock EPM probe failed: %v", err)
	}

	start := time.Now()
	out, via, err := app.execRemoteCommandTimeout("ota status", 5*time.Second)
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("execRemoteCommandTimeout failed: %v", err)
	}
	if via != "EPM" {
		t.Fatalf("via = %q, want EPM", via)
	}
	if !strings.Contains(out, "active_slot=") {
		t.Fatalf("unexpected EPM command output: %q", out)
	}
	if elapsed >= 500*time.Millisecond {
		t.Fatalf("EPM command took %v; expected instant routing without HTTP timeout stall", elapsed)
	}
}

func TestExecRemoteCommandPrefersHTTPWhenRNDISOnline(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return nil, fmt.Errorf("no EPM device")
	})
	defer SetEPMTransportOpener(nil)

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/cmd" {
			_, _ = w.Write([]byte("HTTP_OK:" + r.URL.Query().Get("c")))
			return
		}
		http.NotFound(w, r)
	}))
	defer ts.Close()

	app := newAppState()
	defer app.shutdown()

	app.mu.Lock()
	app.targetIP = ts.Listener.Addr().String()
	app.rndis.Online = true
	app.mu.Unlock()

	out, via, err := app.execRemoteCommandTimeout("info", 3*time.Second)
	if err != nil {
		t.Fatalf("execRemoteCommandTimeout over HTTP failed: %v", err)
	}
	if via != "Wi-Fi" {
		t.Fatalf("via = %q, want Wi-Fi", via)
	}
	if out != "HTTP_OK:info" {
		t.Fatalf("out = %q, want HTTP_OK:info", out)
	}
}

func TestExecRemoteCommandHTTPFallbackClearsStaleEPMState(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return newMockEPMDevice(), nil
	})
	defer SetEPMTransportOpener(nil)

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/cmd" {
			_, _ = w.Write([]byte("HTTP_FALLBACK:" + r.URL.Query().Get("c")))
			return
		}
		http.NotFound(w, r)
	}))
	defer ts.Close()

	app := newAppState()
	defer app.shutdown()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("initial mock EPM probe failed: %v", err)
	}
	_, epmBefore, _, _, _ := app.appStore.Snapshot()
	if !epmBefore.Connected {
		t.Fatalf("expected epm.Connected=true after Probe()")
	}

	// Simulate device switching away from EPM while HTTP (RNDIS/Wi-Fi) is reachable.
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return nil, fmt.Errorf("epm disconnected")
	})
	app.mu.Lock()
	app.targetIP = ts.Listener.Addr().String()
	app.rndis.Online = false
	app.mu.Unlock()

	out, via, err := app.execRemoteCommandTimeout("info", 3*time.Second)
	if err != nil {
		t.Fatalf("execRemoteCommandTimeout fallback to HTTP failed: %v", err)
	}
	if via != "Wi-Fi" {
		t.Fatalf("via = %q, want Wi-Fi", via)
	}
	if out != "HTTP_FALLBACK:info" {
		t.Fatalf("out = %q, want HTTP_FALLBACK:info", out)
	}

	_, epmAfter, _, _, _ := app.appStore.Snapshot()
	if epmAfter.Connected {
		t.Fatalf("expected epm.Connected=false after HTTP fallback, got true")
	}
}

func TestRemoteCmdSwitchUSBRNDISClearsEPMConnected(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return newMockEPMDevice(), nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppState()
	defer app.shutdown()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("initial mock EPM probe failed: %v", err)
	}
	_, epmBefore, _, _, _ := app.appStore.Snapshot()
	if !epmBefore.Connected {
		t.Fatalf("expected epm.Connected=true before switching USB mode")
	}

	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	resp, err := http.Post(baseURL+"/api/remote/cmd", "application/json", strings.NewReader(`{"cmd":"usb mode rndis"}`))
	if err != nil {
		t.Fatalf("POST /api/remote/cmd failed: %v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("status = %d, want 200", resp.StatusCode)
	}

	_, epmAfter, _, _, _ := app.appStore.Snapshot()
	if epmAfter.Connected {
		t.Fatalf("expected epm.Connected=false immediately after 'usb mode rndis', got true")
	}
}

func fetchAPIStateRNDISOnline(t *testing.T, baseURL string) bool {
	t.Helper()
	resp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	defer resp.Body.Close()
	var st map[string]any
	if err := json.NewDecoder(resp.Body).Decode(&st); err != nil {
		t.Fatalf("decode /api/state failed: %v", err)
	}
	rndis, ok := st["rndis"].(map[string]any)
	if !ok {
		t.Fatalf("missing rndis object in /api/state: %+v", st)
	}
	online, _ := rndis["online"].(bool)
	return online
}

func TestRemoteCmdSwitchUSBEPMClearsRNDISOnlineAndSuppressesRace(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return nil, fmt.Errorf("no EPM device yet")
	})
	defer SetEPMTransportOpener(nil)

	inflightStarted := make(chan struct{})
	releaseInflight := make(chan struct{})
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/api/cmd" {
			http.NotFound(w, r)
			return
		}
		cmd := r.URL.Query().Get("c")
		if cmd == "slow_meta" {
			close(inflightStarted)
			<-releaseInflight
			_, _ = w.Write([]byte("META_OK"))
			return
		}
		_, _ = w.Write([]byte("USB mode -> epm (rc=0)\n"))
	}))
	defer ts.Close()

	app := newAppState()
	defer app.shutdown()

	app.mu.Lock()
	app.targetIP = DefaultDeviceIP
	app.rndis.Online = true
	app.rndis.IP = DefaultDeviceIP
	app.remoteHTTPBaseURLFn = func(ip string) string {
		if ip == DefaultDeviceIP {
			return ts.URL
		}
		return ""
	}
	app.deviceProbeFn = func(ip string, timeout time.Duration) (string, bool) {
		// Simulate board still responding over RNDIS during its 200ms async switch window.
		return "ArkEPass (RNDIS)", true
	}
	app.mu.Unlock()

	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	if !fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("expected /api/state rndis.online=true before switching to EPM")
	}

	// Start an in-flight HTTP remote command (simulating background refreshDeviceMetaAsync/wifi status).
	inflightDone := make(chan error, 1)
	go func() {
		_, _, err := app.execRemoteCommandTimeout("slow_meta", 3*time.Second)
		inflightDone <- err
	}()
	<-inflightStarted

	// Trigger USB mode switch to EPM via /api/remote/cmd.
	resp, err := http.Post(baseURL+"/api/remote/cmd", "application/json", strings.NewReader(`{"cmd":"usb mode epm"}`))
	if err != nil {
		t.Fatalf("POST /api/remote/cmd failed: %v", err)
	}
	var res map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&res)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || res["error"] != nil {
		t.Fatalf("unexpected /api/remote/cmd response: status=%d body=%+v", resp.StatusCode, res)
	}
	if res["via"] != "RNDIS" {
		t.Fatalf("via = %v, want RNDIS", res["via"])
	}

	// Immediately after 'usb mode epm', /api/state must report rndis.online=false.
	if fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("expected /api/state rndis.online=false immediately after 'usb mode epm', got true")
	}

	// Release the in-flight HTTP command that finishes during the 200ms board disconnect window;
	// the suppression window must prevent it from flipping rndis.online back to true.
	close(releaseInflight)
	if err := <-inflightDone; err != nil {
		t.Fatalf("in-flight slow_meta request failed: %v", err)
	}
	if fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("in-flight HTTP response flipped rndis.online back to true during suppress window")
	}

	// A concurrent probeDeviceSync during the suppress window must also not mark USB RNDIS online.
	if online, _, _, _ := app.probeDeviceSync(false, false); online {
		t.Fatalf("probeDeviceSync returned online=true during USB switch suppress window")
	}
	if fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("probeDeviceSync flipped rndis.online back to true during suppress window")
	}

	// Verify the 'epass' CLI alias behaves identically and does not mark EPM disconnected.
	app.mu.Lock()
	app.rndis.Online = true
	app.rndisSuppressUntil = time.Time{}
	app.mu.Unlock()

	resp2, err := http.Post(baseURL+"/api/remote/cmd", "application/json", strings.NewReader(`{"cmd":"usb mode epass"}`))
	if err != nil {
		t.Fatalf("POST /api/remote/cmd (epass) failed: %v", err)
	}
	resp2.Body.Close()
	if fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("expected rndis.online=false immediately after 'usb mode epass', got true")
	}
}

func TestRemoteCmdSwitchUSBMTPAndWiFiPreservation(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return newMockEPMDevice(), nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppState()
	defer app.shutdown()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("mock EPM probe failed: %v", err)
	}
	app.mu.Lock()
	app.targetIP = DefaultDeviceIP
	app.rndis.Online = true
	app.rndis.IP = DefaultDeviceIP
	app.mu.Unlock()

	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	// Switching to MTP tears down both USB EPM and USB RNDIS.
	resp, err := http.Post(baseURL+"/api/remote/cmd", "application/json", strings.NewReader(`{"cmd":"usb mode mtp"}`))
	if err != nil {
		t.Fatalf("POST /api/remote/cmd (mtp) failed: %v", err)
	}
	resp.Body.Close()

	_, epmAfter, _, _, _ := app.appStore.Snapshot()
	if epmAfter.Connected {
		t.Fatalf("expected epm.Connected=false after 'usb mode mtp'")
	}
	if fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("expected rndis.online=false after 'usb mode mtp'")
	}

	// When targeting a Wi-Fi LAN IP (not DefaultDeviceIP), 'usb mode epm' must keep Wi-Fi HTTP online=true.
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/cmd" {
			_, _ = w.Write([]byte("USB mode -> epm (rc=0)\n"))
			return
		}
		http.NotFound(w, r)
	}))
	defer ts.Close()

	SetEPMTransportOpener(func() (EPMTransport, error) {
		return nil, fmt.Errorf("no EPM device")
	})
	app.mu.Lock()
	app.targetIP = ts.Listener.Addr().String()
	app.rndis.Online = true
	app.rndis.IP = ts.Listener.Addr().String()
	app.rndisSuppressUntil = time.Time{}
	app.mu.Unlock()

	respWiFi, err := http.Post(baseURL+"/api/remote/cmd", "application/json", strings.NewReader(`{"cmd":"usb mode epm"}`))
	if err != nil {
		t.Fatalf("POST /api/remote/cmd (wifi -> epm) failed: %v", err)
	}
	respWiFi.Body.Close()

	if !fetchAPIStateRNDISOnline(t, baseURL) {
		t.Fatalf("expected Wi-Fi target rndis.online to remain true after 'usb mode epm'")
	}
}

func TestEPMCommandClearsStaleUSBRNDISOnline(t *testing.T) {
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return newMockEPMDevice(), nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppState()
	defer app.shutdown()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("mock EPM probe failed: %v", err)
	}
	// Simulate stale USB RNDIS online state coexisting with active USB EPM.
	app.mu.Lock()
	app.targetIP = DefaultDeviceIP
	app.rndis.Online = true
	app.rndis.IP = DefaultDeviceIP
	app.mu.Unlock()

	_, via, err := app.execRemoteCommandTimeout("ota status", 3*time.Second)
	if err != nil {
		t.Fatalf("execRemoteCommandTimeout over EPM failed: %v", err)
	}
	if via != "EPM" {
		t.Fatalf("via = %q, want EPM", via)
	}
	app.mu.Lock()
	onlineAfter := app.rndis.Online
	app.mu.Unlock()
	if onlineAfter {
		t.Fatalf("expected stale USB rndis.Online=false after successful EPM command, got true")
	}
}
