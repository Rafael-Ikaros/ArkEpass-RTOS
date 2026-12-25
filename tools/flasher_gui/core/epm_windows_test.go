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
