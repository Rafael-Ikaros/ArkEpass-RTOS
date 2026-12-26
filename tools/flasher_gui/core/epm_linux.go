//go:build linux && !android

package core

import (
	"errors"
	"fmt"
	"runtime"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

const (
	linuxSysfsUSBDevicesRoot = "/sys/bus/usb/devices"

	// Linux usbfs ioctl numbers (<linux/usbdevice_fs.h>)
	usbdevfsClaimInterface   uintptr = 0x8004550f
	usbdevfsReleaseInterface uintptr = 0x80045510
	usbdevfsClearHalt        uintptr = 0x80045515
	usbdevfsDisconnectCode   int32   = 0x00005516

	linuxFELPipeOut uint32 = 0x01
	linuxFELPipeIn  uint32 = 0x82
	linuxUSBMaxBulk int    = 16384
)

// usbdevfsBulkTransfer matches Linux kernel `struct usbdevfs_bulktransfer`:
//   - 64-bit: ep(4) + len(4) + timeout(4) + pad(4) + data(8) = 24 bytes (ioctl 0xC0185502)
//   - 32-bit: ep(4) + len(4) + timeout(4) + data(4)          = 16 bytes (ioctl 0xC0105502)
type usbdevfsBulkTransfer struct {
	ep      uint32
	length  uint32
	timeout uint32
	data    uintptr
}

type usbdevfsIoctl struct {
	ifno      int32
	ioctlCode int32
	data      uintptr
}

var (
	usbdevfsBulkIoctl = uintptr(0xC0005502) | (unsafe.Sizeof(usbdevfsBulkTransfer{}) << 16)
	usbdevfsIoctlCmd  = uintptr(0xC0005512) | (unsafe.Sizeof(usbdevfsIoctl{}) << 16)
)

// MTPDeviceStatus describes whether an ArkEPass device is attached in USB MTP mode.
type MTPDeviceStatus struct {
	Connected bool   `json:"connected"`
	Count     int    `json:"count"`
	Name      string `json:"name"`
	Serial    string `json:"serial"`
}

// linuxUSBBulkTransport implements both EPMTransport and FELBulkTransport using
// pure-Go Linux usbfs ioctls (zero CGO, zero libusb runtime dependency).
type linuxUSBBulkTransport struct {
	mu        sync.Mutex
	fd        int
	devNode   string
	ifaceNum  uint32
	claimed   bool
	epOut     uint32
	epIn      uint32
	timeoutMs uint32
}

func init() {
	SetFELPresenceChecker(func() bool {
		for _, d := range parseLinuxSysfsUSBDevices(linuxSysfsUSBDevicesRoot) {
			if isLinuxAllwinnerFELDevice(d) {
				return true
			}
		}
		return false
	})
	SetFELTransportOpener(openLinuxFELTransport)
}

func formatLinuxUSBPermError(devNode string, err error) error {
	if errors.Is(err, syscall.EACCES) || errors.Is(err, syscall.EPERM) {
		return fmt.Errorf("打开 USB 设备 %s 权限不足（%v）：请运行随附的 `sudo ./install-udev.sh` 安装 udev 规则后重插设备，或使用 sudo 运行", devNode, err)
	}
	return fmt.Errorf("打开 USB 设备 %s 失败: %w", devNode, err)
}

func openLinuxUSBBulk(devNode string, ifaceNum, epOut, epIn, timeoutMs uint32) (*linuxUSBBulkTransport, error) {
	fd, err := syscall.Open(devNode, syscall.O_RDWR|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, formatLinuxUSBPermError(devNode, err)
	}

	ifno := ifaceNum
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsClaimInterface, uintptr(unsafe.Pointer(&ifno)))
	if errno == syscall.EBUSY {
		// Detach kernel driver on this interface if busy, then retry claim.
		disc := usbdevfsIoctl{ifno: int32(ifaceNum), ioctlCode: usbdevfsDisconnectCode}
		_, _, _ = syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsIoctlCmd, uintptr(unsafe.Pointer(&disc)))
		_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsClaimInterface, uintptr(unsafe.Pointer(&ifno)))
	}
	if errno != 0 {
		_ = syscall.Close(fd)
		if errno == syscall.EACCES || errno == syscall.EPERM {
			return nil, formatLinuxUSBPermError(devNode, errno)
		}
		return nil, fmt.Errorf("USBDEVFS_CLAIMINTERFACE(%s, iface=%d) 失败: %v", devNode, ifaceNum, errno)
	}

	if timeoutMs == 0 {
		timeoutMs = epmDefaultTimeoutMs
	}
	return &linuxUSBBulkTransport{
		fd:        fd,
		devNode:   devNode,
		ifaceNum:  ifaceNum,
		claimed:   true,
		epOut:     epOut,
		epIn:      epIn,
		timeoutMs: timeoutMs,
	}, nil
}

func (t *linuxUSBBulkTransport) bulkTransfer(ep uint32, p []byte) (int, error) {
	t.mu.Lock()
	fd := t.fd
	tmo := t.timeoutMs
	t.mu.Unlock()
	if fd < 0 {
		return 0, fmt.Errorf("Linux USB 传输已关闭")
	}
	if len(p) == 0 {
		return 0, nil
	}
	req := usbdevfsBulkTransfer{
		ep:      ep,
		length:  uint32(len(p)),
		timeout: tmo,
		data:    uintptr(unsafe.Pointer(&p[0])),
	}
	for {
		n, _, errno := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsBulkIoctl, uintptr(unsafe.Pointer(&req)))
		runtime.KeepAlive(p)
		if errno == syscall.EINTR {
			continue
		}
		if errno != 0 {
			if errno == syscall.EPIPE {
				e := ep
				_, _, _ = syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsClearHalt, uintptr(unsafe.Pointer(&e)))
			}
			return 0, fmt.Errorf("USBDEVFS_BULK(ep=0x%02X, len=%d) 失败: %v", ep, len(p), errno)
		}
		return int(n), nil
	}
}

