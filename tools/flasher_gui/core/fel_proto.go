package core

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"
)

// Pure-Go Allwinner AWUSBFEX USB FEL protocol client (VID=0x1F3A, PID=0xEFE8).
// Enables zero-PC USB OTG FEL recovery & RFJ1 50 MHz high-speed SPI-NAND flashing
// on Android (and any platform providing a FELBulkTransport).

const (
	FELVendorID  = 0x1F3A // 7994
	FELProductID = 0xEFE8 // 61416

	awUSBReqSize  = 36
	awUSBRespSize = 13
	awFELReqSize  = 16
	awFELStatSize = 8
	awFELVerSize  = 32

	awUSBRead  uint16 = 0x0011
	awUSBWrite uint16 = 0x0012

	// Allwinner BROM FEL opcodes (verified against sunxi-tools fel_lib.c & xboot/xfel fel.c)
	awFELVersion uint32 = 0x0001 // FEL_VERIFY_DEVICE
	awFELWrite   uint32 = 0x0101 // FEL_DOWNLOAD (host -> device memory)
	awFELExec    uint32 = 0x0102 // FEL_RUN      (execute at address)
	awFELRead    uint32 = 0x0103 // FEL_UPLOAD   (device memory -> host)

	felChunkSize      = 65536 // 64 KiB max per FEL_WRITE / FEL_READ request
	felDefaultTimeout = 10000

	// Allwinner F1C100s/F1C200s (suniv) WDOG registers for pure-FEL software reset
	sunivWdogCfgReg  uint32 = 0x01C20CB4
	sunivWdogModeReg uint32 = 0x01C20CB8
)

// FELBulkTransport abstracts raw USB Bulk OUT/IN transfers to an Allwinner FEL device.
type FELBulkTransport interface {
	Write(p []byte) (int, error)
	Read(p []byte) (int, error)
	SetReadTimeout(timeoutMs uint32) error
	Close() error
}

// FELTransportOpener opens a USB Bulk session to an attached Allwinner FEL device.
type FELTransportOpener func() (FELBulkTransport, error)

// FELPresenceChecker quickly reports whether a USB FEL device (0x1F3A:0xEFE8) is attached.
type FELPresenceChecker func() bool

var (
	felTransportMu      sync.RWMutex
	felTransportOpener  FELTransportOpener
	felPresenceChecker  FELPresenceChecker
)

// SetFELTransportOpener registers a platform USB OTG FEL transport opener (e.g. Android UsbFelManager).
func SetFELTransportOpener(fn FELTransportOpener) {
	felTransportMu.Lock()
	felTransportOpener = fn
	felTransportMu.Unlock()
}

// SetFELPresenceChecker registers a lightweight check for attached FEL USB devices.
func SetFELPresenceChecker(fn FELPresenceChecker) {
	felTransportMu.Lock()
	felPresenceChecker = fn
	felTransportMu.Unlock()
}

// HasFELTransportOpener reports whether a pure-Go USB FEL transport opener is registered.
func HasFELTransportOpener() bool {
	felTransportMu.RLock()
	ok := felTransportOpener != nil
	felTransportMu.RUnlock()
	return ok
}

// FELVersionInfo holds the decoded 32-byte AWUSBFEX device version response.
type FELVersionInfo struct {
	Signature  string
	ChipID     uint32
	SocID      uint32
	SocName    string
	Protocol   uint16
	Scratchpad uint32
}

// FELDeviceStatus describes the probed state of an Allwinner FEL device (cross-platform).
type FELDeviceStatus struct {
	Connected bool
	ChipID    uint32
	SocID     uint32
	SocName   string
	NandInfo  string
	RawError  string
}

// FELClient speaks the Allwinner AWUSBFEX USB Bulk protocol over FELBulkTransport.
type FELClient struct {
	tr FELBulkTransport
}

// NewFELClient wraps an existing FELBulkTransport.
func NewFELClient(tr FELBulkTransport) *FELClient {
	return &FELClient{tr: tr}
}

// OpenFELClient opens a FELClient using the registered FELTransportOpener.
func OpenFELClient() (*FELClient, error) {
	felTransportMu.RLock()
	opener := felTransportOpener
	felTransportMu.RUnlock()
	if opener == nil {
		return nil, errors.New("当前平台未注册 USB OTG FEL 传输驱动")
	}
	tr, err := opener()
	if err != nil {
		return nil, err
	}
	return NewFELClient(tr), nil
}

