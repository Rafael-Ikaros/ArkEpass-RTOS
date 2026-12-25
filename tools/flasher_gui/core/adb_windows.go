//go:build windows

package core

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

// Pure-Go Zero-CGO Android ADB over WinUSB Client.
// Discovers standard Google Android ADB WinUSB interfaces
// ({F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}), negotiates CNXN, executes shell
// or reboot services, and kicks Allwinner F1C100s/F1C200s Linux/Tina/Buildroot
// boards directly into USB FEL mode without disassembling the case or installing adb.exe.

const (
	adbCmdCNXN = 0x4e584e43 // "CNXN"
	adbCmdAUTH = 0x48545541 // "AUTH"
	adbCmdOPEN = 0x4e45504f // "OPEN"
	adbCmdOKAY = 0x59414b4f // "OKAY"
	adbCmdCLSE = 0x45534c43 // "CLSE"
	adbCmdWRTE = 0x45545257 // "WRTE"

	adbVersion   = 0x01000000
	adbMaxData   = 4096
	adbClass     = 0xFF
	adbSubClass  = 0x42
	adbProtocol  = 0x01
	usbdPipeBulk = 2

	winusbPolicyShortPacketTerminate = 0x01
	winusbPolicyAutoClearStall       = 0x02
)

var (
	// Standard Google Android ADB WinUSB DeviceInterfaceGUID:
	// {F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}
	adbInterfaceGUID = guid{
		0xF72FE0D4, 0xCBCB, 0x407D,
		[8]byte{0x88, 0x14, 0x9E, 0xD6, 0x73, 0xD0, 0xDD, 0x6B},
	}

	procWinUsbQueryInterfaceSettings = modWinUSB.NewProc("WinUsb_QueryInterfaceSettings")
	procWinUsbQueryPipe              = modWinUSB.NewProc("WinUsb_QueryPipe")
)

type usbInterfaceDescriptor struct {
	BLength            uint8
	BDescriptorType    uint8
	BInterfaceNumber   uint8
	BAlternateSetting  uint8
	BNumEndpoints      uint8
	BInterfaceClass    uint8
	BInterfaceSubClass uint8
	BInterfaceProtocol uint8
	IInterface         uint8
}

type winusbPipeInformation struct {
	PipeType          uint32
	PipeId            uint8
	_                 uint8
	MaximumPacketSize uint16
	Interval          uint8
	_                 [3]uint8
}

type adbPacket struct {
	Command uint32
	Arg0    uint32
	Arg1    uint32
	Data    []byte
}

type ADBDeviceStatus struct {
	Connected bool   `json:"connected"`
	Count     int    `json:"count"`
	Banner    string `json:"banner,omitempty"`
	Path      string `json:"path,omitempty"`
	Error     string `json:"error,omitempty"`
}

func adbChecksum(data []byte) uint32 {
	var sum uint32
	for _, b := range data {
		sum += uint32(b)
	}
	return sum
}

func adbEncodeHeader(cmd, arg0, arg1 uint32, data []byte) [24]byte {
	var hdr [24]byte
	binary.LittleEndian.PutUint32(hdr[0:4], cmd)
	binary.LittleEndian.PutUint32(hdr[4:8], arg0)
	binary.LittleEndian.PutUint32(hdr[8:12], arg1)
	binary.LittleEndian.PutUint32(hdr[12:16], uint32(len(data)))
	binary.LittleEndian.PutUint32(hdr[16:20], adbChecksum(data))
	binary.LittleEndian.PutUint32(hdr[20:24], cmd^0xFFFFFFFF)
	return hdr
}

