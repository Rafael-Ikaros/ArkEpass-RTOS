package core

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

const (
	epuMagic       = 0x31555045 // "EPU1"
	epuVersion     = 1
	epuMaxEntries  = 4
	epuHeaderSize  = 192
	epuEntrySize   = 32
	epfwMagic      = 0x57465045 // "EPFW"
	epfwHeaderSize = 64

	socF1C200S = 0x00166302
	socD1S     = 0x00185901

	sdSplOffset   = 16 * 512
	sdFwOffset    = 128 * 512
	sdBlOffset    = 20480 * 512
	sdFatStartLba = 24576

	// RAM-Assisted High-Speed FEL Flasher Job ("RFJ1", 64 bytes)
	rfjMagic           = 0x314A4652 // "RFJ1"
	rfjVersion         = 1
	rfjEpuAddr         = 0x80008000
	rfjThemeAddr       = 0x80700000
	rfjThemeMaxSize    = 7 * 1024 * 1024
	rfjJobAddr         = 0x80F00000
	rfjBlLoadAddr      = 0x81008000
	rfjFlagEraseAll    = 1 << 0
	rfjFlagPreconfig   = 1 << 1
	rfjFlagAutoReboot  = 1 << 2
	rfjBootHwWizard    = 0
	rfjBootQuickStart  = 1
	rfjBootMainScreen  = 2

	// Flat External Theme Pack Container ("TPK1")
	tpkMagic      = 0x314B5054 // "TPK1" LE
	tpkVersion    = 1
	tpkHeaderSize = 48
	tpkEntrySize  = 56
	tpkMaxFiles   = 32
)

type FlashOptions struct {
	TurboRAM         bool
	FactoryClean     bool
	Preconfig        bool
	BoardRev         uint8  // 0=v0.2, 1=v0.3, 2=v0.5, 3=v0.6, 4=B0.1
	ScreenType       uint8  // 0=laowu, 1=hsd, 2=boe, 5=hg4274, 6=lcd10
	SwapBR           bool
	BootMode         uint8  // 0=hw_wizard, 1=quick_start, 2=main_screen
	Brightness       uint8  // 1..9
	UITheme          uint8  // Legacy hint: 0=rhine, 1=prts, ..., 0xFF=default
	ThemeID          string // Preferred string theme ID ("prts", "rhine", or custom); empty -> "prts"
	ThemePack        []byte // Optional pre-built TPK1 bundle uploaded to 0x80700000
	OnSerialDetected func(serial string)
}

func BoardRevName(rev uint8) string {
	switch rev {
	case 0:
		return "v0.2"
	case 1:
		return "v0.3"
	case 2:
		return "v0.5"
	case 3:
		return "v0.6"
	case 4:
		return "B0.1 (10\"价签)"
	default:
		return "v0.6"
	}
}

func ScreenName(scr uint8) string {
	switch SanitizeScreenType(scr) {
	case 0:
		return "laowu"
	case 1:
		return "hsd"
	case 2:
		return "boe"
	case 5:
		return "hg4274"
	case 6:
		return "lcd10"
	default:
		return "laowu"
	}
}

func BootModeName(m uint8) string {
	switch m {
	case rfjBootHwWizard:
		return "首次硬件选择向导"
	case rfjBootQuickStart:
		return "跳过硬件向导 → 直进快速上手"
	case rfjBootMainScreen:
		return "跳过全部向导 → 直进主屏"
	default:
		return "直进快速上手"
	}
}

