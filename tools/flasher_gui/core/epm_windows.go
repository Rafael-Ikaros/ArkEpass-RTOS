//go:build windows

package core

import (
	"encoding/binary"
	"fmt"
	"strings"
	"syscall"
	"unsafe"
)

// Windows WinUSB Transport for ePass Device Manager (epm.iccmc.cc).
// Discovers ArkEPass in WebUSB/EPASS mode (VID=0x1D6B, PID=0x0203) using the exact
// MS OS 1.0 WCID DeviceInterfaceGUID {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401},
// with fallback to USB device interface enumeration matching vid_1d6b&pid_0203.
// Shared SetupAPI/WinUSB proc declarations here are also reused by adb_windows.go.

const (
	digcfPresent         = 0x02
	digcfDeviceInterface = 0x10
	pipeTransferTimeout  = 0x03
	epmFallbackVIDPID    = "vid_1d6b&pid_0203"
	epmMTPVIDPID         = "vid_1d6b&pid_0101"
)

// MTPDeviceStatus describes whether an ArkEPass device is attached in USB MTP mode (VID=0x1D6B, PID=0x0101).
type MTPDeviceStatus struct {
	Connected bool   `json:"connected"`
	Count     int    `json:"count"`
	Name      string `json:"name"`
	Serial    string `json:"serial"`
}

var (
	// Exact ePass WebUSB WCID Interface GUID: {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}
	epmInterfaceGUID = guid{
		0x0D8E9A49, 0x5DB7, 0x4D38,
		[8]byte{0x88, 0xA0, 0x5A, 0x8C, 0x5A, 0x9A, 0x64, 0x01},
	}

	// Standard USB Device Interface GUID (GUID_DEVINTERFACE_USB_DEVICE):
	// {A5DCBF10-6530-11D2-901F-00C04FB951ED}
	usbDeviceInterfaceGUID = guid{
		0xA5DCBF10, 0x6530, 0x11D2,
		[8]byte{0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED},
	}

	modSetupAPI = syscall.NewLazyDLL("setupapi.dll")
	modWinUSB   = syscall.NewLazyDLL("winusb.dll")

	procSetupDiGetClassDevsW             = modSetupAPI.NewProc("SetupDiGetClassDevsW")
	procSetupDiEnumDeviceInterfaces      = modSetupAPI.NewProc("SetupDiEnumDeviceInterfaces")
	procSetupDiGetDeviceInterfaceDetailW = modSetupAPI.NewProc("SetupDiGetDeviceInterfaceDetailW")
	procSetupDiDestroyDeviceInfoList     = modSetupAPI.NewProc("SetupDiDestroyDeviceInfoList")

	procWinUsbInitialize    = modWinUSB.NewProc("WinUsb_Initialize")
	procWinUsbFree          = modWinUSB.NewProc("WinUsb_Free")
	procWinUsbSetPipePolicy = modWinUSB.NewProc("WinUsb_SetPipePolicy")
	procWinUsbWritePipe     = modWinUSB.NewProc("WinUsb_WritePipe")
	procWinUsbReadPipe      = modWinUSB.NewProc("WinUsb_ReadPipe")
	procWinUsbResetPipe     = modWinUSB.NewProc("WinUsb_ResetPipe")
	procWinUsbFlushPipe     = modWinUSB.NewProc("WinUsb_FlushPipe")
)

type spDeviceInterfaceData struct {
	CbSize             uint32
	InterfaceClassGuid guid
	Flags              uint32
	Reserved           uintptr
}