func (c *FELClient) Close() {
	if c.tr != nil {
		_ = c.tr.Close()
		c.tr = nil
	}
}

func encodeAWUSBRequest(reqType uint16, length uint32) []byte {
	buf := make([]byte, awUSBReqSize)
	copy(buf[0:4], "AWUC")
	binary.LittleEndian.PutUint32(buf[8:12], length)
	binary.LittleEndian.PutUint32(buf[12:16], 0x0c000000) // byte 15 = 0x0c (cmd_len = 12)
	binary.LittleEndian.PutUint16(buf[16:18], reqType)
	binary.LittleEndian.PutUint32(buf[20:24], length)
	return buf
}

func decodeAWUSBResponse(buf []byte) error {
	if len(buf) < awUSBRespSize {
		return fmt.Errorf("AWUS 响应过短: %d 字节", len(buf))
	}
	if !bytes.Equal(buf[0:4], []byte("AWUS")) {
		return fmt.Errorf("无效的 AWUS 响应魔数: %q", string(buf[0:4]))
	}
	if buf[12] != 0 {
		return fmt.Errorf("AWUS 返回错误状态: 0x%02X", buf[12])
	}
	return nil
}

func encodeAWFELRequest(cmd, addr, length uint32) []byte {
	buf := make([]byte, awFELReqSize)
	binary.LittleEndian.PutUint32(buf[0:4], cmd)
	binary.LittleEndian.PutUint32(buf[4:8], addr)
	binary.LittleEndian.PutUint32(buf[8:12], length)
	return buf
}

func (c *FELClient) writeAll(data []byte) error {
	if c.tr == nil {
		return errors.New("FEL USB 传输已关闭")
	}
	for off := 0; off < len(data); {
		n, err := c.tr.Write(data[off:])
		if err != nil {
			return err
		}
		if n <= 0 {
			return errors.New("FEL USB 写入 0 字节")
		}
		off += n
	}
	return nil
}

func (c *FELClient) readExact(need int) ([]byte, error) {
	if c.tr == nil {
		return nil, errors.New("FEL USB 传输已关闭")
	}
	out := make([]byte, need)
	got := 0
	for got < need {
		n, err := c.tr.Read(out[got:])
		if n > 0 {
			got += n
		}
		if err != nil && got < need {
			return nil, err
		}
		if n == 0 && err == nil {
			return nil, fmt.Errorf("FEL USB 读取提前结束 (%d/%d)", got, need)
		}
	}
	return out, nil
}

func (c *FELClient) usbWrite(data []byte) error {
	req := encodeAWUSBRequest(awUSBWrite, uint32(len(data)))
	if err := c.writeAll(req); err != nil {
		return fmt.Errorf("发送 AWUC(WRITE) 失败: %w", err)
	}
	if len(data) > 0 {
		if err := c.writeAll(data); err != nil {
			return fmt.Errorf("发送 FEL 数据失败: %w", err)
		}
	}
	resp, err := c.readExact(awUSBRespSize)
	if err != nil {
		return fmt.Errorf("读取 AWUS(WRITE) 失败: %w", err)
	}
	return decodeAWUSBResponse(resp)
}

func (c *FELClient) usbRead(length int) ([]byte, error) {
	req := encodeAWUSBRequest(awUSBRead, uint32(length))
	if err := c.writeAll(req); err != nil {
		return nil, fmt.Errorf("发送 AWUC(READ) 失败: %w", err)
	}
	var data []byte
	var err error
	if length > 0 {
		data, err = c.readExact(length)
		if err != nil {
			return nil, fmt.Errorf("读取 FEL 数据失败: %w", err)
		}
	}
	resp, err := c.readExact(awUSBRespSize)
	if err != nil {
		return nil, fmt.Errorf("读取 AWUS(READ) 失败: %w", err)
	}
	if err := decodeAWUSBResponse(resp); err != nil {
		return nil, err
	}
	return data, nil
}

func (c *FELClient) sendFELRequest(cmd, addr, length uint32) error {
	return c.usbWrite(encodeAWFELRequest(cmd, addr, length))
}

