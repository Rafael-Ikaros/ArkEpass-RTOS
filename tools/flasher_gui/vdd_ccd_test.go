//go:build windows

package main

import (
	"testing"
	"time"
	"unsafe"
)

func TestCCDWin32StructABISizes(t *testing.T) {
	if got := unsafe.Sizeof(vddDisplayDeviceW{}); got != 840 {
		t.Fatalf("DISPLAY_DEVICEW size = %d, want 840", got)
	}
	if got := unsafe.Sizeof(vddDevModeW{}); got != 220 {
		t.Fatalf("DEVMODEW size = %d, want 220", got)
	}
	if got := unsafe.Sizeof(ccdPathInfo{}); got != 72 {
		t.Fatalf("DISPLAYCONFIG_PATH_INFO size = %d, want 72", got)
	}
	if got := unsafe.Sizeof(ccdModeInfo{}); got != 64 {
		t.Fatalf("DISPLAYCONFIG_MODE_INFO size = %d, want 64", got)
	}
	if got := unsafe.Sizeof(ccdSrcDeviceName{}); got != 84 {
		t.Fatalf("DISPLAYCONFIG_SOURCE_DEVICE_NAME size = %d, want 84", got)
	}
	if got := unsafe.Sizeof(ccdTgtDeviceName{}); got != 420 {
		t.Fatalf("DISPLAYCONFIG_TARGET_DEVICE_NAME size = %d, want 420", got)
	}
}

func TestSanitizeVDDLayoutAndTargetMatch(t *testing.T) {
	got := sanitizeVDDLayout(vddScreenLayout{}, 1920)
	if got.X != 1920 || got.Y != 0 || got.W != 640 || got.H != 360 || got.Hz != 60 {
		t.Fatalf("unexpected default layout: %+v", got)
	}

	custom := sanitizeVDDLayout(vddScreenLayout{X: 2560, Y: 100, W: 360, H: 640, Rotate: 1, Hz: 60}, 1920)
	if custom.X != 2560 || custom.W != 360 || custom.H != 640 || custom.Rotate != 1 {
		t.Fatalf("custom layout lost: %+v", custom)
	}

	bad := sanitizeVDDLayout(vddScreenLayout{W: 9999, H: 9999, Rotate: 9, Hz: 5}, 3840)
	if bad.W != 640 || bad.H != 360 || bad.X != 3840 || bad.Hz != 60 {
		t.Fatalf("invalid layout not reset: %+v", bad)
	}

	if !isMttVDDTargetPath(`\\?\DISPLAY#MTT1337#1&8713bca&0&UID0#{e6f07b5f}`) {
		t.Fatalf("expected #MTT1337# path to match")
	}
	if isMttVDDTargetPath(`\\?\DISPLAY#DELA145#5&1234&0&UID256`) {
		t.Fatalf("real monitor must NOT match MttVDD")
	}
}

func TestCastDecodeAckAndFallbackHealth(t *testing.T) {
	t0 := time.Unix(1000, 0)

	// Within 1.5s grace window after start, no ACK yet -> healthy
	if err := checkH264DecodeHealth(t0, time.Time{}, false, t0.Add(1400*time.Millisecond), 1500*time.Millisecond); err != nil {
		t.Fatalf("expected grace period OK, got %v", err)
	}
	// Past 1.5s with zero ACK -> must trigger fallback
	if err := checkH264DecodeHealth(t0, time.Time{}, false, t0.Add(1600*time.Millisecond), 1500*time.Millisecond); err == nil {
		t.Fatalf("expected timeout fallback error after 1.5s without CK 65")
	}
	// Fresh CK 65 (ok=1) heartbeat keeps stream healthy
	ack := t0.Add(1500 * time.Millisecond)
	if err := checkH264DecodeHealth(t0, ack, false, t0.Add(2500*time.Millisecond), 1500*time.Millisecond); err != nil {
		t.Fatalf("expected healthy stream with fresh CK 65, got %v", err)
	}
	// Stale CK 65 (>1.5s old) -> must trigger fallback
	if err := checkH264DecodeHealth(t0, ack, false, t0.Add(3100*time.Millisecond), 1500*time.Millisecond); err == nil {
		t.Fatalf("expected stale CK 65 fallback error")
	}
	// Explicit device NACK (CK 65 param=0) -> immediate fallback even at t=100ms
	if err := checkH264DecodeHealth(t0, ack, true, t0.Add(100*time.Millisecond), 1500*time.Millisecond); err == nil {
		t.Fatalf("expected immediate fallback on CK 65 NACK")
	}
}