// FindEPMDevicePathsWithDiag discovers all connected ArkEPass devices exposing the
// epm.iccmc.cc WinUSB interface, falling back to VID=0x1D6B, PID=0x0203 enumeration
// and returning diagnostic messages when GUID discovery finds nothing.
func FindEPMDevicePathsWithDiag() ([]string, []string) {
	var diag []string
	paths := findEPMDevicePathsByGUID(&epmInterfaceGUID)
	if len(paths) > 0 {
		diag = append(diag, fmt.Sprintf("GUID 枚举命中 %d 个设备接口", len(paths)))
		return paths, diag
	}
	diag = append(diag, "GUID {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401} 未命中，尝试 VID=0x1D6B, PID=0x0203 回退枚举")

	fallback := findEPMDevicePathsByVIDPID(epmFallbackVIDPID)
	if len(fallback) > 0 {
		diag = append(diag, fmt.Sprintf("VID/PID 回退命中 %d 个设备接口（若 WinUsb_Initialize 失败，请检查 WCID/WinUSB 驱动绑定）", len(fallback)))
		return fallback, diag
	}
	diag = append(diag, "VID/PID 回退未命中任何接口（请确认设备处于 EPASS/WebUSB 模式且 USB 线缆正常）")
	return nil, diag
}

// FindEPMDevicePaths discovers all connected ArkEPass devices exposing the epm.iccmc.cc WinUSB interface.
func FindEPMDevicePaths() []string {
	paths, _ := FindEPMDevicePathsWithDiag()
	return paths
}

// FindEPMDevicesWithDiag enumerates structured EPM devices with normalized serial numbers.
func FindEPMDevicesWithDiag() ([]EPMDeviceEntry, []string) {
	paths, diag := FindEPMDevicePathsWithDiag()
	return BuildEPMDeviceEntriesFromPaths(paths), diag
}

func defaultListEPMDevices() []EPMDeviceEntry {
	entries, _ := FindEPMDevicesWithDiag()
	return entries
}

// FindMTPDevicePaths enumerates connected ArkEPass USB MTP interfaces (VID=0x1D6B, PID=0x0101)
// using non-blocking SetupAPI discovery without opening device handles.
func FindMTPDevicePaths() []string {
	return findEPMDevicePathsByVIDPID(epmMTPVIDPID)
}

// ProbeMTPDevice performs a lightweight presence check for ArkEPass in USB MTP mode.
func ProbeMTPDevice() MTPDeviceStatus {
	paths := FindMTPDevicePaths()
	if len(paths) == 0 {
		return MTPDeviceStatus{}
	}
	ser := ExtractEPMSerialFromPath(paths[0])
	name := "ArkEPass (USB MTP)"
	if ser != "" {
		name = "ArkEPass MTP · " + ser
	}
	return MTPDeviceStatus{
		Connected: true,
		Count:     len(paths),
		Name:      name,
		Serial:    ser,
	}
}

func findEPMDevicePathsByGUID(ifaceGUID *guid) []string {
	return findEPMDevicePathsByGUIDLimit(ifaceGUID, 32)
}

func findEPMDevicePathsByGUIDLimit(ifaceGUID *guid, maxDevices uint32) []string {
	var paths []string
	if ifaceGUID == nil || maxDevices == 0 {
		return paths
	}
	devInfo, _, _ := procSetupDiGetClassDevsW.Call(
		uintptr(unsafe.Pointer(ifaceGUID)),
		0, 0,
		digcfPresent|digcfDeviceInterface,
	)
	if devInfo == 0 || devInfo == ^uintptr(0) {
		return paths
	}
	defer procSetupDiDestroyDeviceInfoList.Call(devInfo)

	seen := make(map[string]struct{})
	for idx := uint32(0); idx < maxDevices; idx++ {
		var ifData spDeviceInterfaceData
		ifData.CbSize = uint32(unsafe.Sizeof(ifData))
		ok, _, _ := procSetupDiEnumDeviceInterfaces.Call(
			devInfo, 0,
			uintptr(unsafe.Pointer(ifaceGUID)),
			uintptr(idx),
			uintptr(unsafe.Pointer(&ifData)),
		)
		if ok == 0 {
			break
		}
		if p := readDeviceInterfacePath(devInfo, &ifData); p != "" {
			key := strings.ToLower(p)
			if _, exists := seen[key]; !exists {
				seen[key] = struct{}{}
				paths = append(paths, p)
			}
		}
	}
	return paths
}

