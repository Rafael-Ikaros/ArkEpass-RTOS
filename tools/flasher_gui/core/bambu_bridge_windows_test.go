//go:build windows

package core

import (
	"net"
	"testing"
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