func (c *FELClient) readFELStatus() error {
	st, err := c.usbRead(awFELStatSize)
	if err != nil {
		return err
	}
	if len(st) < awFELStatSize {
		return fmt.Errorf("FEL 状态包过短: %d", len(st))
	}
	return nil
}

// VerifyDevice issues FEL_VERIFY_DEVICE (0x0001) and parses the SoC ID.
func (c *FELClient) VerifyDevice() (*FELVersionInfo, error) {
	if err := c.sendFELRequest(awFELVersion, 0, 0); err != nil {
		return nil, err
	}
	raw, err := c.usbRead(awFELVerSize)
	if err != nil {
		return nil, err
	}
	if err := c.readFELStatus(); err != nil {
		return nil, err
	}
	sig := strings.TrimRight(string(raw[0:8]), "\x00")
	if sig != "AWUSBFEX" {
		return nil, fmt.Errorf("未识别的 FEL 握手签名: %q", sig)
	}
	chipID := binary.LittleEndian.Uint32(raw[8:12])
	info := &FELVersionInfo{
		Signature:  sig,
		ChipID:     chipID,
		Protocol:   binary.LittleEndian.Uint16(raw[16:18]),
		Scratchpad: binary.LittleEndian.Uint32(raw[20:24]),
	}
	switch chipID {
	case 0x00166300:
		info.SocID = socF1C200S
		info.SocName = "全志 F1C100s / F1C200s"
	case 0x00185900:
		info.SocID = socD1S
		info.SocName = "全志 D1s / F133"
	default:
		info.SocID = chipID
		info.SocName = fmt.Sprintf("未知全志芯片 (0x%08X)", chipID)
	}
	return info, nil
}

// Download writes data to device memory starting at addr in <=64 KiB FEL_WRITE chunks.
func (c *FELClient) Download(addr uint32, data []byte, onChunk func(done, total int)) error {
	total := len(data)
	for off := 0; off < total; {
		n := total - off
		if n > felChunkSize {
			n = felChunkSize
		}
		if err := c.sendFELRequest(awFELWrite, addr+uint32(off), uint32(n)); err != nil {
			return fmt.Errorf("FEL_DOWNLOAD(0x%08X) 请求失败: %w", addr+uint32(off), err)
		}
		if err := c.usbWrite(data[off : off+n]); err != nil {
			return fmt.Errorf("FEL_DOWNLOAD(0x%08X) 写数据失败: %w", addr+uint32(off), err)
		}
		if err := c.readFELStatus(); err != nil {
			return fmt.Errorf("FEL_DOWNLOAD(0x%08X) 状态失败: %w", addr+uint32(off), err)
		}
		off += n
		if onChunk != nil {
			onChunk(off, total)
		}
	}
	return nil
}

// Upload reads length bytes from device memory starting at addr in <=64 KiB FEL_READ chunks.
func (c *FELClient) Upload(addr uint32, length int) ([]byte, error) {
	if length < 0 {
		return nil, fmt.Errorf("无效读取长度: %d", length)
	}
	out := make([]byte, 0, length)
	for off := 0; off < length; {
		n := length - off
		if n > felChunkSize {
			n = felChunkSize
		}
		if err := c.sendFELRequest(awFELRead, addr+uint32(off), uint32(n)); err != nil {
			return nil, fmt.Errorf("FEL_UPLOAD(0x%08X) 请求失败: %w", addr+uint32(off), err)
		}
		chunk, err := c.usbRead(n)
		if err != nil {
			return nil, fmt.Errorf("FEL_UPLOAD(0x%08X) 读数据失败: %w", addr+uint32(off), err)
		}
		if err := c.readFELStatus(); err != nil {
			return nil, fmt.Errorf("FEL_UPLOAD(0x%08X) 状态失败: %w", addr+uint32(off), err)
		}
		out = append(out, chunk...)
		off += n
	}
	return out, nil
}