// IsValidThemeID validates a theme ID matching ^[a-z0-9_-]{1,23}$.
func IsValidThemeID(id string) bool {
	if len(id) < 1 || len(id) > 23 {
		return false
	}
	for i := 0; i < len(id); i++ {
		c := id[i]
		ok := (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'
		if !ok {
			return false
		}
	}
	return true
}

func isSafeThemeFilename(name string) bool {
	if len(name) < 1 || len(name) > 39 {
		return false
	}
	if name == "." || name == ".." || strings.Contains(name, "..") {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':' {
			return false
		}
	}
	return true
}

// BuildThemePackTPK1 encodes a flat uncompressed TPK1 theme bundle matching include/epass_fw_header.h.
func BuildThemePackTPK1(themeID string, files map[string][]byte) ([]byte, error) {
	if !IsValidThemeID(themeID) {
		return nil, fmt.Errorf("无效的主题 ID %q（仅允许 1..23 位小写字母、数字、下划线或连字符）", themeID)
	}
	if len(files) < 1 || len(files) > tpkMaxFiles {
		return nil, fmt.Errorf("主题包文件数量无效: %d（允许 1..%d 个文件）", len(files), tpkMaxFiles)
	}

	names := make([]string, 0, len(files))
	for name := range files {
		if !isSafeThemeFilename(name) {
			return nil, fmt.Errorf("主题包包含非法文件名: %q", name)
		}
		names = append(names, name)
	}
	sort.Strings(names)

	dataRegionStart := uint64(tpkHeaderSize + len(names)*tpkEntrySize)
	totalSize := dataRegionStart
	for _, name := range names {
		totalSize += uint64(len(files[name]))
		if totalSize > rfjThemeMaxSize {
			return nil, fmt.Errorf("主题包体积超出 7 MiB 限制（当前 > %.2f MiB）", float64(totalSize)/(1024*1024))
		}
	}

	buf := make([]byte, int(totalSize))
	curOff := uint32(dataRegionStart)
	for i, name := range names {
		data := files[name]
		copy(buf[curOff:curOff+uint32(len(data))], data)

		eOff := tpkHeaderSize + i*tpkEntrySize
		copy(buf[eOff:eOff+40], []byte(name))
		binary.LittleEndian.PutUint32(buf[eOff+40:eOff+44], curOff)
		binary.LittleEndian.PutUint32(buf[eOff+44:eOff+48], uint32(len(data)))
		binary.LittleEndian.PutUint32(buf[eOff+48:eOff+52], crc32.ChecksumIEEE(data))
		binary.LittleEndian.PutUint32(buf[eOff+52:eOff+56], 0)
		curOff += uint32(len(data))
	}

	payloadCRC := crc32.ChecksumIEEE(buf[dataRegionStart:totalSize])
	binary.LittleEndian.PutUint32(buf[0:4], tpkMagic)
	binary.LittleEndian.PutUint32(buf[4:8], tpkVersion)
	copy(buf[8:32], []byte(themeID))
	binary.LittleEndian.PutUint32(buf[32:36], uint32(len(names)))
	binary.LittleEndian.PutUint32(buf[36:40], uint32(totalSize))
	binary.LittleEndian.PutUint32(buf[40:44], payloadCRC)
	binary.LittleEndian.PutUint32(buf[44:48], crc32.ChecksumIEEE(buf[0:44]))
	return buf, nil
}

// SanitizeScreenType maps deprecated screen IDs (3=boe_035, 4=hsd_nv3052) or invalid IDs
// to supported panel types (0=laowu, 1=hsd, 2=boe, 5=hg4274, 6=lcd10).
func SanitizeScreenType(screen uint8) uint8 {
	switch screen {
	case 0, 1, 2, 5, 6:
		return screen
	case 3: // deprecated boe_035 -> boe
		return 2
	case 4: // deprecated hsd_nv3052 -> hsd
		return 1
	default:
		return 0
	}
}

// DefaultSwapBRForScreen returns the hardware-matched TCON0 swap_br setting for a panel.
// laowu (0) and lcd10 (6) use swap_br=1; hsd (1), boe (2), and hg4274 (5) use swap_br=0.
func DefaultSwapBRForScreen(screen uint8) bool {
	switch SanitizeScreenType(screen) {
	case 0, 6:
		return true
	case 1, 2, 5:
		return false
	default:
		return false
	}
}

func BuildRamFlashJob(epuBytes []byte, opts FlashOptions) []byte {
	buf := make([]byte, 64)
	var flags uint32 = rfjFlagAutoReboot
	if opts.FactoryClean {
		flags |= rfjFlagEraseAll
	}
	if opts.Preconfig {
		flags |= rfjFlagPreconfig
	}
	bright := opts.Brightness
	if bright < 1 || bright > 9 {
		bright = 6
	}
	scr := SanitizeScreenType(opts.ScreenType)
	var swap uint8
	if DefaultSwapBRForScreen(scr) {
		swap = 1
	}
	uiTheme := opts.UITheme
	if opts.ThemeID != "" {
		tid := strings.ToLower(strings.TrimSpace(opts.ThemeID))
		if tid == "prts" {
			uiTheme = 1
		} else if meta, ok := OfficialThemeByID(tid); ok {
			uiTheme = meta.Index
		} else {
			uiTheme = 0xFF
		}
	} else if uiTheme > 5 {
		uiTheme = 0xFF
	}
	binary.LittleEndian.PutUint32(buf[0:4], rfjMagic)
	binary.LittleEndian.PutUint32(buf[4:8], rfjVersion)
	binary.LittleEndian.PutUint32(buf[8:12], flags)
	binary.LittleEndian.PutUint32(buf[12:16], rfjEpuAddr)
	binary.LittleEndian.PutUint32(buf[16:20], uint32(len(epuBytes)))
	binary.LittleEndian.PutUint32(buf[20:24], crc32.ChecksumIEEE(epuBytes))
	buf[24] = opts.BoardRev
	buf[25] = scr
	buf[26] = swap
	buf[27] = opts.BootMode
	buf[28] = bright
	buf[29] = uiTheme
	buf[30] = 0
	buf[31] = 0
	if len(opts.ThemePack) > 0 && len(opts.ThemePack) <= rfjThemeMaxSize {
		binary.LittleEndian.PutUint32(buf[32:36], rfjThemeAddr)
		binary.LittleEndian.PutUint32(buf[36:40], uint32(len(opts.ThemePack)))
		binary.LittleEndian.PutUint32(buf[40:44], crc32.ChecksumIEEE(opts.ThemePack))
	}
	binary.LittleEndian.PutUint32(buf[60:64], crc32.ChecksumIEEE(buf[0:60]))
	return buf
}

type EpuEntry struct {
	SocID      uint32
	ArchFlags  uint32
	EpfwOffset uint32
	EpfwSize   uint32
	EpfwCRC32  uint32
	SplOffset  uint32
	SplSize    uint32
	SplCRC32   uint32
}

type FirmwarePackage struct {
	Path       string
	IsEPU      bool
	ReleaseTag string
	Raw        []byte
	BLOffset   uint32
	BLSize     uint32
	BLCRC32    uint32
	Entries    []EpuEntry
	// For standalone .epfw
	SingleSocID uint32
}

func cstr(b []byte) string {
	if idx := bytes.IndexByte(b, 0); idx >= 0 {
		b = b[:idx]
	}
	return strings.TrimSpace(string(b))
}

func socDisplayName(socID uint32) string {
	switch socID {
	case socF1C200S, 0x00166301, 0x00166300:
		return "全志 F1C100s / F1C200s"
	case socD1S, 0x00185900:
		return "全志 D1s / F133"
	default:
		return fmt.Sprintf("未知芯片 (0x%08X)", socID)
	}
}

func LoadFirmwarePackage(path string) (*FirmwarePackage, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("无法读取固件文件: %w", err)
	}
	return ParseFirmwareBytes(path, raw)
}