func (t *linuxUSBBulkTransport) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	total := 0
	for total < len(p) {
		chunk := p[total:]
		if len(chunk) > linuxUSBMaxBulk {
			chunk = chunk[:linuxUSBMaxBulk]
		}
		n, err := t.bulkTransfer(t.epOut, chunk)
		if err != nil {
			return total, err
		}
		if n <= 0 {
			return total, fmt.Errorf("Linux USB Bulk OUT 写入 0 字节")
		}
		total += n
	}
	return total, nil
}

func (t *linuxUSBBulkTransport) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	chunk := p
	if len(chunk) > linuxUSBMaxBulk {
		chunk = chunk[:linuxUSBMaxBulk]
	}
	return t.bulkTransfer(t.epIn, chunk)
}

func (t *linuxUSBBulkTransport) SetReadTimeout(timeoutMs uint32) error {
	if timeoutMs < 100 {
		timeoutMs = 100
	}
	t.mu.Lock()
	t.timeoutMs = timeoutMs
	t.mu.Unlock()
	return nil
}

func (t *linuxUSBBulkTransport) Close() error {
	t.mu.Lock()
	fd := t.fd
	claimed := t.claimed
	ifaceNum := t.ifaceNum
	t.fd = -1
	t.claimed = false
	t.mu.Unlock()

	if fd < 0 {
		return nil
	}
	if claimed {
		ifno := ifaceNum
		_, _, _ = syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), usbdevfsReleaseInterface, uintptr(unsafe.Pointer(&ifno)))
	}
	return syscall.Close(fd)
}

// FindEPMDevicePaths returns the /dev/bus/usb/BBB/DDD paths of all connected ArkEPass EPM devices.
func FindEPMDevicePaths() []string {
	entries := defaultListEPMDevices()
	if len(entries) == 0 {
		return nil
	}
	out := make([]string, 0, len(entries))
	for _, e := range entries {
		if e.Path != "" {
			out = append(out, e.Path)
		}
	}
	return out
}

func defaultListEPMDevices() []EPMDeviceEntry {
	return buildLinuxEPMDeviceEntries(parseLinuxSysfsUSBDevices(linuxSysfsUSBDevicesRoot))
}

func probeEPMDeviceModelByPath(entry EPMDeviceEntry) string {
	if strings.TrimSpace(entry.Path) == "" {
		return ""
	}
	tr, err := openLinuxUSBBulk(entry.Path, 0, epmPipeOut, epmPipeIn, 800)
	if err != nil {
		return ""
	}
	c := NewEPMClient(tr)
	defer c.Close()
	if err := c.Hello(); err != nil {
		return ""
	}
	info, err := c.DevInfo()
	if err != nil || info == nil {
		return ""
	}
	return strings.TrimSpace(info.Model)
}

func defaultOpenEPMTransport() (EPMTransport, error) {
	entries := defaultListEPMDevices()
	if len(entries) == 0 {
		return nil, fmt.Errorf("未检测到 ePass 设备管理器 (1d6b:0203) USB 设备，请确认设备已切至 EPASS 模式并检查 udev 权限")
	}

	selID := GetSelectedEPMDeviceID()
	candidates := OrderEPMDeviceEntries(entries, selID)
	if selID != "" && len(candidates) > 0 && epmEntryMatchesSelection(candidates[0], selID) {
		candidates = candidates[:1]
	}

	var lastErr error
	for _, entry := range candidates {
		tr, err := openLinuxUSBBulk(entry.Path, 0, epmPipeOut, epmPipeIn, epmDefaultTimeoutMs)
		if err != nil {
			lastErr = err
			continue
		}
		setLastOpenedEPMDevice(entry)
		return tr, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("无法打开 Linux ePass USB 设备")
	}
	return nil, lastErr
}

func openLinuxFELTransport() (FELBulkTransport, error) {
	devs := parseLinuxSysfsUSBDevices(linuxSysfsUSBDevicesRoot)
	var lastErr error
	for _, d := range devs {
		if !isLinuxAllwinnerFELDevice(d) {
			continue
		}
		tr, err := openLinuxUSBBulk(d.DevNode, 0, linuxFELPipeOut, linuxFELPipeIn, felDefaultTimeout)
		if err != nil {
			lastErr = err
			continue
		}
		return tr, nil
	}
	if lastErr != nil {
		return nil, lastErr
	}
	return nil, fmt.Errorf("未检测到全志 USB FEL 刷机设备 (1f3a:efe8)")
}

// ProbeMTPDevice performs a lightweight sysfs check for ArkEPass attached in USB MTP mode.
func ProbeMTPDevice() MTPDeviceStatus {
	devs := parseLinuxSysfsUSBDevices(linuxSysfsUSBDevicesRoot)
	var matched []linuxSysfsUSBDevice
	for _, d := range devs {
		if isLinuxArkEPassMTPDevice(d) {
			matched = append(matched, d)
		}
	}
	if len(matched) == 0 {
		return MTPDeviceStatus{}
	}
	first := matched[0]
	ser := strings.ToUpper(strings.TrimSpace(first.Serial))
	name := first.Product
	if name == "" {
		name = "ArkEPass (USB MTP)"
	}
	if ser != "" {
		name = name + " · " + ser
	}
	return MTPDeviceStatus{
		Connected: true,
		Count:     len(matched),
		Name:      name,
		Serial:    ser,
	}
}