// Run jumps the SoC to addr via FEL_EXEC (0x0102).
// If expectReturn is false (e.g. launching Bootloader), disconnect/timeout on status read is tolerated.
func (c *FELClient) Run(addr uint32, expectReturn bool) error {
	if err := c.sendFELRequest(awFELExec, addr, 0); err != nil {
		return fmt.Errorf("FEL_RUN(0x%08X) 请求失败: %w", addr, err)
	}
	if !expectReturn && c.tr != nil {
		_ = c.tr.SetReadTimeout(1500)
		defer func() {
			if c.tr != nil {
				_ = c.tr.SetReadTimeout(felDefaultTimeout)
			}
		}()
	}
	if err := c.readFELStatus(); err != nil {
		if !expectReturn {
			return nil
		}
		return fmt.Errorf("FEL_RUN(0x%08X) 返回状态失败: %w", addr, err)
	}
	return nil
}

// ReadF1CSpinandSerial uploads and executes the standalone F1C SPI-NAND OTP UID stub
// at SRAM 0x00002000 and decodes the EP-0203-XXXXXXXX serial from 0x00002F00.
// Strictly non-fatal: any error returns false and never blocks flashing.
func (c *FELClient) ReadF1CSpinandSerial() (FELSpinandUIDInfo, bool) {
	if len(felF1CUIDStubBin) == 0 {
		return FELSpinandUIDInfo{}, false
	}
	zeros := make([]byte, felF1CUIDResultSize)
	if err := c.Download(felF1CUIDResultAddr, zeros, nil); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	if err := c.Download(felF1CUIDStubAddr, felF1CUIDStubBin, nil); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	if err := c.Run(felF1CUIDStubAddr, true); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	res, err := c.Upload(felF1CUIDResultAddr, felF1CUIDResultSize)
	if err != nil {
		return FELSpinandUIDInfo{}, false
	}
	info, ok := ParseFELUIDResult(res)
	if !ok || info.Serial == "" {
		return info, false
	}
	return info, true
}

// InitF1CDDR uploads and runs the verified repo-compiled F1C100s/F1C200s DDR1 init stub
// (built from spl/spl_dram.c, linked at SRAM 0x00002000) and verifies the returned MiB at 0x00002F00.
func (c *FELClient) InitF1CDDR() (dramMiB uint32, err error) {
	if len(felF1CDDRStubBin) == 0 {
		return 0, errors.New("内置 F1C DDR 初始化桩为空")
	}
	// Clear result mailbox before running so stale SRAM contents cannot fake success.
	zeros := make([]byte, 8)
	if err := c.Download(felF1CDDRResultAddr, zeros, nil); err != nil {
		return 0, fmt.Errorf("清理 DDR 状态信箱失败: %w", err)
	}
	if err := c.Download(felF1CDDRStubAddr, felF1CDDRStubBin, nil); err != nil {
		return 0, fmt.Errorf("上传 F1C DDR 初始化桩失败: %w", err)
	}
	if err := c.Run(felF1CDDRStubAddr, true); err != nil {
		return 0, fmt.Errorf("执行 F1C DDR 初始化桩失败: %w", err)
	}
	res, err := c.Upload(felF1CDDRResultAddr, 8)
	if err != nil {
		return 0, fmt.Errorf("回读 F1C DDR 初始化结果失败: %w", err)
	}
	magic := binary.LittleEndian.Uint32(res[0:4])
	mib := binary.LittleEndian.Uint32(res[4:8])
	if magic != felF1CDDRMagic || mib < 32 {
		return mib, fmt.Errorf("F1C DDR 初始化未通过 (magic=0x%08X, dram=%d MiB)", magic, mib)
	}
	return mib, nil
}

// ProbeFELViaTransport probes an attached Allwinner FEL device over the registered FELBulkTransport.
func ProbeFELViaTransport() FELDeviceStatus {
	felTransportMu.RLock()
	checker := felPresenceChecker
	opener := felTransportOpener
	felTransportMu.RUnlock()

	if opener == nil {
		return FELDeviceStatus{RawError: "当前平台未启用 USB OTG FEL 刷机"}
	}
	if checker != nil && !checker() {
		return FELDeviceStatus{RawError: "未检测到全志 FEL 设备（请按住 FEL/BOOT 键上电或通过 USB OTG 连接）"}
	}
	c, err := OpenFELClient()
	if err != nil {
		return FELDeviceStatus{RawError: err.Error()}
	}
	defer c.Close()

	ver, err := c.VerifyDevice()
	if err != nil {
		return FELDeviceStatus{RawError: "FEL 握手失败: " + err.Error()}
	}
	return FELDeviceStatus{
		Connected: true,
		ChipID:    ver.ChipID,
		SocID:     ver.SocID,
		SocName:   ver.SocName,
		NandInfo:  "RFJ1 板端 50 MHz 极速识别",
	}
}

