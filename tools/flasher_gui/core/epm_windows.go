//go:build windows

package core

import (
	"encoding/binary"
	"fmt"
	"syscall"
	"unsafe"
)

// Windows WinUSB Transport for ePass Device Manager (epm.iccmc.cc).
// Discovers ArkEPass in WebUSB/EPASS mode (VID=0x1D6B, PID=0x0203) using the exact
// MS OS 1.0 WCID DeviceInterfaceGUID {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}.
// Shared SetupAPI/WinUSB proc declarations here are also reused by adb_windows.go.

const (
	digcfPresent         = 0x02
	digcfDeviceInterface = 0x10
	pipeTransferTimeout  = 0x03
)

var (
	// Exact ePass WebUSB WCID Interface GUID: {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}
	epmInterfaceGUID = guid{
		0x0D8E9A49, 0x5DB7, 0x4D38,
		[8]byte{0x88, 0xA0, 0x5A, 0x8C, 0x5A, 0x9A, 0x64, 0x01},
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

// FindEPMDevicePaths discovers all connected ArkEPass devices exposing the epm.iccmc.cc WinUSB interface.
func FindEPMDevicePaths() []string {
	var paths []string
	devInfo, _, _ := procSetupDiGetClassDevsW.Call(
		uintptr(unsafe.Pointer(&epmInterfaceGUID)),
		0, 0,
		digcfPresent|digcfDeviceInterface,
	)
	if devInfo == 0 || devInfo == ^uintptr(0) {
		return paths
	}
	defer procSetupDiDestroyDeviceInfoList.Call(devInfo)

	for idx := uint32(0); idx < 16; idx++ {
		var ifData spDeviceInterfaceData
		ifData.CbSize = uint32(unsafe.Sizeof(ifData))
		ok, _, _ := procSetupDiEnumDeviceInterfaces.Call(
			devInfo, 0,
			uintptr(unsafe.Pointer(&epmInterfaceGUID)),
			uintptr(idx),
			uintptr(unsafe.Pointer(&ifData)),
		)
		if ok == 0 {
			break
		}
		var reqSize uint32
		procSetupDiGetDeviceInterfaceDetailW.Call(
			devInfo,
			uintptr(unsafe.Pointer(&ifData)),
			0, 0,
			uintptr(unsafe.Pointer(&reqSize)),
			0,
		)
		if reqSize < 8 || reqSize > 4096 {
			continue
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
			uintptr(unsafe.Pointer(&ifData)),
			uintptr(unsafe.Pointer(&buf[0])),
			uintptr(reqSize),
			0, 0,
		)
		if ok2 == 0 {
			continue
		}
		u16 := unsafe.Slice((*uint16)(unsafe.Pointer(&buf[4])), (len(buf)-4)/2)
		p := syscall.UTF16ToString(u16)
		if p != "" {
			paths = append(paths, p)
		}
	}
	return paths
}

type winUSBEPMTransport struct {
	devHandle syscall.Handle
	usbHandle uintptr
}

func defaultOpenEPMTransport() (EPMTransport, error) {
	if err := modWinUSB.Load(); err != nil {
		return nil, fmt.Errorf("winusb.dll 不可用: %w", err)
	}
	paths := FindEPMDevicePaths()
	if len(paths) == 0 {
		return nil, fmt.Errorf("未检测到 ePass 设备管理器 (WebUSB) 设备")
	}

	var lastErr error
	for _, p := range paths {
		pUTF16, err := syscall.UTF16PtrFromString(p)
		if err != nil {
			continue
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
			lastErr = fmt.Errorf("打开 WinUSB 设备失败: %w", err)
			continue
		}
		var uh uintptr
		ok, _, e2 := procWinUsbInitialize.Call(uintptr(h), uintptr(unsafe.Pointer(&uh)))
		if ok == 0 || uh == 0 {
			_ = syscall.CloseHandle(h)
			lastErr = fmt.Errorf("WinUsb_Initialize 失败: %v", e2)
			continue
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