// FindADBDevicePaths discovers all connected USB devices exposing the standard
// Google Android ADB WinUSB interface GUID.
func FindADBDevicePaths() []string {
	var paths []string
	devInfo, _, _ := procSetupDiGetClassDevsW.Call(
		uintptr(unsafe.Pointer(&adbInterfaceGUID)),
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
			uintptr(unsafe.Pointer(&adbInterfaceGUID)),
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

type ADBClient struct {
	devHandle syscall.Handle
	usbHandle uintptr
	pipeIn    uint8
	pipeOut   uint8
	maxPktOut uint16
	path      string
	banner    string
	nextLocal uint32
}

func OpenADBClient(timeoutMs uint32) (*ADBClient, error) {
	if err := modWinUSB.Load(); err != nil {
		return nil, fmt.Errorf("winusb.dll 不可用: %w", err)
	}
	paths := FindADBDevicePaths()
	if len(paths) == 0 {
		return nil, fmt.Errorf("未检测到 Android ADB 设备")
	}
	if timeoutMs == 0 {
		timeoutMs = 2000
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
			lastErr = fmt.Errorf("打开 ADB WinUSB 设备失败（可能被其他 adb.exe 占用）: %w", err)
			continue
		}
		var uh uintptr
		ok, _, e2 := procWinUsbInitialize.Call(uintptr(h), uintptr(unsafe.Pointer(&uh)))
		if ok == 0 {
			syscall.CloseHandle(h)
			lastErr = fmt.Errorf("WinUsb_Initialize 失败: %v", e2)
			continue
		}

		var ifaceDesc usbInterfaceDescriptor
		okIf, _, e3 := procWinUsbQueryInterfaceSettings.Call(uh, 0, uintptr(unsafe.Pointer(&ifaceDesc)))
		if okIf == 0 {
			procWinUsbFree.Call(uh)
			syscall.CloseHandle(h)
			lastErr = fmt.Errorf("WinUsb_QueryInterfaceSettings 失败: %v", e3)
			continue
		}

		var pipeIn, pipeOut uint8
		var maxPktOut uint16 = 512
		for ep := uint8(0); ep < ifaceDesc.BNumEndpoints; ep++ {
			var pi winusbPipeInformation
			okEp, _, _ := procWinUsbQueryPipe.Call(uh, 0, uintptr(ep), uintptr(unsafe.Pointer(&pi)))
			if okEp == 0 || pi.PipeType != usbdPipeBulk {
				continue
			}
			if (pi.PipeId & 0x80) != 0 {
				pipeIn = pi.PipeId
			} else {
				pipeOut = pi.PipeId
				if pi.MaximumPacketSize > 0 {
					maxPktOut = pi.MaximumPacketSize
				}
			}
		}
		if pipeIn == 0 || pipeOut == 0 {
			procWinUsbFree.Call(uh)
			syscall.CloseHandle(h)
			lastErr = fmt.Errorf("未找到 ADB Bulk IN/OUT 端点")
			continue
		}

		enable := uint8(1)
		procWinUsbSetPipePolicy.Call(uh, uintptr(pipeOut), winusbPolicyShortPacketTerminate, 1, uintptr(unsafe.Pointer(&enable)))
		procWinUsbSetPipePolicy.Call(uh, uintptr(pipeOut), winusbPolicyAutoClearStall, 1, uintptr(unsafe.Pointer(&enable)))
		procWinUsbSetPipePolicy.Call(uh, uintptr(pipeIn), winusbPolicyAutoClearStall, 1, uintptr(unsafe.Pointer(&enable)))
		procWinUsbSetPipePolicy.Call(uh, uintptr(pipeOut), pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeoutMs)))
		procWinUsbSetPipePolicy.Call(uh, uintptr(pipeIn), pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeoutMs)))

		procWinUsbResetPipe.Call(uh, uintptr(pipeOut))
		procWinUsbResetPipe.Call(uh, uintptr(pipeIn))
		procWinUsbFlushPipe.Call(uh, uintptr(pipeIn))

		return &ADBClient{
			devHandle: h,
			usbHandle: uh,
			pipeIn:    pipeIn,
			pipeOut:   pipeOut,
			maxPktOut: maxPktOut,
			path:      p,
			nextLocal: 1,
		}, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("无法打开 Android ADB 设备")
	}
	return nil, lastErr
}

func (c *ADBClient) Close() {
	if c == nil {
		return
	}
	if c.usbHandle != 0 {
		procWinUsbFree.Call(c.usbHandle)
		c.usbHandle = 0
	}
	if c.devHandle != 0 && c.devHandle != syscall.InvalidHandle {
		syscall.CloseHandle(c.devHandle)
		c.devHandle = 0
	}
}

func (c *ADBClient) SetTimeout(timeoutMs uint32) {
	if c == nil || c.usbHandle == 0 {
		return
	}
	procWinUsbSetPipePolicy.Call(c.usbHandle, uintptr(c.pipeOut), pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeoutMs)))
	procWinUsbSetPipePolicy.Call(c.usbHandle, uintptr(c.pipeIn), pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeoutMs)))
}

func (c *ADBClient) writeRaw(buf []byte) error {
	if len(buf) == 0 {
		return nil
	}
	var written uint32
	ok, _, err := procWinUsbWritePipe.Call(
		c.usbHandle,
		uintptr(c.pipeOut),
		uintptr(unsafe.Pointer(&buf[0])),
		uintptr(len(buf)),
		uintptr(unsafe.Pointer(&written)),
		0,
	)
	if ok == 0 {
		return fmt.Errorf("ADB WritePipe 失败: %v", err)
	}
	if int(written) != len(buf) {
		return fmt.Errorf("ADB WritePipe 短写: %d/%d", written, len(buf))
	}
	return nil
}