func ParseFirmwareBytes(path string, raw []byte) (*FirmwarePackage, error) {
	if len(raw) < epfwHeaderSize {
		return nil, errors.New("文件体积过小，不是有效的 .epu 或 .epfw 固件")
	}
	magic := binary.LittleEndian.Uint32(raw[0:4])
	if magic == epuMagic {
		if len(raw) < epuHeaderSize {
			return nil, errors.New("EPU 头部不完整")
		}
		ver := binary.LittleEndian.Uint32(raw[4:8])
		count := binary.LittleEndian.Uint32(raw[8:12])
		hcrc := binary.LittleEndian.Uint32(raw[12:16])
		if ver != epuVersion || count == 0 || count > epuMaxEntries {
			return nil, fmt.Errorf("不支持的 EPU 版本或条目数 (ver=%d, count=%d)", ver, count)
		}
		hdrCopy := make([]byte, epuHeaderSize)
		copy(hdrCopy, raw[:epuHeaderSize])
		binary.LittleEndian.PutUint32(hdrCopy[12:16], 0)
		if calc := crc32.ChecksumIEEE(hdrCopy); calc != hcrc {
			return nil, fmt.Errorf("EPU 头部 CRC32 校验失败 (0x%08X != 0x%08X)", calc, hcrc)
		}
		pkg := &FirmwarePackage{
			Path:       path,
			IsEPU:      true,
			ReleaseTag: cstr(raw[16:48]),
			Raw:        raw,
			BLOffset:   binary.LittleEndian.Uint32(raw[48:52]),
			BLSize:     binary.LittleEndian.Uint32(raw[52:56]),
			BLCRC32:    binary.LittleEndian.Uint32(raw[56:60]),
		}
		if pkg.BLSize > 0 {
			if uint64(pkg.BLOffset)+uint64(pkg.BLSize) > uint64(len(raw)) {
				return nil, errors.New("EPU 内置 Bootloader 越界")
			}
			bl := raw[pkg.BLOffset : pkg.BLOffset+pkg.BLSize]
			if crc32.ChecksumIEEE(bl) != pkg.BLCRC32 {
				return nil, errors.New("EPU 内置 Bootloader CRC32 校验失败")
			}
		}
		for i := uint32(0); i < count; i++ {
			off := 64 + i*epuEntrySize
			e := EpuEntry{
				SocID:      binary.LittleEndian.Uint32(raw[off : off+4]),
				ArchFlags:  binary.LittleEndian.Uint32(raw[off+4 : off+8]),
				EpfwOffset: binary.LittleEndian.Uint32(raw[off+8 : off+12]),
				EpfwSize:   binary.LittleEndian.Uint32(raw[off+12 : off+16]),
				EpfwCRC32:  binary.LittleEndian.Uint32(raw[off+16 : off+20]),
				SplOffset:  binary.LittleEndian.Uint32(raw[off+20 : off+24]),
				SplSize:    binary.LittleEndian.Uint32(raw[off+24 : off+28]),
				SplCRC32:   binary.LittleEndian.Uint32(raw[off+28 : off+32]),
			}
			if uint64(e.EpfwOffset)+uint64(e.EpfwSize) > uint64(len(raw)) {
				return nil, errors.New("EPU 内置 RTOS 镜像越界")
			}
			if crc32.ChecksumIEEE(raw[e.EpfwOffset:e.EpfwOffset+e.EpfwSize]) != e.EpfwCRC32 {
				return nil, errors.New("EPU 内置 RTOS CRC32 校验失败")
			}
			if e.SplSize > 0 {
				if uint64(e.SplOffset)+uint64(e.SplSize) > uint64(len(raw)) {
					return nil, errors.New("EPU 内置 SPL 越界")
				}
				if crc32.ChecksumIEEE(raw[e.SplOffset:e.SplOffset+e.SplSize]) != e.SplCRC32 {
					return nil, errors.New("EPU 内置 SPL CRC32 校验失败")
				}
			}
			pkg.Entries = append(pkg.Entries, e)
		}
		return pkg, nil
	}

	if magic == epfwMagic {
		payloadLen := binary.LittleEndian.Uint32(raw[8:12])
		payloadCRC := binary.LittleEndian.Uint32(raw[20:24])
		hdrCRC := binary.LittleEndian.Uint32(raw[24:28])
		socID := binary.LittleEndian.Uint32(raw[28:32])
		if uint64(epfwHeaderSize)+uint64(payloadLen) > uint64(len(raw)) {
			return nil, errors.New("EPFW 文件被截断")
		}
		hdrCopy := make([]byte, epfwHeaderSize)
		copy(hdrCopy, raw[:epfwHeaderSize])
		binary.LittleEndian.PutUint32(hdrCopy[24:28], 0)
		if crc32.ChecksumIEEE(hdrCopy) != hdrCRC {
			return nil, errors.New("EPFW 头部 CRC32 校验失败")
		}
		if crc32.ChecksumIEEE(raw[epfwHeaderSize:epfwHeaderSize+payloadLen]) != payloadCRC {
			return nil, errors.New("EPFW 载荷 CRC32 校验失败")
		}
		if socID == 0 {
			socID = socF1C200S
		}
		return &FirmwarePackage{
			Path:        path,
			IsEPU:       false,
			ReleaseTag:  cstr(raw[32:64]),
			Raw:         raw[:epfwHeaderSize+payloadLen],
			SingleSocID: socID,
		}, nil
	}

	return nil, fmt.Errorf("未识别的固件格式 (Magic=0x%08X)，请选择 .epu 或 .epfw 文件", magic)
}

