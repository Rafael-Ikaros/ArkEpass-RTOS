package core

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

const (
	epmVendorID uint16 = 0x1D6B
	epmProdID   uint16 = 0x0203
	mtpProdID1  uint16 = 0x0101
	mtpProdID2  uint16 = 0x0204
)

type linuxSysfsUSBDevice struct {
	SysfsDir  string
	DevNode   string
	VendorID  uint16
	ProductID uint16
	BusNum    int
	DevNum    int
	Serial    string
	Product   string
}

func formatLinuxUSBDevNode(busNum, devNum int) string {
	return fmt.Sprintf("/dev/bus/usb/%03d/%03d", busNum, devNum)
}

func readTrimmedSysfsFile(dir, name string) string {
	b, err := os.ReadFile(filepath.Join(dir, name))
	if err != nil {
		return ""
	}
	return strings.TrimSpace(string(b))
}

func parseHexUint16(s string) (uint16, bool) {
	s = strings.TrimSpace(strings.TrimPrefix(strings.ToLower(s), "0x"))
	if s == "" {
		return 0, false
	}
	v, err := strconv.ParseUint(s, 16, 16)
	if err != nil {
		return 0, false
	}
	return uint16(v), true
}

// parseLinuxSysfsUSBDevices enumerates USB devices from a Linux sysfs root
// (typically /sys/bus/usb/devices) without CGO or external libraries.
func parseLinuxSysfsUSBDevices(sysfsRoot string) []linuxSysfsUSBDevice {
	entries, err := os.ReadDir(sysfsRoot)
	if err != nil {
		return nil
	}
	var out []linuxSysfsUSBDevice
	for _, de := range entries {
		name := de.Name()
		// Skip USB interface entries such as "1-2:1.0"
		if strings.Contains(name, ":") {
			continue
		}
		devDir := filepath.Join(sysfsRoot, name)
		vid, okV := parseHexUint16(readTrimmedSysfsFile(devDir, "idVendor"))
		pid, okP := parseHexUint16(readTrimmedSysfsFile(devDir, "idProduct"))
		if !okV || !okP {
			continue
		}
		busNum, errB := strconv.Atoi(readTrimmedSysfsFile(devDir, "busnum"))
		devNum, errD := strconv.Atoi(readTrimmedSysfsFile(devDir, "devnum"))
		if errB != nil || errD != nil || busNum <= 0 || devNum <= 0 {
			continue
		}
		out = append(out, linuxSysfsUSBDevice{
			SysfsDir:  devDir,
			DevNode:   formatLinuxUSBDevNode(busNum, devNum),
			VendorID:  vid,
			ProductID: pid,
			BusNum:    busNum,
			DevNum:    devNum,
			Serial:    strings.TrimSpace(readTrimmedSysfsFile(devDir, "serial")),
			Product:   strings.TrimSpace(readTrimmedSysfsFile(devDir, "product")),
		})
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].BusNum != out[j].BusNum {
			return out[i].BusNum < out[j].BusNum
		}
		if out[i].DevNum != out[j].DevNum {
			return out[i].DevNum < out[j].DevNum
		}
		return out[i].SysfsDir < out[j].SysfsDir
	})
	return out
}

func isLinuxArkEPassEPMDevice(d linuxSysfsUSBDevice) bool {
	return d.VendorID == epmVendorID && d.ProductID == epmProdID
}

func isLinuxAllwinnerFELDevice(d linuxSysfsUSBDevice) bool {
	return d.VendorID == FELVendorID && d.ProductID == FELProductID
}

func isLinuxArkEPassMTPDevice(d linuxSysfsUSBDevice) bool {
	if d.VendorID != epmVendorID {
		return false
	}
	if d.ProductID == mtpProdID1 || d.ProductID == mtpProdID2 {
		return true
	}
	return strings.Contains(strings.ToUpper(d.Product), "MTP")
}

func buildLinuxEPMDeviceEntries(devs []linuxSysfsUSBDevice) []EPMDeviceEntry {
	var epmDevs []linuxSysfsUSBDevice
	serialCounts := make(map[string]int)
	for _, d := range devs {
		if !isLinuxArkEPassEPMDevice(d) {
			continue
		}
		epmDevs = append(epmDevs, d)
		if s := strings.ToUpper(strings.TrimSpace(d.Serial)); s != "" {
			serialCounts[s]++
		}
	}
	if len(epmDevs) == 0 {
		return nil
	}
	out := make([]EPMDeviceEntry, 0, len(epmDevs))
	for _, d := range epmDevs {
		ser := strings.ToUpper(strings.TrimSpace(d.Serial))
		id := ser
		if id == "" || serialCounts[ser] > 1 {
			id = d.DevNode
		}
		label := ser
		if label == "" {
			label = fmt.Sprintf("USB-%03d-%03d", d.BusNum, d.DevNum)
		}
		out = append(out, EPMDeviceEntry{
			ID:     id,
			Serial: ser,
			Path:   d.DevNode,
			Label:  label,
		})
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Label != out[j].Label {
			return out[i].Label < out[j].Label
		}
		return out[i].Path < out[j].Path
	})
	return out
}

// usbdevfsBulkTransferSizeForPtrSize returns the ABI size of Linux struct usbdevfs_bulktransfer:
// 24 bytes on 64-bit kernels (3x uint32 + 4B pad + 8B pointer) and 16 bytes on 32-bit kernels.
func usbdevfsBulkTransferSizeForPtrSize(ptrBytes int) uintptr {
	if ptrBytes == 8 {
		return 24
	}
	return 16
}

// usbdevfsBulkIoctlForPtrSize computes Linux USBDEVFS_BULK (_IOWR('U', 2, struct usbdevfs_bulktransfer)):
// 0xC0185502 on 64-bit, 0xC0105502 on 32-bit.
func usbdevfsBulkIoctlForPtrSize(ptrBytes int) uintptr {
	return uintptr(0xC0005502) | (usbdevfsBulkTransferSizeForPtrSize(ptrBytes) << 16)
}