func (c *ADBClient) readExact(n int) ([]byte, error) {
	out := make([]byte, n)
	got := 0
	for got < n {
		var rd uint32
		ok, _, err := procWinUsbReadPipe.Call(
			c.usbHandle,
			uintptr(c.pipeIn),
			uintptr(unsafe.Pointer(&out[got])),
			uintptr(n-got),
			uintptr(unsafe.Pointer(&rd)),
			0,
		)
		if ok == 0 {
			return nil, fmt.Errorf("ADB ReadPipe 失败: %v", err)
		}
		if rd == 0 {
			return nil, fmt.Errorf("ADB ReadPipe 读到 0 字节")
		}
		got += int(rd)
	}
	return out, nil
}

func (c *ADBClient) sendPacket(cmd, arg0, arg1 uint32, data []byte) error {
	hdr := adbEncodeHeader(cmd, arg0, arg1, data)
	if err := c.writeRaw(hdr[:]); err != nil {
		return err
	}
	if len(data) > 0 {
		if err := c.writeRaw(data); err != nil {
			return err
		}
	}
	return nil
}

func (c *ADBClient) recvPacket() (*adbPacket, error) {
	hdrBytes, err := c.readExact(24)
	if err != nil {
		return nil, err
	}
	cmd := binary.LittleEndian.Uint32(hdrBytes[0:4])
	arg0 := binary.LittleEndian.Uint32(hdrBytes[4:8])
	arg1 := binary.LittleEndian.Uint32(hdrBytes[8:12])
	dataLen := binary.LittleEndian.Uint32(hdrBytes[12:16])
	magic := binary.LittleEndian.Uint32(hdrBytes[20:24])
	if magic != (cmd ^ 0xFFFFFFFF) {
		return nil, fmt.Errorf("ADB 包头 magic 校验失败: cmd=0x%08X magic=0x%08X", cmd, magic)
	}
	if dataLen > 256*1024 {
		return nil, fmt.Errorf("ADB payload 过大: %d", dataLen)
	}
	var payload []byte
	if dataLen > 0 {
		payload, err = c.readExact(int(dataLen))
		if err != nil {
			return nil, err
		}
	}
	return &adbPacket{
		Command: cmd,
		Arg0:    arg0,
		Arg1:    arg1,
		Data:    payload,
	}, nil
}

func (c *ADBClient) Connect() (string, error) {
	if err := c.sendPacket(adbCmdCNXN, adbVersion, adbMaxData, []byte("host::\x00")); err != nil {
		return "", err
	}
	for i := 0; i < 8; i++ {
		pkt, err := c.recvPacket()
		if err != nil {
			return "", err
		}
		switch pkt.Command {
		case adbCmdCNXN:
			c.banner = strings.TrimRight(string(pkt.Data), "\x00\r\n ")
			return c.banner, nil
		case adbCmdAUTH:
			return "", fmt.Errorf("设备要求 ADB RSA 密钥认证（当前仅支持免密工程 ADB 设备）")
		default:
			// Ignore stale packets from a previous session
			continue
		}
	}
	return "", fmt.Errorf("ADB CNXN 握手超时")
}

// RunService opens an ADB service (e.g. "shell:uname -a" or "reboot:efex") and
// returns its stdout/response until CLSE or timeout.
func (c *ADBClient) RunService(service string, timeout time.Duration) (string, error) {
	localID := c.nextLocal
	c.nextLocal++
	if err := c.sendPacket(adbCmdOPEN, localID, 0, append([]byte(service), 0)); err != nil {
		return "", err
	}
	var out bytes.Buffer
	var remoteID uint32
	deadline := time.Now().Add(timeout)

	for time.Now().Before(deadline) {
		pkt, err := c.recvPacket()
		if err != nil {
			if out.Len() > 0 {
				return out.String(), nil
			}
			return "", err
		}
		switch pkt.Command {
		case adbCmdOKAY:
			if pkt.Arg1 == localID {
				remoteID = pkt.Arg0
			}
		case adbCmdWRTE:
			if pkt.Arg1 == localID {
				remoteID = pkt.Arg0
				out.Write(pkt.Data)
				_ = c.sendPacket(adbCmdOKAY, localID, remoteID, nil)
			}
		case adbCmdCLSE:
			if pkt.Arg1 == localID {
				if remoteID == 0 {
					remoteID = pkt.Arg0
				}
				_ = c.sendPacket(adbCmdCLSE, localID, remoteID, nil)
				return out.String(), nil
			}
		}
	}
	return out.String(), nil
}