func (p *FirmwarePackage) Summary() string {
	sizeMB := float64(len(p.Raw)) / (1024 * 1024)
	if p.IsEPU {
		parts := []string{}
		hasSPL := false
		for _, e := range p.Entries {
			if e.SplSize > 0 {
				hasSPL = true
			}
		}
		if hasSPL {
			parts = append(parts, "SPL")
		}
		if p.BLSize > 0 {
			parts = append(parts, "中文 Bootloader")
		}
		parts = append(parts, "RTOS")
		return fmt.Sprintf("%s (%s, %.2f MB)", p.ReleaseTag, strings.Join(parts, "+"), sizeMB)
	}
	return fmt.Sprintf("单槽镜像 %s · %s (%.2f MB)", p.ReleaseTag, socDisplayName(p.SingleSocID), sizeMB)
}

func (p *FirmwarePackage) ExtractForSoc(socID uint32) (spl, bl, epfw []byte, err error) {
	if !p.IsEPU {
		if (p.SingleSocID & 0xFFFFFF00) != (socID & 0xFFFFFF00) {
			return nil, nil, nil, fmt.Errorf("固件目标芯片 (%s) 与当前设备 (%s) 不匹配",
				socDisplayName(p.SingleSocID), socDisplayName(socID))
		}
		return nil, nil, p.Raw, nil
	}
	for _, e := range p.Entries {
		if (e.SocID & 0xFFFFFF00) == (socID & 0xFFFFFF00) {
			epfw = p.Raw[e.EpfwOffset : e.EpfwOffset+e.EpfwSize]
			if e.SplSize > 0 {
				spl = p.Raw[e.SplOffset : e.SplOffset+e.SplSize]
			}
			if p.BLSize > 0 {
				bl = p.Raw[p.BLOffset : p.BLOffset+p.BLSize]
			}
			return spl, bl, epfw, nil
		}
	}
	return nil, nil, nil, fmt.Errorf("该 .epu 固件包中不包含 %s 的固件", socDisplayName(socID))
}

