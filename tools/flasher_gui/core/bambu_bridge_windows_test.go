//go:build windows

package core

import (
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"strings"
	"testing"
	"time"
)

func pickUnusedTCPPort(t *testing.T) int {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("failed to allocate unused port: %v", err)
	}
	port := ln.Addr().(*net.TCPAddr).Port
	_ = ln.Close()
	return port
}

func TestBambuBridgeNoAutoStartOnDirectRTSPSDevice(t *testing.T) {
	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	defer app.shutdown()

	// 1. Refreshing cloud printer list must NEVER auto-start the PC :6000 bridge
	app.onBambuDevicesRefreshedPlatform([]BambuDevice{
		{Name: "Bambu X2D", Serial: "01P00A0001", LANIP: "192.168.1.20"},
	})
	snap := app.bambuBridge.Snapshot("")
	if snap.Running {
		t.Fatalf("onBambuDevicesRefreshedPlatform must not auto-start :6000 bridge, got running snap=%+v", snap)
	}
	if snap.PrinterIP != "192.168.1.20" {
		t.Fatalf("expected default printer IP recorded as 192.168.1.20, got %q", snap.PrinterIP)
	}

	// 2. Simulate B0.1 (direct RTSPS :322 capable) connected via EPM
	app.appStore.mu.Lock()
	app.appStore.devInfo = EPMDeviceInfo{
		Connected: true,
		Model:     `ArkEPass B0.1 (10" 800x1280)`,
		Screen:    "800x1280",
		Display:   "800x1280 rev=4 scr=6",
	}
	app.appStore.mu.Unlock()
	if !app.isDirectRTSPSCapableDevice() {
		t.Fatalf("expected B0.1 to be recognized as direct RTSPS capable")
	}

	// Even if bambulab.txt has a residual camera_host/camera_port, B0.1 must NOT auto-start bridge
	freePort := pickUnusedTCPPort(t)
	app.onBambuConfigSyncedPlatform(ParsedBambuConfig{
		Found:      true,
		IP:         "192.168.1.20",
		CameraHost: "192.168.1.100",
		CameraPort: freePort,
	})
	if snap := app.bambuBridge.Snapshot(""); snap.Running {
		t.Fatalf("expected B0.1 config sync to never auto-start camera bridge, got snap=%+v", snap)
	}

	// 3. If a bridge was previously running, syncing a direct-RTSPS device must stop it
	if err := app.bambuBridge.Start("192.168.1.20", freePort, false, nil); err != nil {
		t.Fatalf("manual bridge Start failed: %v", err)
	}
	if !app.bambuBridge.Snapshot("").Running {
		t.Fatalf("expected manual bridge Start to be running")
	}
	app.onBambuConfigSyncedPlatform(ParsedBambuConfig{
		Found:      true,
		IP:         "192.168.1.20",
		CameraHost: "192.168.1.100",
		CameraPort: freePort,
	})
	if snap := app.bambuBridge.Snapshot(""); snap.Running {
		t.Fatalf("expected syncing B0.1 to stop redundant running camera bridge, got snap=%+v", snap)
	}

	// 4. For a legacy 32 MiB board (non-direct RTSPS), empty CameraHost keeps bridge stopped,
	// while explicit CameraHost still allows auto-starting the bridge.
	app.appStore.mu.Lock()
	app.appStore.devInfo = EPMDeviceInfo{
		Connected: true,
		Model:     "ArkEPass F1C100s v0.2",
		Screen:    "360x640",
		Display:   "360x640 rev=0 scr=0",
	}
	app.appStore.mu.Unlock()
	if app.isDirectRTSPSCapableDevice() {
		t.Fatalf("did not expect 32 MiB F1C100s v0.2 to be treated as direct RTSPS capable")
	}

	app.onBambuConfigSyncedPlatform(ParsedBambuConfig{
		Found:      true,
		IP:         "192.168.1.20",
		CameraHost: "",
	})
	if snap := app.bambuBridge.Snapshot(""); snap.Running {
		t.Fatalf("expected empty CameraHost to not start bridge")
	}

	freePort2 := pickUnusedTCPPort(t)
	app.onBambuConfigSyncedPlatform(ParsedBambuConfig{
		Found:      true,
		IP:         "192.168.1.20",
		CameraHost: "192.168.1.100",
		CameraPort: freePort2,
	})
	if snap := app.bambuBridge.Snapshot(""); !snap.Running {
		t.Fatalf("expected legacy 32 MiB board with explicit CameraHost to start bridge")
	}
	app.bambuBridge.Stop(false, nil)
}