func (c *ADBClient) Shell(cmd string, timeout time.Duration) (string, error) {
	return c.RunService("shell:"+cmd, timeout)
}

// ProbeADBPresence checks SetupAPI for any attached ADB WinUSB interface
// without opening a USB handle or sending packets, safe for periodic polling.
func ProbeADBPresence() ADBDeviceStatus {
	paths := FindADBDevicePaths()
	if len(paths) == 0 {
		return ADBDeviceStatus{Connected: false, Count: 0}
	}
	return ADBDeviceStatus{
		Connected: true,
		Count:     len(paths),
		Path:      paths[0],
	}
}

func isADBDisconnectErr(err error) bool {
	if err == nil {
		return false
	}
	low := strings.ToLower(err.Error())
	for _, kw := range []string{
		"not functioning",
		"does not exist",
		"not connected",
		"being removed",
		"i/o operation has been aborted",
		"device has been removed",
		"gen_failure",
		"readpipe 读到 0 字节",
	} {
		if strings.Contains(low, kw) {
			return true
		}
	}
	return false
}

func waitADBDisappear(maxWait time.Duration) bool {
	deadline := time.Now().Add(maxWait)
	for time.Now().Before(deadline) {
		if len(FindADBDevicePaths()) == 0 {
			return true
		}
		time.Sleep(120 * time.Millisecond)
	}
	return len(FindADBDevicePaths()) == 0
}

func ProbeADBDevice() ADBDeviceStatus {
	paths := FindADBDevicePaths()
	if len(paths) == 0 {
		return ADBDeviceStatus{Connected: false, Count: 0}
	}
	cli, err := OpenADBClient(1200)
	if err != nil {
		return ADBDeviceStatus{
			Connected: true,
			Count:     len(paths),
			Path:      paths[0],
			Error:     err.Error(),
		}
	}
	defer cli.Close()
	banner, err := cli.Connect()
	if err != nil {
		return ADBDeviceStatus{
			Connected: true,
			Count:     len(paths),
			Path:      paths[0],
			Error:     err.Error(),
		}
	}
	return ADBDeviceStatus{
		Connected: true,
		Count:     len(paths),
		Banner:    banner,
		Path:      paths[0],
	}
}

// KickADBToFEL connects to the attached Android ADB WinUSB device and sends
// the Allwinner TinaLinux / Android "reboot:efex" service command (with a
// shell fallback) to reboot the SoC directly into USB FEL download mode.
func KickADBToFEL() (string, error) {
	cli, err := OpenADBClient(2000)
	if err != nil {
		return "", err
	}
	defer cli.Close()

	banner, err := cli.Connect()
	if err != nil {
		return "", fmt.Errorf("ADB 握手失败: %w", err)
	}

	// Primary path: native ADB "reboot:efex" service (Allwinner TinaLinux / Android adbd).
	// On success the device reboots within ~60ms, so the USB pipe drops with a
	// Win32 device-disconnected error before Windows PnP finishes removing the
	// SetupAPI interface. Wait briefly for the interface to disappear before
	// treating it as a failure.
	cli.SetTimeout(1500)
	resp, err := cli.RunService("reboot:efex", 1500*time.Millisecond)
	respTrim := strings.TrimSpace(resp)
	if err == nil && (respTrim == "" || !strings.Contains(strings.ToLower(respTrim), "unknown")) {
		return fmt.Sprintf("已发送 ADB reboot:efex（%s）", banner), nil
	}
	if err != nil {
		if isADBDisconnectErr(err) || waitADBDisappear(1200*time.Millisecond) {
			return fmt.Sprintf("已发送 ADB reboot:efex，设备正在重启进入 FEL（%s）", banner), nil
		}
	}

	// Fallback path: invoke busybox/sysv reboot efex via shell.
	_, err2 := cli.Shell("sync; reboot efex", 1500*time.Millisecond)
	if err2 != nil {
		if isADBDisconnectErr(err2) || waitADBDisappear(1200*time.Millisecond) {
			return fmt.Sprintf("已执行 shell reboot efex，设备正在重启进入 FEL（%s）", banner), nil
		}
		return "", fmt.Errorf("reboot:efex 失败 (%v)，回退 shell 失败 (%v)", err, err2)
	}
	return fmt.Sprintf("已发送 ADB reboot efex（%s）", banner), nil
}