type SDImageInfo struct {
	Path        string
	IsZip       bool
	ZipEntry    string
	EmbeddedZip []byte
	SizeBytes   int64
	FWTag       string
	HasBL       bool
	Clusters    uint32
}

// InspectSDImageZipBytes validates an embedded/in-memory .img.zip SD card image
// without writing any temporary file to disk.
func InspectSDImageZipBytes(virtualPath string, zipBytes []byte) (*SDImageInfo, error) {
	zr, err := zip.NewReader(bytes.NewReader(zipBytes), int64(len(zipBytes)))
	if err != nil {
		return nil, fmt.Errorf("无法解析内置 ZIP 镜像: %w", err)
	}
	var target *zip.File
	for _, f := range zr.File {
		if strings.HasSuffix(strings.ToLower(f.Name), ".img") {
			target = f
			break
		}
	}
	if target == nil {
		return nil, errors.New("内置 ZIP 压缩包内未找到 .img 镜像文件")
	}
	info := &SDImageInfo{
		Path:        virtualPath,
		IsZip:       true,
		ZipEntry:    target.Name,
		EmbeddedZip: zipBytes,
		SizeBytes:   int64(target.UncompressedSize64),
	}
	headLen := int64(sdFatStartLba+1) * 512
	if info.SizeBytes < headLen {
		return nil, errors.New("内置 SD 镜像体积过小，不是有效的冷启镜像")
	}
	rc, err := target.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	buf := make([]byte, headLen)
	if _, err := io.ReadFull(rc, buf); err != nil {
		return nil, fmt.Errorf("读取内置 ZIP 镜像头部失败: %w", err)
	}
	if err := validateSDImageHead(buf, info); err != nil {
		return nil, err
	}
	return info, nil
}