func filterDevicePathsByVIDPID(allPaths []string, vidPID string) []string {
	needle := strings.ToLower(strings.TrimSpace(vidPID))
	if needle == "" || len(allPaths) == 0 {
		return nil
	}
	var matched []string
	seen := make(map[string]struct{})
	for _, p := range allPaths {
		if p == "" {
			continue
		}
		lower := strings.ToLower(p)
		if !strings.Contains(lower, needle) {
			continue
		}
		if _, exists := seen[lower]; exists {
			continue
		}
		seen[lower] = struct{}{}
		matched = append(matched, p)
	}
	return matched
}

func findEPMDevicePathsByVIDPID(vidPID string) []string {
	return filterDevicePathsByVIDPID(findEPMDevicePathsByGUIDLimit(&usbDeviceInterfaceGUID, 256), vidPID)
}

func readDeviceInterfacePath(devInfo uintptr, ifData *spDeviceInterfaceData) string {
	var reqSize uint32
	procSetupDiGetDeviceInterfaceDetailW.Call(
		devInfo,
		uintptr(unsafe.Pointer(ifData)),
		0, 0,
		uintptr(unsafe.Pointer(&reqSize)),
		0,
	)
	if reqSize < 8 || reqSize > 4096 {
		return ""
	}
	buf := make([]byte, reqSize)
	// SP_DEVICE_INTERFACE_DETAIL_DATA_W.cbSize = 8 on amd64, 6 on 386
	cbSize := uint32(8)
	if unsafe.Sizeof(uintptr(0)) == 4 {
		cbSize = 6
	}
	binary.LittleEndian.PutUint32(buf[0:4], cbSize)
	ok2, _, _ := procSetupDiGetDeviceInterfaceDetailW.Call(
		devInfo,
		uintptr(unsafe.Pointer(ifData)),
		uintptr(unsafe.Pointer(&buf[0])),
		uintptr(reqSize),
		0, 0,
	)
	if ok2 == 0 {
		return ""
	}
	u16 := unsafe.Slice((*uint16)(unsafe.Pointer(&buf[4])), (len(buf)-4)/2)
	return syscall.UTF16ToString(u16)
}

type winUSBEPMTransport struct {
	devHandle syscall.Handle
	usbHandle uintptr
}

func openWinUSBEPMByPath(p string) (EPMTransport, error) {
	if err := modWinUSB.Load(); err != nil {
		return nil, fmt.Errorf("winusb.dll 不可用: %w", err)
	}
	pUTF16, err := syscall.UTF16PtrFromString(p)
	if err != nil {
		return nil, fmt.Errorf("路径转换失败 (%s): %w", p, err)
	}
	const (
		genericRead        = 0x80000000
		genericWrite       = 0x40000000
		fileShareRead      = 0x01
		fileShareWrite     = 0x02
		openExisting       = 3
		fileFlagOverlapped = 0x40000000
	)
	h, err := syscall.CreateFile(
		pUTF16,
		genericRead|genericWrite,
		fileShareRead|fileShareWrite,
		nil,
		openExisting,
		fileFlagOverlapped,
		0,
	)
	if err != nil || h == syscall.InvalidHandle {
		return nil, fmt.Errorf("打开 WinUSB 设备失败 (%s): %w", p, err)
	}
	var uh uintptr
	ok, _, e2 := procWinUsbInitialize.Call(uintptr(h), uintptr(unsafe.Pointer(&uh)))
	if ok == 0 || uh == 0 {
		_ = syscall.CloseHandle(h)
		return nil, fmt.Errorf("WinUsb_Initialize 失败 (%s): %v", p, e2)
	}
	timeout := uint32(epmDefaultTimeoutMs)
	procWinUsbSetPipePolicy.Call(uh, epmPipeOut, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeout)))
	procWinUsbSetPipePolicy.Call(uh, epmPipeIn, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeout)))
	procWinUsbFlushPipe.Call(uh, epmPipeIn)

	return &winUSBEPMTransport{
		devHandle: h,
		usbHandle: uh,
	}, nil
}