func TestBambuBindStripsCameraHostAndSuppressesStaleOnDirectRTSPS(t *testing.T) {
	dev := newMockEPMDevice()
	dev.model = `ArkEPass B0.1 (10" 800x1280)`
	dev.screen = "800x1280"
	dev.display = "800x1280 rev=4 scr=6"

	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Seed a logged-in printer list and B0.1 device state + stale residual camera_host
	app.appStore.mu.Lock()
	app.appStore.devInfo = EPMDeviceInfo{
		Connected: true,
		Model:     dev.model,
		Screen:    dev.screen,
		Display:   dev.display,
	}
	app.appStore.mu.Unlock()

	app.mu.Lock()
	app.bambuDevices = []BambuDevice{
		{Name: "Bambu X2D", Serial: "01P00A0001", LANIP: "192.168.1.20", AccessCode: "12345678"},
	}
	app.bambuDeviceCfg = ParsedBambuConfig{
		Found:      true,
		IP:         "192.168.1.20",
		CameraHost: "10.99.99.99",
		CameraPort: 6000,
	}
	app.mu.Unlock()

	// 1. /api/state must force camera_host_stale = false on B0.1 direct-RTSPS device
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	_ = json.NewDecoder(stResp.Body).Decode(&st)
	stResp.Body.Close()
	bambuMap, _ := st["bambu"].(map[string]any)
	if bambuMap["camera_host_stale"] != false {
		t.Fatalf("expected camera_host_stale=false on B0.1, got %v", bambuMap["camera_host_stale"])
	}

	// 2. /api/bambu/bind on B0.1 must strip camera_host even if use_bridge=true is sent
	resp, err := http.Post(baseURL+"/api/bambu/bind", "application/json", strings.NewReader(
		`{"index":0,"lan_ip":"192.168.1.20","access_code":"12345678","cloud_only":false,"use_bridge":true,"camera_host":"192.168.1.100","camera_port":6000}`,
	))
	if err != nil {
		t.Fatalf("POST /api/bambu/bind failed: %v", err)
	}
	resp.Body.Close()

	var uploaded string
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		dev.mu.Lock()
		raw := append([]byte(nil), dev.files["assets/bambulab.txt"]...)
		dev.mu.Unlock()
		if len(raw) > 0 {
			uploaded = string(raw)
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if uploaded == "" {
		t.Fatalf("timed out waiting for bambulab.txt upload")
	}
	if strings.Contains(uploaded, "camera_host=") {
		t.Fatalf("expected B0.1 bind to omit camera_host, got:\n%s", uploaded)
	}

	// 3. When disconnected (no device) and use_bridge omitted, camera_host must also be stripped
	app.appStore.mu.Lock()
	app.appStore.devInfo = EPMDeviceInfo{}
	app.appStore.mu.Unlock()
	dev.mu.Lock()
	delete(dev.files, "assets/bambulab.txt")
	dev.mu.Unlock()

	resp2, err := http.Post(baseURL+"/api/bambu/bind", "application/json", strings.NewReader(
		`{"index":0,"lan_ip":"192.168.1.20","access_code":"12345678","cloud_only":false,"camera_host":"192.168.1.100","camera_port":6000}`,
	))
	if err != nil {
		t.Fatalf("POST /api/bambu/bind (no use_bridge) failed: %v", err)
	}
	resp2.Body.Close()

	uploaded = ""
	deadline = time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		dev.mu.Lock()
		raw := append([]byte(nil), dev.files["assets/bambulab.txt"]...)
		dev.mu.Unlock()
		if len(raw) > 0 {
			uploaded = string(raw)
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if uploaded == "" {
		t.Fatalf("timed out waiting for second bambulab.txt upload")
	}
	if strings.Contains(uploaded, "camera_host=") {
		t.Fatalf("expected bind without explicit use_bridge=true to omit camera_host, got:\n%s", uploaded)
	}

	// 4. On legacy 32 MiB F1C100s with explicit use_bridge=true, camera_host IS written
	app.appStore.mu.Lock()
	app.appStore.devInfo = EPMDeviceInfo{
		Connected: true,
		Model:     "ArkEPass F1C100s v0.2",
		Screen:    "360x640",
		Display:   "360x640 rev=0 scr=0",
	}
	app.appStore.mu.Unlock()
	dev.mu.Lock()
	delete(dev.files, "assets/bambulab.txt")
	dev.mu.Unlock()

	freePort := pickUnusedTCPPort(t)
	resp3, err := http.Post(baseURL+"/api/bambu/bind", "application/json", strings.NewReader(
		fmt.Sprintf(`{"index":0,"lan_ip":"192.168.1.20","access_code":"12345678","cloud_only":false,"use_bridge":true,"camera_host":"192.168.1.100","camera_port":%d}`, freePort),
	))
	if err != nil {
		t.Fatalf("POST /api/bambu/bind (legacy 32M with use_bridge=true) failed: %v", err)
	}
	resp3.Body.Close()
	defer app.bambuBridge.Stop(false, nil)

	uploaded = ""
	deadline = time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		dev.mu.Lock()
		raw := append([]byte(nil), dev.files["assets/bambulab.txt"]...)
		dev.mu.Unlock()
		if len(raw) > 0 {
			uploaded = string(raw)
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if uploaded == "" {
		t.Fatalf("timed out waiting for third bambulab.txt upload")
	}
	if !strings.Contains(uploaded, "camera_host=192.168.1.100") {
		t.Fatalf("expected legacy 32M bind with explicit use_bridge=true to write camera_host, got:\n%s", uploaded)
	}
}