func InspectSDImage(path string) (*SDImageInfo, error) {
	ext := strings.ToLower(filepath.Ext(path))
	var r io.ReaderAt
	var size int64
	var closer io.Closer
	info := &SDImageInfo{Path: path}

	if ext == ".zip" {
		zr, err := zip.OpenReader(path)
		if err != nil {
			return nil, fmt.Errorf("无法打开 ZIP 镜像包: %w", err)
		}
		defer zr.Close()
		var target *zip.File
		for _, f := range zr.File {
			if strings.HasSuffix(strings.ToLower(f.Name), ".img") {
				target = f
				break
			}
		}
		if target == nil {
			return nil, errors.New("ZIP 压缩包内未找到 .img 镜像文件")
		}
		info.IsZip = true
		info.ZipEntry = target.Name
		info.SizeBytes = int64(target.UncompressedSize64)
		// Read first 12.1 MiB to validate header/SPL/FW/BL/FAT32 VBR
		rc, err := target.Open()
		if err != nil {
			return nil, err
		}
		defer rc.Close()
		headLen := int64(sdFatStartLba+1) * 512
		if info.SizeBytes < headLen {
			return nil, errors.New("SD 镜像体积过小，不是有效的冷启镜像")
		}
		buf := make([]byte, headLen)
		if _, err := io.ReadFull(rc, buf); err != nil {
			return nil, fmt.Errorf("读取 ZIP 内镜像头部失败: %w", err)
		}
		if err := validateSDImageHead(buf, info); err != nil {
			return nil, err
		}
		return info, nil
	}

	f, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("无法打开镜像文件: %w", err)
	}
	closer = f
	defer closer.Close()
	st, err := f.Stat()
	if err != nil {
		return nil, err
	}
	r = f
	size = st.Size()
	info.SizeBytes = size
	headLen := int64(sdFatStartLba+1) * 512
	if size < headLen {
		return nil, errors.New("镜像体积过小，不是有效的 ArkEPass TF 卡冷启镜像")
	}
	buf := make([]byte, headLen)
	if _, err := r.ReadAt(buf, 0); err != nil {
		return nil, fmt.Errorf("读取镜像头部失败: %w", err)
	}
	if err := validateSDImageHead(buf, info); err != nil {
		return nil, err
	}
	return info, nil
}

func validateSDImageHead(buf []byte, info *SDImageInfo) error {
	if buf[510] != 0x55 || buf[511] != 0xAA {
		return errors.New("镜像 MBR 签名无效 (缺少 55 AA)")
	}
	if string(buf[sdSplOffset+4:sdSplOffset+12]) != "eGON.BT0" {
		return errors.New("镜像缺少全志 eGON.BT0 SPL 引导头")
	}
	if binary.LittleEndian.Uint32(buf[sdFwOffset:sdFwOffset+4]) != epfwMagic {
		return errors.New("镜像 64 KiB 处缺少有效的 EPFW 系统镜像")
	}
	info.FWTag = cstr(buf[sdFwOffset+32 : sdFwOffset+64])
	if binary.LittleEndian.Uint32(buf[sdBlOffset:sdBlOffset+4]) == epfwMagic {
		info.HasBL = true
	}
	vbr := buf[sdFatStartLba*512 : (sdFatStartLba+1)*512]
	if vbr[510] == 0x55 && vbr[511] == 0xAA {
		spc := uint32(vbr[13])
		rsv := uint32(binary.LittleEndian.Uint16(vbr[14:16]))
		nfats := uint32(vbr[16])
		totsec := binary.LittleEndian.Uint32(vbr[32:36])
		fatsz32 := binary.LittleEndian.Uint32(vbr[36:40])
		if spc > 0 && totsec > rsv+nfats*fatsz32 {
			info.Clusters = (totsec - (rsv + nfats*fatsz32)) / spc
		}
	}
	return nil
}