// probeEPMDeviceModelByPath performs a short-lived WinUSB Hello+DevInfo probe on a non-active
// device path to populate its model label in multi-device switchers without disturbing the active handle.
func probeEPMDeviceModelByPath(entry EPMDeviceEntry) string {
	if entry.Active || strings.TrimSpace(entry.Path) == "" {
		return ""
	}
	if sel := GetSelectedEPMDeviceID(); sel != "" && epmEntryMatchesSelection(entry, sel) {
		return ""
	}
	if opened, ok := getLastOpenedEPMDevice(); ok {
		if opened.Path != "" && strings.EqualFold(opened.Path, entry.Path) {
			return ""
		}
		if opened.ID != "" && epmEntryMatchesSelection(entry, opened.ID) {
			return ""
		}
	}
	tr, err := openWinUSBEPMByPath(entry.Path)
	if err != nil {
		return ""
	}
	_ = tr.SetReadTimeout(800)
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
	if err := modWinUSB.Load(); err != nil {
		return nil, fmt.Errorf("winusb.dll 不可用: %w", err)
	}
	entries, diag := FindEPMDevicesWithDiag()
	if len(entries) == 0 {
		return nil, fmt.Errorf("未检测到 ePass 设备管理器 (WebUSB) 设备 [%s]", strings.Join(diag, "; "))
	}

	selID := GetSelectedEPMDeviceID()
	candidates := OrderEPMDeviceEntries(entries, selID)
	// If the explicitly selected device is still attached, never silently open a different unit on error.
	if selID != "" && len(candidates) > 0 && epmEntryMatchesSelection(candidates[0], selID) {
		candidates = candidates[:1]
	}

	var lastErr error
	for _, entry := range candidates {
		tr, err := openWinUSBEPMByPath(entry.Path)
		if err != nil {
			lastErr = err
			continue
		}
		setLastOpenedEPMDevice(entry)
		return tr, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("无法打开 ePass WebUSB 设备")
	}
	return nil, lastErr
}

func (t *winUSBEPMTransport) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	var sent uint32
	ok, _, err := procWinUsbWritePipe.Call(
		t.usbHandle, epmPipeOut,
		uintptr(unsafe.Pointer(&p[0])),
		uintptr(len(p)),
		uintptr(unsafe.Pointer(&sent)),
		0,
	)
	if ok == 0 {
		return 0, fmt.Errorf("WinUsb_WritePipe 失败: %v", err)
	}
	if sent == 0 {
		return 0, fmt.Errorf("WinUsb_WritePipe 写入 0 字节")
	}
	return int(sent), nil
}

func (t *winUSBEPMTransport) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	var got uint32
	ok, _, err := procWinUsbReadPipe.Call(
		t.usbHandle, epmPipeIn,
		uintptr(unsafe.Pointer(&p[0])),
		uintptr(len(p)),
		uintptr(unsafe.Pointer(&got)),
		0,
	)
	if ok == 0 {
		return 0, fmt.Errorf("WinUsb_ReadPipe 失败: %v", err)
	}
	return int(got), nil
}

func (t *winUSBEPMTransport) SetReadTimeout(timeoutMs uint32) error {
	if t.usbHandle == 0 {
		return nil
	}
	ms := timeoutMs
	ok, _, err := procWinUsbSetPipePolicy.Call(t.usbHandle, epmPipeIn, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&ms)))
	if ok == 0 {
		return fmt.Errorf("WinUsb_SetPipePolicy 失败: %v", err)
	}
	return nil
}

func (t *winUSBEPMTransport) Close() error {
	if t.usbHandle != 0 {
		procWinUsbFree.Call(t.usbHandle)
		t.usbHandle = 0
	}
	if t.devHandle != 0 && t.devHandle != syscall.InvalidHandle {
		_ = syscall.CloseHandle(t.devHandle)
		t.devHandle = 0
	}
	return nil
}