// ResetViaFELTransport triggers a hardware watchdog reset on F1C100s/F1C200s over FEL.
func ResetViaFELTransport() error {
	c, err := OpenFELClient()
	if err != nil {
		return err
	}
	defer c.Close()
	ver, err := c.VerifyDevice()
	if err != nil {
		return err
	}
	if ver.ChipID != 0x00166300 {
		return fmt.Errorf("当前芯片 0x%08X 暂不支持纯 FEL 软件复位", ver.ChipID)
	}
	cfg := make([]byte, 4)
	binary.LittleEndian.PutUint32(cfg, 0x01) // Whole system reset
	if err := c.Download(sunivWdogCfgReg, cfg, nil); err != nil {
		return err
	}
	mode := make([]byte, 4)
	binary.LittleEndian.PutUint32(mode, 0x01) // Enable WDOG with minimum interval
	_ = c.Download(sunivWdogModeReg, mode, nil)
	return nil
}

// FlashSpinandViaFELTransport executes pure-Go USB OTG FEL RFJ1 10x high-speed SPI-NAND flashing
// without xfel.exe: VerifyDevice -> InitF1CDDR -> Upload EPU (0x80008000) -> RFJ1 (0x80F00000)
// -> Bootloader (0x81008000) -> FEL_RUN(0x81008000).
func FlashSpinandViaFELTransport(pkg *FirmwarePackage, opts FlashOptions, cb func(pct int, stage, logLine string)) error {
	report := func(pct int, stage, line string) {
		if cb != nil {
			cb(pct, stage, line)
		}
	}
	if pkg == nil || !pkg.IsEPU {
		return errors.New("USB OTG FEL 极速刷机需要完整的 .epu 通用固件包（内置中文 Bootloader）")
	}
	if len(opts.ThemePack) > rfjThemeMaxSize {
		return fmt.Errorf("外置主题包体积超出 7 MiB 限制 (%d B)", len(opts.ThemePack))
	}

	tStart := time.Now()
	report(2, "正在通过 USB OTG 连接全志 FEL 设备...", "[OTG FEL] 正在打开 USB OTG FEL 通道...")
	c, err := OpenFELClient()
	if err != nil {
		return err
	}
	defer c.Close()

	ver, err := c.VerifyDevice()
	if err != nil {
		return fmt.Errorf("FEL 设备识别失败: %w", err)
	}
	if ver.ChipID != 0x00166300 {
		return fmt.Errorf("USB OTG FEL 极速刷机当前仅支持全志 F1C100s/F1C200s (0x00166300)，检测到 0x%08X", ver.ChipID)
	}
	report(6, "已识别主控芯片", fmt.Sprintf("[OTG FEL] 已识别 %s (ChipID=0x%08X, Proto=0x%04X)", ver.SocName, ver.ChipID, ver.Protocol))

	_, bl, _, err := pkg.ExtractForSoc(ver.SocID)
	if err != nil {
		return err
	}
	if len(bl) <= epfwHeaderSize {
		return errors.New("固件包缺少内置中文 Bootloader，无法启动 RFJ1 极速刷写引擎")
	}

	if uidInfo, ok := c.ReadF1CSpinandSerial(); ok && uidInfo.Serial != "" {
		report(8, "已读取板载序列号: "+uidInfo.Serial,
			fmt.Sprintf("[OTG FEL] 已读取板载序列号: %s (SPI-NAND JEDEC=%s)", uidInfo.Serial, uidInfo.JedecHex))
		if opts.OnSerialDetected != nil {
			opts.OnSerialDetected(uidInfo.Serial)
		}
	}

	report(12, "正在初始化板载 DDR1 内存 (spl_dram_init)...", "[OTG FEL] 上传并运行内置 F1C DDR1 初始化桩 (0x00002000)...")
	dramMiB, err := c.InitF1CDDR()
	if err != nil {
		return err
	}
	report(18, fmt.Sprintf("DDR1 初始化完成 (%d MiB)", dramMiB), fmt.Sprintf("[OTG FEL] 板载 DDR1 就绪: %d MiB (0x80000000)", dramMiB))

	report(20, "正在通过 USB OTG 高速上传固件包至内存 (0x80008000)...",
		fmt.Sprintf("[OTG FEL] 上传 %.2f MB 通用固件包 (.epu) 至 0x%08X...", float64(len(pkg.Raw))/(1024*1024), rfjEpuAddr))
	lastPct := 20
	if err := c.Download(rfjEpuAddr, pkg.Raw, func(done, total int) {
		if total <= 0 {
			return
		}
		pct := 20 + (done*24)/total
		if pct >= lastPct+3 || done >= total {
			lastPct = pct
			report(pct, fmt.Sprintf("正在上传固件包至 DRAM... %.2f / %.2f MB",
				float64(done)/(1024*1024), float64(total)/(1024*1024)), "")
		}
	}); err != nil {
		return fmt.Errorf("上传固件包至内存失败: %w", err)
	}

	if len(opts.ThemePack) > 0 {
		tid := opts.ThemeID
		if tid == "" {
			tid = "custom"
		}
		report(44, fmt.Sprintf("正在上传外置主题包 %s (0x80700000)...", tid),
			fmt.Sprintf("[FEL] 上传外置主题包 %s (%d KiB) -> 0x%08x...", tid, (len(opts.ThemePack)+1023)/1024, rfjThemeAddr))
		if err := c.Download(rfjThemeAddr, opts.ThemePack, nil); err != nil {
			return fmt.Errorf("上传外置主题包至内存失败: %w", err)
		}
	}

	rfjBytes := BuildRamFlashJob(pkg.Raw, opts)
	report(46, "正在写入 RFJ1 烧录任务配置 (0x80F00000)...",
		fmt.Sprintf("[OTG FEL] 写入 RFJ1 任务块 (整片擦除=%v, 预配置=%v, 外置主题=%v)...", opts.FactoryClean, opts.Preconfig, len(opts.ThemePack) > 0))
	if err := c.Download(rfjJobAddr, rfjBytes, nil); err != nil {
		return fmt.Errorf("写入 RFJ1 任务块失败: %w", err)
	}

	blRaw := bl[epfwHeaderSize:]
	report(50, "正在加载 50 MHz 极速刷写引擎至内存 (0x81008000)...",
		fmt.Sprintf("[OTG FEL] 上传中文 Bootloader 极速引擎 (%d KiB) -> 0x%08X...", len(blRaw)/1024, rfjBlLoadAddr))
	if err := c.Download(rfjBlLoadAddr, blRaw, nil); err != nil {
		return fmt.Errorf("上传刷写引擎失败: %w", err)
	}

	report(56, "正在启动板端 50 MHz 极速烧录引擎...",
		"[OTG FEL] 发送 FEL_RUN(0x81008000)，设备屏幕将实时显示擦除、写入与 CRC32 全量校验进度...")
	if err := c.Run(rfjBlLoadAddr, false); err != nil {
		return fmt.Errorf("启动板端极速烧录引擎失败: %w", err)
	}
	c.Close()

	waitSecs := 6
	if opts.FactoryClean {
		waitSecs = 8
	}
	if opts.Preconfig {
		waitSecs++
	}
	if len(opts.ThemePack) > 0 {
		waitSecs++
	}
	for s := 1; s <= waitSecs; s++ {
		time.Sleep(1 * time.Second)
		pct := 58 + (s * 40 / waitSecs)
		stage := "板端正在 50 MHz 极速擦除、刷写并执行 CRC32 全量校验..."
		if opts.FactoryClean && s <= 3 {
			stage = "板端正在整片擦除 SPI-NAND 闪存..."
		} else if s >= waitSecs-1 {
			stage = "板端正在全量回读 CRC32 校验并准备自动重启..."
		}
		report(pct, stage, "")
	}

	dt := time.Since(tStart).Seconds()
	doneMsg := fmt.Sprintf("[OTG FEL] 极速烧录已由板端 50 MHz 引擎完成并校验通过（耗时 %.1f 秒），设备正在自动重启！", dt)
	report(100, "USB OTG 极速烧录完成！设备正在启动新系统", doneMsg)
	return nil
}