func (s *SDImageInfo) Summary() string {
	bl := "无"
	if s.HasBL {
		bl = "含中文 Bootloader"
	}
	src := "IMG"
	if len(s.EmbeddedZip) > 0 {
		src = "内置直写"
	} else if s.IsZip {
		src = "ZIP 直写"
	}
	return fmt.Sprintf("[%s] %s · %.1f MB · %s", src, s.FWTag, float64(s.SizeBytes)/(1024*1024), bl)
}

// UnifiedBundleResult holds whatever valid firmware (.epu/.epfw) and/or SD card
// image (.img) were discovered inside a single file or unified ZIP bundle.
type UnifiedBundleResult struct {
	SourcePath string
	FW         *FirmwarePackage
	SD         *SDImageInfo
}

// LoadUnifiedBundle accepts a unified .zip bundle (containing .epu and/or .img),
// a standalone .epu/.epfw firmware package, or a standalone .img/.img.zip SD image.
func LoadUnifiedBundle(path string) (*UnifiedBundleResult, error) {
	ext := strings.ToLower(filepath.Ext(path))
	res := &UnifiedBundleResult{SourcePath: path}

	switch ext {
	case ".epu", ".epfw":
		pkg, err := LoadFirmwarePackage(path)
		if err != nil {
			return nil, err
		}
		res.FW = pkg
		return res, nil
	case ".img":
		sd, err := InspectSDImage(path)
		if err != nil {
			return nil, err
		}
		res.SD = sd
		return res, nil
	case ".zip":
		zr, err := zip.OpenReader(path)
		if err != nil {
			return nil, fmt.Errorf("无法打开 ZIP 固件包: %w", err)
		}
		defer zr.Close()

		var epuEntry, epfwEntry, imgEntry *zip.File
		for _, f := range zr.File {
			if f.FileInfo().IsDir() {
				continue
			}
			low := strings.ToLower(f.Name)
			switch {
			case strings.HasSuffix(low, ".epu") && epuEntry == nil:
				epuEntry = f
			case strings.HasSuffix(low, ".epfw") && !strings.Contains(low, "bootloader") && epfwEntry == nil:
				epfwEntry = f
			case strings.HasSuffix(low, ".img") && imgEntry == nil:
				imgEntry = f
			}
		}

		fwTarget := epuEntry
		if fwTarget == nil {
			fwTarget = epfwEntry
		}
		var firstErr error
		if fwTarget != nil {
			rc, err := fwTarget.Open()
			if err != nil {
				firstErr = fmt.Errorf("读取 ZIP 内固件 %s 失败: %w", fwTarget.Name, err)
			} else {
				raw, rerr := io.ReadAll(io.LimitReader(rc, 64*1024*1024))
				_ = rc.Close()
				if rerr != nil {
					firstErr = fmt.Errorf("解压 ZIP 内固件 %s 失败: %w", fwTarget.Name, rerr)
				} else if pkg, perr := ParseFirmwareBytes(path+"::"+fwTarget.Name, raw); perr != nil {
					firstErr = perr
				} else {
					res.FW = pkg
				}
			}
		}
		if imgEntry != nil {
			sd, serr := InspectSDImage(path)
			if serr != nil && firstErr == nil {
				firstErr = serr
			} else if serr == nil {
				res.SD = sd
			}
		}
		if res.FW == nil && res.SD == nil {
			if firstErr != nil {
				return nil, firstErr
			}
			return nil, errors.New("ZIP 包内未找到有效的 .epu/.epfw 固件或 .img TF 卡镜像")
		}
		return res, nil
	default:
		// Try firmware first, then SD image
		if pkg, err := LoadFirmwarePackage(path); err == nil {
			res.FW = pkg
			return res, nil
		}
		if sd, err := InspectSDImage(path); err == nil {
			res.SD = sd
			return res, nil
		}
		return nil, fmt.Errorf("不支持的文件格式: %s（请选择 .zip 融合包、.epu/.epfw 或 .img）", filepath.Base(path))
	}
}
