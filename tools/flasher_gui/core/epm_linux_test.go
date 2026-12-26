package core

import (
	"os"
	"path/filepath"
	"testing"
)

func writeFakeSysfsUSB(t *testing.T, root, name string, files map[string]string) {
	t.Helper()
	dir := filepath.Join(root, name)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatalf("mkdir %s failed: %v", dir, err)
	}
	for k, v := range files {
		if err := os.WriteFile(filepath.Join(dir, k), []byte(v+"\n"), 0o644); err != nil {
			t.Fatalf("write %s/%s failed: %v", name, k, err)
		}
	}
}

func TestLinuxSysfsUSBParsingAndDeviceClassification(t *testing.T) {
	sysfs := t.TempDir()

	// 1. Two ArkEPass EPM devices (one with serial, one duplicate/different)
	writeFakeSysfsUSB(t, sysfs, "1-2", map[string]string{
		"idVendor":  "1d6b",
		"idProduct": "0203",
		"busnum":    "1",
		"devnum":    "7",
		"serial":    "ep-0203-deadbeef",
		"product":   "ArkEpass RTOS",
	})
	// Interface entry must be ignored
	writeFakeSysfsUSB(t, sysfs, "1-2:1.0", map[string]string{
		"idVendor":  "1d6b",
		"idProduct": "0203",
		"busnum":    "1",
		"devnum":    "7",
	})
	// 2. Allwinner FEL device
	writeFakeSysfsUSB(t, sysfs, "1-4", map[string]string{
		"idVendor":  "1f3a",
		"idProduct": "efe8",
		"busnum":    "1",
		"devnum":    "12",
	})
	// 3. ArkEPass MTP device
	writeFakeSysfsUSB(t, sysfs, "2-1", map[string]string{
		"idVendor":  "1d6b",
		"idProduct": "0101",
		"busnum":    "2",
		"devnum":    "3",
		"serial":    "EPASS-RTOS-0001",
		"product":   "ArkEPass MTP",
	})
	// 4. Unrelated USB hub
	writeFakeSysfsUSB(t, sysfs, "usb1", map[string]string{
		"idVendor":  "1d6b",
		"idProduct": "0002",
		"busnum":    "1",
		"devnum":    "1",
		"product":   "xHCI Host Controller",
	})

	devs := parseLinuxSysfsUSBDevices(sysfs)
	if len(devs) != 4 {
		t.Fatalf("expected 4 parsed USB devices (ignoring 1-2:1.0), got %d: %+v", len(devs), devs)
	}

	var epmCnt, felCnt, mtpCnt int
	for _, d := range devs {
		if isLinuxArkEPassEPMDevice(d) {
			epmCnt++
			if d.DevNode != "/dev/bus/usb/001/007" {
				t.Fatalf("unexpected EPM DevNode: %q", d.DevNode)
			}
		}
		if isLinuxAllwinnerFELDevice(d) {
			felCnt++
			if d.DevNode != "/dev/bus/usb/001/012" {
				t.Fatalf("unexpected FEL DevNode: %q", d.DevNode)
			}
		}
		if isLinuxArkEPassMTPDevice(d) {
			mtpCnt++
			if d.DevNode != "/dev/bus/usb/002/003" {
				t.Fatalf("unexpected MTP DevNode: %q", d.DevNode)
			}
		}
	}
	if epmCnt != 1 || felCnt != 1 || mtpCnt != 1 {
		t.Fatalf("classification mismatch: epm=%d fel=%d mtp=%d", epmCnt, felCnt, mtpCnt)
	}

	entries := buildLinuxEPMDeviceEntries(devs)
	if len(entries) != 1 {
		t.Fatalf("expected 1 EPM entry, got %d", len(entries))
	}
	if entries[0].ID != "EP-0203-DEADBEEF" || entries[0].Serial != "EP-0203-DEADBEEF" || entries[0].Path != "/dev/bus/usb/001/007" {
		t.Fatalf("unexpected EPM entry: %+v", entries[0])
	}

	// Duplicate serials must fall back to unique DevNode as ID
	writeFakeSysfsUSB(t, sysfs, "1-3", map[string]string{
		"idVendor":  "1d6b",
		"idProduct": "0203",
		"busnum":    "1",
		"devnum":    "9",
		"serial":    "ep-0203-deadbeef",
	})
	dupEntries := buildLinuxEPMDeviceEntries(parseLinuxSysfsUSBDevices(sysfs))
	if len(dupEntries) != 2 {
		t.Fatalf("expected 2 EPM entries with duplicate serial, got %d", len(dupEntries))
	}
	if dupEntries[0].ID == dupEntries[1].ID {
		t.Fatalf("duplicate serial entries must have distinct IDs: %+v", dupEntries)
	}
}

func TestLinuxUSBFSBulkIoctlABI(t *testing.T) {
	if sz := usbdevfsBulkTransferSizeForPtrSize(8); sz != 24 {
		t.Fatalf("64-bit usbdevfs_bulktransfer size = %d, want 24", sz)
	}
	if sz := usbdevfsBulkTransferSizeForPtrSize(4); sz != 16 {
		t.Fatalf("32-bit usbdevfs_bulktransfer size = %d, want 16", sz)
	}
	if ioctl64 := usbdevfsBulkIoctlForPtrSize(8); ioctl64 != 0xC0185502 {
		t.Fatalf("64-bit USBDEVFS_BULK = 0x%X, want 0xC0185502", ioctl64)
	}
	if ioctl32 := usbdevfsBulkIoctlForPtrSize(4); ioctl32 != 0xC0105502 {
		t.Fatalf("32-bit USBDEVFS_BULK = 0x%X, want 0xC0105502", ioctl32)
	}
	if got := formatLinuxUSBDevNode(3, 14); got != "/dev/bus/usb/003/014" {
		t.Fatalf("formatLinuxUSBDevNode(3, 14) = %q", got)
	}
}
