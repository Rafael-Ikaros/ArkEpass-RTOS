//go:build windows

package core

import (
	"reflect"
	"testing"
)

func TestFilterDevicePathsByVIDPID(t *testing.T) {
	raw := []string{
		`\\?\usb#vid_1234&pid_5678#abc#{a5dcbf10-6530-11d2-901f-00c04fb951ed}`,
		`\\?\usb#vid_1d6b&pid_0203#epass01#{a5dcbf10-6530-11d2-901f-00c04fb951ed}`,
		`\\?\USB#VID_1D6B&PID_0203#EPASS01#{A5DCBF10-6530-11D2-901F-00C04FB951ED}`,
		`\\?\usb#vid_1d6b&pid_0203&mi_00#epass02#{a5dcbf10-6530-11d2-901f-00c04fb951ed}`,
		"",
	}
	got := filterDevicePathsByVIDPID(raw, epmFallbackVIDPID)
	want := []string{
		`\\?\usb#vid_1d6b&pid_0203#epass01#{a5dcbf10-6530-11d2-901f-00c04fb951ed}`,
		`\\?\usb#vid_1d6b&pid_0203&mi_00#epass02#{a5dcbf10-6530-11d2-901f-00c04fb951ed}`,
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("filterDevicePathsByVIDPID mismatch:\n got=%v\nwant=%v", got, want)
	}
	if empty := filterDevicePathsByVIDPID(raw, "vid_ffff&pid_ffff"); len(empty) != 0 {
		t.Fatalf("expected no matches for bogus VID/PID, got %v", empty)
	}
}

func TestFindEPMDevicePathsByVIDPIDUsesValidUSBGUID(t *testing.T) {
	// Verifies SetupDiGetClassDevsW + SetupDiEnumDeviceInterfaces succeed with
	// GUID_DEVINTERFACE_USB_DEVICE (non-nil GUID) on Windows without error or panic.
	if usbDeviceInterfaceGUID.Data1 != 0xA5DCBF10 {
		t.Fatalf("unexpected usbDeviceInterfaceGUID: %+v", usbDeviceInterfaceGUID)
	}
	allUSB := findEPMDevicePathsByGUIDLimit(&usbDeviceInterfaceGUID, 256)
	t.Logf("GUID_DEVINTERFACE_USB_DEVICE enumerated %d present USB device interface(s)", len(allUSB))

	if paths := findEPMDevicePathsByVIDPID("vid_0000&pid_0000"); len(paths) != 0 {
		t.Fatalf("unexpected match for vid_0000&pid_0000: %v", paths)
	}
}

func TestExtractEPMSerialAndMultiDeviceSelection(t *testing.T) {
	paths := []string{
		`\\?\usb#vid_1d6b&pid_0203#ep-0203-44dc0dd1#{0d8e9a49-5db7-4d38-88a0-5a8c5a9a6401}`,
		`\\?\USB#VID_1D6B&PID_0203#ep-0203-11aa22bb#{0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}`,
		`\\?\usb#vid_1d6b&pid_0203#ep-0203-44dc0dd1#{0d8e9a49-5db7-4d38-88a0-5a8c5a9a6401}`, // duplicate
		`\\?\usb#vid_1d6b&pid_0203#6&1a2b3c4d&0&2#{0d8e9a49-5db7-4d38-88a0-5a8c5a9a6401}`,    // legacy without USB serial
	}

	if got := ExtractEPMSerialFromPath(paths[0]); got != "EP-0203-44DC0DD1" {
		t.Fatalf("expected EP-0203-44DC0DD1, got %q", got)
	}
	if got := ExtractEPMSerialFromPath(paths[3]); got != "" {
		t.Fatalf("expected empty serial for port-based instance ID, got %q", got)
	}

	entries := BuildEPMDeviceEntriesFromPaths(paths)
	if len(entries) != 3 {
		t.Fatalf("expected 3 deduplicated entries, got %d: %+v", len(entries), entries)
	}
	if entries[0].ID != "EP-0203-11AA22BB" || entries[1].ID != "EP-0203-44DC0DD1" {
		t.Fatalf("unexpected sorted entries: %+v", entries)
	}

	// Selecting the second device by lowercase serial must put it first
	ordered := OrderEPMDeviceEntries(entries, "ep-0203-44dc0dd1")
	if ordered[0].ID != "EP-0203-44DC0DD1" {
		t.Fatalf("expected EP-0203-44DC0DD1 first, got %+v", ordered)
	}
	resolved, ok := ResolveSelectedEPMDevice(entries, "ep-0203-44dc0dd1")
	if !ok || resolved.ID != "EP-0203-44DC0DD1" {
		t.Fatalf("ResolveSelectedEPMDevice failed: ok=%v got=%+v", ok, resolved)
	}

	// Unplugged selected device falls back cleanly to first remaining device
	fallback, ok := ResolveSelectedEPMDevice(entries, "EP-0203-UNPLUGGED")
	if !ok || fallback.ID != entries[0].ID {
		t.Fatalf("expected fallback to %q, got ok=%v %+v", entries[0].ID, ok, fallback)
	}
}
