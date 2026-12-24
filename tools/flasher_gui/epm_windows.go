package main

import (
	"bytes"
	"embed"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"hash/crc32"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

//go:embed bundled_apps/*/*
var embeddedAppsFS embed.FS

// Pure-Go Zero-CGO ePass Device Manager (epm.iccmc.cc) WinUSB Protocol Client.
// Discovers ArkEPass in WebUSB/EPASS mode (VID=0x1D6B, PID=0x0203) using the exact
// MS OS 1.0 WCID DeviceInterfaceGUID {0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401},
// queries HELLO + DEVINFO identically to epm.iccmc.cc, and hot-installs /
// uninstalls dynamic ".epapp" native app packages over Bulk OUT 0x02 / IN 0x81.

const (
	epmMagic      = 0x45504153 // "EPAS" LE ("SAPE" on wire)
	epmVersion    = 1
	epmHeaderSize = 24

	epmMsgHello        = 1
	epmMsgStatus       = 2
	epmMsgError        = 3
	epmMsgFilePutBegin = 10
	epmMsgFilePutChunk = 11
	epmMsgFilePutEnd   = 12
	epmMsgFileGet      = 13
	epmMsgFileList     = 14
	epmMsgFileDelete   = 15
	epmMsgFileRename   = 16
	epmMsgFileMkdir    = 17
	epmMsgFileStat     = 18
	epmMsgCommandExec  = 20
	epmMsgCommandRes   = 21
	epmMsgDevInfo      = 30

	epmPipeOut = 0x02
	epmPipeIn  = 0x81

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

// ---------- EPM Binary Frame & KV Codec (100% compatible with usb_epm_responder.c) ----------

type epmKV struct {
	Key string
	Val string
}

func epmEncodeKV(kvs []epmKV) []byte {
	var buf bytes.Buffer
	var tmp [4]byte
	binary.LittleEndian.PutUint16(tmp[0:2], uint16(len(kvs)))
	buf.Write(tmp[0:2])
	for _, kv := range kvs {
		binary.LittleEndian.PutUint16(tmp[0:2], uint16(len(kv.Key)))
		binary.LittleEndian.PutUint16(tmp[2:4], uint16(len(kv.Val)))
		buf.Write(tmp[0:4])
		buf.WriteString(kv.Key)
		buf.WriteString(kv.Val)
	}
	return buf.Bytes()
}

func epmDecodeKV(data []byte) (map[string]string, error) {
	if len(data) < 2 {
		return nil, fmt.Errorf("kv payload too short")
	}
	cnt := int(binary.LittleEndian.Uint16(data[0:2]))
	off := 2
	out := make(map[string]string, cnt)
	for i := 0; i < cnt; i++ {
		if off+4 > len(data) {
			return nil, fmt.Errorf("kv truncated at entry %d", i)
		}
		kl := int(binary.LittleEndian.Uint16(data[off : off+2]))
		vl := int(binary.LittleEndian.Uint16(data[off+2 : off+4]))
		off += 4
		if off+kl+vl > len(data) {
			return nil, fmt.Errorf("kv value truncated at entry %d", i)
		}
		k := string(data[off : off+kl])
		off += kl
		v := string(data[off : off+vl])
		off += vl
		out[k] = v
	}
	return out, nil
}

func epmEncodeFrame(msgType uint16, reqID uint32, payload []byte) []byte {
	pkt := make([]byte, epmHeaderSize+len(payload))
	binary.LittleEndian.PutUint32(pkt[0:4], epmMagic)
	binary.LittleEndian.PutUint16(pkt[4:6], epmVersion)
	binary.LittleEndian.PutUint16(pkt[6:8], msgType)
	binary.LittleEndian.PutUint32(pkt[8:12], 0)
	binary.LittleEndian.PutUint32(pkt[12:16], reqID)
	binary.LittleEndian.PutUint32(pkt[16:20], uint32(len(payload)))
	var crc uint32
	if len(payload) > 0 {
		crc = crc32.ChecksumIEEE(payload)
		copy(pkt[epmHeaderSize:], payload)
	}
	binary.LittleEndian.PutUint32(pkt[20:24], crc)
	return pkt
}

func epmParseHeader(hdr []byte) (msgType uint16, reqID, payloadLen, payloadCRC uint32, err error) {
	if len(hdr) < epmHeaderSize {
		return 0, 0, 0, 0, fmt.Errorf("short epm header")
	}
	magic := binary.LittleEndian.Uint32(hdr[0:4])
	ver := binary.LittleEndian.Uint16(hdr[4:6])
	if magic != epmMagic || ver != epmVersion {
		return 0, 0, 0, 0, fmt.Errorf("bad epm magic/ver: 0x%08X v%d", magic, ver)
	}
	msgType = binary.LittleEndian.Uint16(hdr[6:8])
	reqID = binary.LittleEndian.Uint32(hdr[12:16])
	payloadLen = binary.LittleEndian.Uint32(hdr[16:20])
	payloadCRC = binary.LittleEndian.Uint32(hdr[20:24])
	return msgType, reqID, payloadLen, payloadCRC, nil
}

// ---------- WinUSB Device Discovery & Transport ----------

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

type EPMClient struct {
	devHandle syscall.Handle
	usbHandle uintptr
	reqSeq    uint32
	rxBuf     []byte
}

func OpenEPMClient() (*EPMClient, error) {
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
		timeout := uint32(20000)
		procWinUsbSetPipePolicy.Call(uh, epmPipeOut, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeout)))
		procWinUsbSetPipePolicy.Call(uh, epmPipeIn, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&timeout)))
		procWinUsbFlushPipe.Call(uh, epmPipeIn)

		c := &EPMClient{
			devHandle: h,
			usbHandle: uh,
			reqSeq:    1,
		}
		return c, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("无法打开 ePass WebUSB 设备")
	}
	return nil, lastErr
}

func (c *EPMClient) Close() {
	if c.usbHandle != 0 {
		procWinUsbFree.Call(c.usbHandle)
		c.usbHandle = 0
	}
	if c.devHandle != 0 && c.devHandle != syscall.InvalidHandle {
		_ = syscall.CloseHandle(c.devHandle)
		c.devHandle = 0
	}
}

func (c *EPMClient) writeAll(data []byte) error {
	for off := 0; off < len(data); {
		chunk := data[off:]
		if len(chunk) > 32768 {
			chunk = chunk[:32768]
		}
		var sent uint32
		ok, _, err := procWinUsbWritePipe.Call(
			c.usbHandle, epmPipeOut,
			uintptr(unsafe.Pointer(&chunk[0])),
			uintptr(len(chunk)),
			uintptr(unsafe.Pointer(&sent)),
			0,
		)
		if ok == 0 {
			return fmt.Errorf("WinUsb_WritePipe 失败: %v", err)
		}
		if sent == 0 {
			return fmt.Errorf("WinUsb_WritePipe 写入 0 字节")
		}
		off += int(sent)
	}
	return nil
}

func (c *EPMClient) readExact(need int) ([]byte, error) {
	tmp := make([]byte, 16384)
	for len(c.rxBuf) < need {
		var got uint32
		ok, _, err := procWinUsbReadPipe.Call(
			c.usbHandle, epmPipeIn,
			uintptr(unsafe.Pointer(&tmp[0])),
			uintptr(len(tmp)),
			uintptr(unsafe.Pointer(&got)),
			0,
		)
		if ok == 0 {
			return nil, fmt.Errorf("WinUsb_ReadPipe 失败: %v", err)
		}
		if got == 0 {
			continue
		}
		c.rxBuf = append(c.rxBuf, tmp[:got]...)
	}
	out := make([]byte, need)
	copy(out, c.rxBuf[:need])
	c.rxBuf = c.rxBuf[need:]
	return out, nil
}

func (c *EPMClient) roundtrip(msgType uint16, payload []byte) (uint16, []byte, error) {
	reqID := c.reqSeq
	c.reqSeq++
	pkt := epmEncodeFrame(msgType, reqID, payload)
	if err := c.writeAll(pkt); err != nil {
		return 0, nil, err
	}
	hdr, err := c.readExact(epmHeaderSize)
	if err != nil {
		return 0, nil, err
	}
	rt, rid, plen, pcrc, err := epmParseHeader(hdr)
	if err != nil {
		return 0, nil, err
	}
	if rid != reqID {
		return 0, nil, fmt.Errorf("reqID 不匹配: got %d want %d", rid, reqID)
	}
	var body []byte
	if plen > 0 {
		body, err = c.readExact(int(plen))
		if err != nil {
			return 0, nil, err
		}
		if crc32.ChecksumIEEE(body) != pcrc {
			return 0, nil, fmt.Errorf("EPM 响应 CRC32 校验失败")
		}
	}
	if rt == epmMsgError {
		kv, _ := epmDecodeKV(body)
		msg := kv["message"]
		if msg == "" {
			msg = "device error"
		}
		return rt, body, fmt.Errorf("设备返回错误: %s", msg)
	}
	return rt, body, nil
}

type EPMDeviceInfo struct {
	Connected          bool
	Model              string
	Kernel             string
	Platform           string
	Arch               string
	SDMounted          bool
	NANDTotalBytes     uint64
	NANDFreeBytes      uint64
	SDTotalBytes       uint64
	SDFreeBytes        uint64
	InstalledFlash     map[string]bool
	InstalledSD        map[string]bool
	InstalledFlashMeta map[string]AppPkgManifest
	InstalledSDMeta    map[string]AppPkgManifest
	InstalledOpsFlash  map[string]bool
	InstalledOpsSD     map[string]bool
	OTAStatus          OTAStatusInfo
}

func (c *EPMClient) Hello() error {
	_, _, err := c.roundtrip(epmMsgHello, nil)
	return err
}

func (c *EPMClient) DevInfo() (*EPMDeviceInfo, error) {
	_, body, err := c.roundtrip(epmMsgDevInfo, nil)
	if err != nil {
		return nil, err
	}
	kv, err := epmDecodeKV(body)
	if err != nil {
		return nil, err
	}
	info := &EPMDeviceInfo{
		Connected:          true,
		Model:              kv["model"],
		Kernel:             kv["kernel"],
		Platform:           kv["platform"],
		Arch:               kv["arch"],
		SDMounted:          kv["sd_mounted"] == "1",
		InstalledFlash:     map[string]bool{},
		InstalledSD:        map[string]bool{},
		InstalledFlashMeta: map[string]AppPkgManifest{},
		InstalledSDMeta:    map[string]AppPkgManifest{},
		InstalledOpsFlash:  map[string]bool{},
		InstalledOpsSD:     map[string]bool{},
	}
	info.NANDTotalBytes, _ = strconv.ParseUint(kv["nand_total_bytes"], 10, 64)
	info.NANDFreeBytes, _ = strconv.ParseUint(kv["nand_free_bytes"], 10, 64)
	info.SDTotalBytes, _ = strconv.ParseUint(kv["sd_total_bytes"], 10, 64)
	info.SDFreeBytes, _ = strconv.ParseUint(kv["sd_free_bytes"], 10, 64)
	return info, nil
}

func (c *EPMClient) ListDirs(path string) ([]string, error) {
	_, body, err := c.roundtrip(epmMsgFileList, epmEncodeKV([]epmKV{{Key: "path", Val: path}}))
	if err != nil {
		return nil, err
	}
	kv, err := epmDecodeKV(body)
	if err != nil {
		return nil, err
	}
	raw := strings.TrimSpace(kv["dirs"])
	if raw == "" {
		return nil, nil
	}
	var dirs []string
	for _, line := range strings.Split(raw, "\n") {
		s := strings.TrimSpace(line)
		if s != "" {
			dirs = append(dirs, s)
		}
	}
	return dirs, nil
}

func (c *EPMClient) Mkdir(path string) error {
	_, _, err := c.roundtrip(epmMsgFileMkdir, epmEncodeKV([]epmKV{
		{Key: "path", Val: path},
		{Key: "parents", Val: "1"},
	}))
	return err
}

func (c *EPMClient) DeletePath(path string) error {
	_, _, err := c.roundtrip(epmMsgFileDelete, epmEncodeKV([]epmKV{
		{Key: "path", Val: path},
	}))
	return err
}

func (c *EPMClient) GetFile(relPath string) ([]byte, error) {
	_, body, err := c.roundtrip(epmMsgFileGet, epmEncodeKV([]epmKV{
		{Key: "path", Val: relPath},
	}))
	if err != nil {
		return nil, err
	}
	return body, nil
}

func (c *EPMClient) PutFile(relPath string, data []byte) error {
	return c.PutFileProgress(relPath, data, nil)
}

func (c *EPMClient) PutFileProgress(relPath string, data []byte, onChunk func(done, total int)) error {
	tid := c.reqSeq
	_, _, err := c.roundtrip(epmMsgFilePutBegin, epmEncodeKV([]epmKV{
		{Key: "path", Val: relPath},
		{Key: "perm", Val: "0644"},
	}))
	if err != nil {
		return err
	}

	const chunkSz = 16384
	total := len(data)
	for off := 0; off < total; off += chunkSz {
		end := off + chunkSz
		if end > total {
			end = total
		}
		payload := make([]byte, 4+(end-off))
		binary.LittleEndian.PutUint32(payload[0:4], tid)
		copy(payload[4:], data[off:end])
		if _, _, err := c.roundtrip(epmMsgFilePutChunk, payload); err != nil {
			return err
		}
		if onChunk != nil {
			onChunk(end, total)
		}
	}

	var endBuf [4]byte
	binary.LittleEndian.PutUint32(endBuf[0:4], tid)
	_, _, err = c.roundtrip(epmMsgFilePutEnd, endBuf[:])
	return err
}

// epmParseCommandResult parses an EPM_MSG_COMMAND_RESULT payload:
// [0:4]=exit_code, [4]=timed_out, [5:8]=reserved, [8:12]=duration_ms,
// [12:16]=stdout_len, [16:20]=stderr_len, [20:20+stdout_len]=stdout.
func epmParseCommandResult(body []byte) string {
	const hdrLen = 20
	if len(body) < hdrLen {
		return ""
	}
	outLen := binary.LittleEndian.Uint32(body[12:16])
	if uint64(outLen) > uint64(len(body)-hdrLen) {
		return ""
	}
	return string(body[hdrLen : hdrLen+int(outLen)])
}

func (c *EPMClient) ExecCommand(cmd string) (string, error) {
	return c.ExecCommandTimeout(cmd, 10000)
}

func (c *EPMClient) ExecCommandTimeout(cmd string, timeoutMs uint32) (string, error) {
	if timeoutMs < 1000 {
		timeoutMs = 10000
	}
	// Extend WinUSB pipe read timeout when running long commands like `ota flash`
	if timeoutMs > 20000 {
		ms := timeoutMs + 5000
		_, _, _ = procWinUsbSetPipePolicy.Call(c.usbHandle, epmPipeIn, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&ms)))
		defer func() {
			defMs := uint32(20000)
			_, _, _ = procWinUsbSetPipePolicy.Call(c.usbHandle, epmPipeIn, pipeTransferTimeout, 4, uintptr(unsafe.Pointer(&defMs)))
		}()
	}
	payload := make([]byte, 16+len(cmd))
	binary.LittleEndian.PutUint32(payload[0:4], timeoutMs) // timeout_ms
	binary.LittleEndian.PutUint32(payload[4:8], 8192)      // max_stdout
	binary.LittleEndian.PutUint32(payload[8:12], 0)
	binary.LittleEndian.PutUint32(payload[12:16], uint32(len(cmd)))
	copy(payload[16:], cmd)
	_, body, err := c.roundtrip(epmMsgCommandExec, payload)
	if err != nil {
		return "", err
	}
	return epmParseCommandResult(body), nil
}

// ---------- App Store Catalog & Hot-Install Manager ----------
// AppPkgManifest is defined in cross-platform ota_parse.go so Linux CI tests can run.

type AppCatalogEntry struct {
	Manifest         AppPkgManifest
	ManifestJSON     []byte
	IconPNG          []byte
	EpappBin         []byte
	Selected         bool
	Source           string // "builtin" | "local" | "cloud_cached" | "cloud"
	Cached           bool
	CloudVersion     string
	CloudUpdateAvail bool
	CloudSHA256      string
	CloudSize        int
}

func loadAppFromDir(dir, fallbackSlug, source string, defaultSelected bool) (AppCatalogEntry, bool) {
	mBytes, err1 := os.ReadFile(filepath.Join(dir, "manifest.json"))
	bBytes, err3 := os.ReadFile(filepath.Join(dir, "app.epapp"))
	if err1 != nil || err3 != nil || len(bBytes) == 0 {
		return AppCatalogEntry{}, false
	}
	iBytes, _ := os.ReadFile(filepath.Join(dir, "icon.png"))
	var man AppPkgManifest
	if json.Unmarshal(mBytes, &man) != nil {
		return AppCatalogEntry{}, false
	}
	if man.Slug == "" {
		man.Slug = fallbackSlug
	}
	man.Size = len(bBytes)
	return AppCatalogEntry{
		Manifest:     man,
		ManifestJSON: mBytes,
		IconPNG:      iBytes,
		EpappBin:     bBytes,
		Selected:     defaultSelected,
		Source:       source,
		Cached:       true,
	}, true
}

func sortAppCatalog(bySlug map[string]AppCatalogEntry) []AppCatalogEntry {
	// Deterministic friendly order: official built-ins first, then third-party alphabetically
	order := map[string]int{
		"bilibili":     1,
		"usb_cast":     2,
		"pc_monitor":   3,
		"bambu_panel":  4,
		"video_player": 5,
		"image_viewer": 6,
		"ebook_reader": 7,
	}
	list := make([]AppCatalogEntry, 0, len(bySlug))
	for _, e := range bySlug {
		list = append(list, e)
	}
	sort.Slice(list, func(i, j int) bool {
		oi, okI := order[list[i].Manifest.Slug]
		oj, okJ := order[list[j].Manifest.Slug]
		if okI && okJ {
			return oi < oj
		}
		if okI != okJ {
			return okI
		}
		return list[i].Manifest.Slug < list[j].Manifest.Slug
	})
	return list
}

func LoadAppCatalog() []AppCatalogEntry {
	return loadAppCatalogWithCache(DefaultStoreAppsCacheDir())
}

func loadAppCatalogWithCache(cloudCacheRoot string) []AppCatalogEntry {
	bySlug := map[string]AppCatalogEntry{}

	// 1. Load embedded official optional .epapp packages
	entries, err := fs.ReadDir(embeddedAppsFS, "bundled_apps")
	if err == nil {
		for _, de := range entries {
			if !de.IsDir() {
				continue
			}
			slug := de.Name()
			mBytes, err1 := embeddedAppsFS.ReadFile("bundled_apps/" + slug + "/manifest.json")
			iBytes, err2 := embeddedAppsFS.ReadFile("bundled_apps/" + slug + "/icon.png")
			bBytes, err3 := embeddedAppsFS.ReadFile("bundled_apps/" + slug + "/app.epapp")
			if err1 != nil || err2 != nil || err3 != nil {
				continue
			}
			var man AppPkgManifest
			if json.Unmarshal(mBytes, &man) != nil {
				continue
			}
			if man.Slug == "" {
				man.Slug = slug
			}
			man.Size = len(bBytes)
			bySlug[man.Slug] = AppCatalogEntry{
				Manifest:     man,
				ManifestJSON: mBytes,
				IconPNG:      iBytes,
				EpappBin:     bBytes,
				Selected:     man.Slug == "bilibili" || man.Slug == "usb_cast" || man.Slug == "pc_monitor" || man.Slug == "bambu_panel",
				Source:       "builtin",
				Cached:       true,
			}
		}
	}

	// 2. Load cached cloud apps from %LocalAppData%/ArkEPassToolbox/store_apps/<slug>/
	if cloudCacheRoot != "" {
		if cEntries, err := os.ReadDir(cloudCacheRoot); err == nil {
			for _, de := range cEntries {
				if !de.IsDir() {
					continue
				}
				dir := filepath.Join(cloudCacheRoot, de.Name())
				if entry, ok := loadAppFromDir(dir, de.Name(), "cloud_cached", false); ok {
					// If builtin already exists, only override if cached cloud version is strictly newer
					if existing, exists := bySlug[entry.Manifest.Slug]; !exists || IsNewerVersion(existing.Manifest.Version, entry.Manifest.Version) {
						if exists {
							entry.Selected = existing.Selected
						}
						bySlug[entry.Manifest.Slug] = entry
					}
				}
			}
		}
	}

	// 3. Also load/override any custom external apps/<slug>/ next to ArkEPass-Flasher.exe
	extRoot := filepath.Join(exeDir(), "apps")
	if extEntries, err := os.ReadDir(extRoot); err == nil {
		for _, de := range extEntries {
			if !de.IsDir() {
				continue
			}
			dir := filepath.Join(extRoot, de.Name())
			if entry, ok := loadAppFromDir(dir, de.Name(), "local", true); ok {
				bySlug[entry.Manifest.Slug] = entry
			}
		}
	}

	return sortAppCatalog(bySlug)
}

type AppStoreService struct {
	mu                 sync.Mutex
	ioMu               sync.Mutex
	catalog            []AppCatalogEntry
	cloudCacheRoot     string
	cloudIndex         *CloudAppIndex
	cloudAppDownloader func(slug string) (string, error)
	devInfo            EPMDeviceInfo
	toSD               bool
	busy               bool
	status             string
}

func NewAppStoreService() *AppStoreService {
	cacheRoot := DefaultStoreAppsCacheDir()
	return &AppStoreService{
		catalog:        loadAppCatalogWithCache(cacheRoot),
		cloudCacheRoot: cacheRoot,
		status:         "请将通行证切到「ePass 设备管理 (WebUSB)」模式，自动按 epm.iccmc.cc 协议识别",
	}
}

func (s *AppStoreService) SetCloudAppDownloader(cacheRoot string, fn func(slug string) (string, error)) {
	s.mu.Lock()
	if cacheRoot != "" {
		s.cloudCacheRoot = cacheRoot
	}
	s.cloudAppDownloader = fn
	s.mu.Unlock()
	s.rebuildCatalogLocked(nil, false)
}

// MergeCloudApps merges store-apps/index.json entries into the live catalog while preserving user selections.
func (s *AppStoreService) MergeCloudApps(idx *CloudAppIndex) {
	s.rebuildCatalogLocked(idx, true)
}

func (s *AppStoreService) ReloadCatalog() {
	s.rebuildCatalogLocked(nil, false)
}

func (s *AppStoreService) rebuildCatalogLocked(newIdx *CloudAppIndex, updateIdx bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if updateIdx {
		s.cloudIndex = newIdx
	}
	selBySlug := map[string]bool{}
	for _, e := range s.catalog {
		selBySlug[e.Manifest.Slug] = e.Selected
	}
	base := loadAppCatalogWithCache(s.cloudCacheRoot)
	bySlug := make(map[string]AppCatalogEntry, len(base))
	for _, e := range base {
		if prevSel, ok := selBySlug[e.Manifest.Slug]; ok {
			e.Selected = prevSel
		}
		bySlug[e.Manifest.Slug] = e
	}
	if s.cloudIndex != nil {
		for _, ca := range s.cloudIndex.Apps {
			if ca.Slug == "" {
				continue
			}
			if existing, ok := bySlug[ca.Slug]; ok {
				existing.CloudVersion = ca.Version
				existing.CloudSHA256 = ca.SHA256
				existing.CloudSize = ca.Size
				if existing.Manifest.Author == "" {
					existing.Manifest.Author = ca.Author
				}
				if existing.Manifest.Category == "" {
					existing.Manifest.Category = ca.Category
				}
				if IsNewerVersion(existing.Manifest.Version, ca.Version) ||
					(ca.CRC32 != "" && existing.Manifest.CRC32 != "" && !strings.EqualFold(existing.Manifest.CRC32, ca.CRC32) && existing.Source == "cloud_cached") {
					existing.CloudUpdateAvail = true
				}
				bySlug[ca.Slug] = existing
			} else {
				man := AppPkgManifest{
					Slug:        ca.Slug,
					Name:        ca.Name,
					Desc:        ca.Desc,
					Version:     ca.Version,
					Author:      ca.Author,
					Category:    ca.Category,
					Entry:       ca.Entry,
					NeedsFile:   ca.NeedsFile,
					Exts:        ca.Exts,
					DefaultFile: ca.DefaultFile,
					Size:        ca.Size,
					CRC32:       ca.CRC32,
				}
				bySlug[ca.Slug] = AppCatalogEntry{
					Manifest:     man,
					Selected:     selBySlug[ca.Slug],
					Source:       "cloud",
					Cached:       false,
					CloudVersion: ca.Version,
					CloudSHA256:  ca.SHA256,
					CloudSize:    ca.Size,
				}
			}
		}
	}
	s.catalog = sortAppCatalog(bySlug)
}

func (s *AppStoreService) Snapshot() (catalog []AppCatalogEntry, dev EPMDeviceInfo, toSD, busy bool, status string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	cp := make([]AppCatalogEntry, len(s.catalog))
	copy(cp, s.catalog)
	d := s.devInfo
	d.InstalledFlash = map[string]bool{}
	for k, v := range s.devInfo.InstalledFlash {
		d.InstalledFlash[k] = v
	}
	d.InstalledSD = map[string]bool{}
	for k, v := range s.devInfo.InstalledSD {
		d.InstalledSD[k] = v
	}
	d.InstalledFlashMeta = map[string]AppPkgManifest{}
	for k, v := range s.devInfo.InstalledFlashMeta {
		d.InstalledFlashMeta[k] = v
	}
	d.InstalledSDMeta = map[string]AppPkgManifest{}
	for k, v := range s.devInfo.InstalledSDMeta {
		d.InstalledSDMeta[k] = v
	}
	d.InstalledOpsFlash = map[string]bool{}
	for k, v := range s.devInfo.InstalledOpsFlash {
		d.InstalledOpsFlash[k] = v
	}
	d.InstalledOpsSD = map[string]bool{}
	for k, v := range s.devInfo.InstalledOpsSD {
		d.InstalledOpsSD[k] = v
	}
	return cp, d, s.toSD, s.busy, s.status
}

func (s *AppStoreService) ToggleSelect(idx int) {
	s.mu.Lock()
	if idx >= 0 && idx < len(s.catalog) {
		s.catalog[idx].Selected = !s.catalog[idx].Selected
	}
	s.mu.Unlock()
}

func (s *AppStoreService) SelectAll(sel bool) {
	s.mu.Lock()
	for i := range s.catalog {
		s.catalog[i].Selected = sel
	}
	s.mu.Unlock()
}

func (s *AppStoreService) SetTargetSD(toSD bool) {
	s.mu.Lock()
	s.toSD = toSD
	s.mu.Unlock()
}

func (s *AppStoreService) Probe() (*EPMDeviceInfo, error) {
	s.ioMu.Lock()
	defer s.ioMu.Unlock()
	c, err := OpenEPMClient()
	if err != nil {
		s.mu.Lock()
		s.devInfo = EPMDeviceInfo{}
		s.status = "未检测到 ePass WebUSB 设备（请在通行证「设置 → USB」切至 ePass 设备管理）"
		s.mu.Unlock()
		return nil, err
	}
	defer c.Close()

	if err := c.Hello(); err != nil {
		return nil, err
	}
	info, err := c.DevInfo()
	if err != nil {
		return nil, err
	}
	if dirs, err := c.ListDirs("apps"); err == nil {
		for _, d := range dirs {
			info.InstalledFlash[d] = true
			if mb, err := c.GetFile("apps/" + d + "/manifest.json"); err == nil && len(mb) > 0 {
				var man AppPkgManifest
				if json.Unmarshal(mb, &man) == nil {
					info.InstalledFlashMeta[d] = man
				}
			}
		}
	}
	if info.SDMounted {
		if dirs, err := c.ListDirs("sd/apps"); err == nil {
			for _, d := range dirs {
				info.InstalledSD[d] = true
				if mb, err := c.GetFile("sd/apps/" + d + "/manifest.json"); err == nil && len(mb) > 0 {
					var man AppPkgManifest
					if json.Unmarshal(mb, &man) == nil {
						info.InstalledSDMeta[d] = man
					}
				}
			}
		}
	}
	if dirs, err := c.ListDirs("assets"); err == nil {
		for _, d := range dirs {
			info.InstalledOpsFlash[d] = true
		}
	}
	if info.SDMounted {
		if dirs, err := c.ListDirs("sd/assets"); err == nil {
			for _, d := range dirs {
				info.InstalledOpsSD[d] = true
			}
		}
	}
	if otaRaw, err := c.ExecCommandTimeout("ota status", 4000); err == nil {
		info.OTAStatus = ParseOTAStatusOutput(otaRaw)
	}

	s.mu.Lock()
	s.devInfo = *info
	s.status = fmt.Sprintf("已识别 %s · %s（与 epm.iccmc.cc 同协议，可热装/热卸 .epapp）", info.Model, info.Kernel)
	s.mu.Unlock()
	return info, nil
}

func (s *AppStoreService) InstallSelected(onProgress func(int, string, string), onDone func()) {
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		return
	}
	var todo []AppCatalogEntry
	for _, e := range s.catalog {
		if e.Selected {
			todo = append(todo, e)
		}
	}
	toSD := s.toSD
	s.busy = true
	s.mu.Unlock()

	go func() {
		defer func() {
			s.mu.Lock()
			s.busy = false
			s.mu.Unlock()
			_, _ = s.Probe()
			if onDone != nil {
				onDone()
			}
		}()

		if len(todo) == 0 {
			if onProgress != nil {
				onProgress(0, "请先勾选至少一个要安装的应用", "[应用商店] 未勾选任何应用。")
			}
			return
		}
		// Ensure any selected cloud-only or cloud-updated app is downloaded to local cache first
		s.mu.Lock()
		dlFn := s.cloudAppDownloader
		s.mu.Unlock()
		for i := range todo {
			if (len(todo[i].EpappBin) == 0 || todo[i].CloudUpdateAvail) && dlFn != nil {
				if onProgress != nil {
					onProgress(5, fmt.Sprintf("正在从云端下载 %s...", todo[i].Manifest.Name),
						fmt.Sprintf("[应用商店] 自动拉取云端应用 %s...", todo[i].Manifest.Slug))
				}
				dir, derr := dlFn(todo[i].Manifest.Slug)
				if derr != nil {
					if onProgress != nil {
						onProgress(0, "云端下载失败", "[应用商店] 下载 "+todo[i].Manifest.Slug+" 失败: "+derr.Error())
					}
					return
				}
				if loaded, ok := loadAppFromDir(dir, todo[i].Manifest.Slug, "cloud_cached", true); ok {
					todo[i] = loaded
					s.ReloadCatalog()
				}
			}
			if len(todo[i].EpappBin) == 0 {
				if onProgress != nil {
					onProgress(0, "缺少应用文件", "[应用商店] 应用 "+todo[i].Manifest.Slug+" 尚未下载到本地")
				}
				return
			}
		}

		c, err := OpenEPMClient()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用商店] "+err.Error())
			}
			return
		}
		defer c.Close()
		if err := c.Hello(); err != nil {
			if onProgress != nil {
				onProgress(0, "EPM 握手失败", "[应用商店] "+err.Error())
			}
			return
		}

		prefix := "apps"
		if toSD {
			prefix = "sd/apps"
		}
		_ = c.Mkdir(prefix)

		for idx, app := range todo {
			pctBase := (idx * 90) / len(todo)
			dir := prefix + "/" + app.Manifest.Slug
			if onProgress != nil {
				onProgress(pctBase+5, fmt.Sprintf("正在安装 %s (%d/%d)...", app.Manifest.Name, idx+1, len(todo)),
					fmt.Sprintf("[应用商店] 热安装 %s (%d KB) -> %s", app.Manifest.Name, len(app.EpappBin)/1024, dir))
			}
			if err := c.Mkdir(dir); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "创建目录失败", "[应用商店] mkdir "+dir+" 失败: "+err.Error())
				}
				return
			}
			if err := c.PutFile(dir+"/manifest.json", app.ManifestJSON); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "写入 manifest 失败", "[应用商店] "+err.Error())
				}
				return
			}
			if len(app.IconPNG) > 0 {
				if err := c.PutFile(dir+"/icon.png", app.IconPNG); err != nil {
					if onProgress != nil {
						onProgress(pctBase, "写入图标失败", "[应用商店] "+err.Error())
					}
					return
				}
			}
			if err := c.PutFile(dir+"/app.epapp", app.EpappBin); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "写入 .epapp 失败", "[应用商店] "+err.Error())
				}
				return
			}
		}

		out, err := c.ExecCommand("app reload")
		if err != nil {
			if onProgress != nil {
				onProgress(98, "已写入，热刷新提示", "[应用商店] app reload: "+err.Error())
			}
		} else if onProgress != nil {
			onProgress(100, fmt.Sprintf("已热安装 %d 个应用（无需重启，立即可用）", len(todo)),
				"[应用商店] 热刷新完成: "+strings.TrimSpace(out))
		}
	}()
}

func (s *AppStoreService) UninstallSelected(onProgress func(int, string, string), onDone func()) {
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		return
	}
	var todo []AppCatalogEntry
	for _, e := range s.catalog {
		if e.Selected {
			todo = append(todo, e)
		}
	}
	s.busy = true
	s.mu.Unlock()

	go func() {
		defer func() {
			s.mu.Lock()
			s.busy = false
			s.mu.Unlock()
			_, _ = s.Probe()
			if onDone != nil {
				onDone()
			}
		}()

		if len(todo) == 0 {
			if onProgress != nil {
				onProgress(0, "请先勾选要卸载的应用", "[应用商店] 未勾选任何应用。")
			}
			return
		}
		c, err := OpenEPMClient()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用商店] "+err.Error())
			}
			return
		}
		defer c.Close()
		_ = c.Hello()

		for idx, app := range todo {
			pct := ((idx + 1) * 90) / len(todo)
			_ = c.DeletePath("apps/" + app.Manifest.Slug)
			_ = c.DeletePath("sd/apps/" + app.Manifest.Slug)
			if onProgress != nil {
				onProgress(pct, fmt.Sprintf("已卸载 %s", app.Manifest.Name),
					fmt.Sprintf("[应用商店] 已移除 %s", app.Manifest.Slug))
			}
		}
		out, _ := c.ExecCommand("app reload")
		if onProgress != nil {
			onProgress(100, fmt.Sprintf("已卸载 %d 个应用并释放空间", len(todo)),
				"[应用商店] 热刷新完成: "+strings.TrimSpace(out))
		}
	}()
}

// UploadBambuConfig pushes a local bambulab.txt directly to 1:/assets/bambulab.txt
// over WinUSB EPM so users can configure LAN/Cloud Bambu printers without MTP.
func (s *AppStoreService) UploadBambuConfig(data []byte, onLog func(string)) error {
	s.ioMu.Lock()
	defer s.ioMu.Unlock()
	c, err := OpenEPMClient()
	if err != nil {
		return err
	}
	defer c.Close()
	_ = c.Hello()
	_ = c.Mkdir("assets")
	if err := c.PutFile("assets/bambulab.txt", data); err != nil {
		return err
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[拓竹配置] 已通过 WinUSB 写入 1:/assets/bambulab.txt (%d B)，打开「拓竹副屏」即刻生效。", len(data)))
	}
	return nil
}

// ReadBambuConfig tries to read bambulab.txt from the connected device over EPM.
func (s *AppStoreService) ReadBambuConfig() (ParsedBambuConfig, error) {
	s.ioMu.Lock()
	defer s.ioMu.Unlock()
	c, err := OpenEPMClient()
	if err != nil {
		return ParsedBambuConfig{}, err
	}
	defer c.Close()
	if err := c.Hello(); err != nil {
		return ParsedBambuConfig{}, err
	}
	candidates := []string{
		"assets/bambulab.txt",
		"bambulab.txt",
		"sd/assets/bambulab.txt",
		"sd/bambulab.txt",
	}
	for _, p := range candidates {
		if raw, err := c.GetFile(p); err == nil && len(raw) > 0 {
			return ParseBambuConfigText(raw, p), nil
		}
	}
	return ParsedBambuConfig{}, fmt.Errorf("设备上未找到 bambulab.txt 配置文件")
}

// UpdateOutdated installs only apps that are already installed on the target storage
// (Flash or SD) and have a newer version/CRC32/size in the toolbox catalog.
func (s *AppStoreService) UpdateOutdated(onProgress func(int, string, string), onDone func()) int {
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		return 0
	}
	toSD := s.toSD
	var todo []AppCatalogEntry
	for _, e := range s.catalog {
		var isInst bool
		var meta *AppPkgManifest
		if toSD {
			isInst = s.devInfo.InstalledSD[e.Manifest.Slug]
			if m, ok := s.devInfo.InstalledSDMeta[e.Manifest.Slug]; ok {
				mc := m
				meta = &mc
			}
		} else {
			isInst = s.devInfo.InstalledFlash[e.Manifest.Slug]
			if m, ok := s.devInfo.InstalledFlashMeta[e.Manifest.Slug]; ok {
				mc := m
				meta = &mc
			}
		}
		if st, _ := EvaluateAppUpdate(e.Manifest, meta, isInst); st == "update_available" {
			todo = append(todo, e)
		}
	}
	if len(todo) == 0 {
		s.mu.Unlock()
		return 0
	}
	s.busy = true
	s.mu.Unlock()

	go func() {
		defer func() {
			s.mu.Lock()
			s.busy = false
			s.mu.Unlock()
			_, _ = s.Probe()
			if onDone != nil {
				onDone()
			}
		}()

		c, err := OpenEPMClient()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用更新] "+err.Error())
			}
			return
		}
		defer c.Close()
		if err := c.Hello(); err != nil {
			if onProgress != nil {
				onProgress(0, "EPM 握手失败", "[应用更新] "+err.Error())
			}
			return
		}

		prefix := "apps"
		if toSD {
			prefix = "sd/apps"
		}
		_ = c.Mkdir(prefix)

		for idx, app := range todo {
			pctBase := (idx * 90) / len(todo)
			dir := prefix + "/" + app.Manifest.Slug
			if onProgress != nil {
				onProgress(pctBase+5, fmt.Sprintf("正在更新 %s → v%s (%d/%d)...", app.Manifest.Name, app.Manifest.Version, idx+1, len(todo)),
					fmt.Sprintf("[应用更新] 覆盖更新 %s (v%s, %d KB) -> %s", app.Manifest.Name, app.Manifest.Version, len(app.EpappBin)/1024, dir))
			}
			if err := c.Mkdir(dir); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "创建目录失败", "[应用更新] mkdir "+dir+" 失败: "+err.Error())
				}
				return
			}
			if err := c.PutFile(dir+"/manifest.json", app.ManifestJSON); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "写入 manifest 失败", "[应用更新] "+err.Error())
				}
				return
			}
			if len(app.IconPNG) > 0 {
				if err := c.PutFile(dir+"/icon.png", app.IconPNG); err != nil {
					if onProgress != nil {
						onProgress(pctBase, "写入图标失败", "[应用更新] "+err.Error())
					}
					return
				}
			}
			if err := c.PutFile(dir+"/app.epapp", app.EpappBin); err != nil {
				if onProgress != nil {
					onProgress(pctBase, "写入 .epapp 失败", "[应用更新] "+err.Error())
				}
				return
			}
		}

		out, err := c.ExecCommand("app reload")
		if err != nil {
			if onProgress != nil {
				onProgress(98, "已更新，热刷新提示", "[应用更新] app reload: "+err.Error())
			}
		} else if onProgress != nil {
			onProgress(100, fmt.Sprintf("已完成 %d 个应用增量更新（立即可用）", len(todo)),
				"[应用更新] 热刷新完成: "+strings.TrimSpace(out))
		}
	}()
	return len(todo)
}

// StartOTAUpgrade uploads an .epu firmware package to the device via WinUSB EPM
// (`update/epass-universal.epu`), triggers on-device A/B `ota flash` with readback CRC32,
// and optionally reboots into the newly flashed slot.
func (s *AppStoreService) StartOTAUpgrade(pkg *FirmwarePackage, autoReboot bool, onProgress func(int, string, string), onDone func(error)) {
	if pkg == nil || len(pkg.Raw) == 0 {
		if onDone != nil {
			onDone(fmt.Errorf("未加载有效的 .epu 固件包"))
		}
		return
	}
	go func() {
		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		report := func(pct int, stage, line string) {
			if onProgress != nil {
				onProgress(pct, stage, line)
			}
		}
		report(3, "正在通过 WinUSB EPM 连接设备...", "[OTA 升级] 建立 EPM 会话...")
		c, err := OpenEPMClient()
		if err != nil {
			report(0, "OTA 失败: "+err.Error(), "[OTA 升级] 连接 EPM 失败: "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}
		defer c.Close()

		if err := c.Hello(); err != nil {
			report(0, "EPM 握手失败", "[OTA 升级] "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}

		_ = c.Mkdir("update")
		remotePath := "update/epass-universal.epu"
		report(8, fmt.Sprintf("正在上传固件包 (%.2f MB) 到设备...", float64(len(pkg.Raw))/(1024*1024)),
			fmt.Sprintf("[OTA 升级] 上传 %s (%d B) -> %s", pkg.ReleaseTag, len(pkg.Raw), remotePath))

		lastPct := 8
		if err := c.PutFileProgress(remotePath, pkg.Raw, func(done, total int) {
			if total <= 0 {
				return
			}
			pct := 8 + (done*48)/total
			if pct >= lastPct+3 || done == total {
				lastPct = pct
				report(pct, fmt.Sprintf("正在上传 OTA 固件包... %.2f / %.2f MB",
					float64(done)/(1024*1024), float64(total)/(1024*1024)), "")
			}
		}); err != nil {
			report(0, "上传 OTA 固件包失败", "[OTA 升级] 上传失败: "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}

		report(60, "板端正在擦写非活动 A/B 槽并校验 CRC32（约 15~30 秒）...",
			"[OTA 升级] 上传完成，执行板端 `ota flash update/epass-universal.epu`...")
		out, err := c.ExecCommandTimeout("ota flash "+remotePath, 90000)
		if err != nil {
			report(0, "板端 OTA 写入失败", "[OTA 升级] 执行失败: "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}
		report(90, "板端写入返回结果，检查校验状态...", "[OTA 升级] 板端输出:\n"+strings.TrimSpace(out))
		if !strings.Contains(strings.ToUpper(out), "PASS") {
			err := fmt.Errorf("板端 OTA 校验未通过: %s", strings.TrimSpace(out))
			report(0, "OTA 写入失败", "[OTA 升级] "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}

		_ = c.DeletePath(remotePath)
		if autoReboot {
			report(96, "OTA 校验通过！正在重启进入新系统槽位...", "[OTA 升级] 校验通过，发送 reboot 试启动新槽位。")
			_, _ = c.ExecCommandTimeout("reboot", 3000)
			report(100, "OTA 升级完成！设备正在重启进入新版本（异常将自动回滚）", "[OTA 升级] 已重启设备。")
		} else {
			report(100, "OTA 写入并校验通过！重启设备即可进入新版本", "[OTA 升级] 写入完成，等待手动重启。")
		}
		if onDone != nil {
			onDone(nil)
		}
	}()
}

// InstallOperatorZip unpacks a validated operator pack.zip and pushes its contents to
// `assets/<opID>/` (or `sd/assets/<opID>/`) over WinUSB EPM, then invokes `prts reload`.
func (s *AppStoreService) InstallOperatorZip(opID, opName, zipPath string, toSD bool, onProgress func(int, string, string), onDone func(error)) error {
	opID = sanitizePathSegment(opID)
	if opID == "" || opID == "unknown" {
		return fmt.Errorf("无效的干员目录 ID")
	}
	if opName == "" {
		opName = opID
	}
	entries, err := ExtractOperatorPackFiles(zipPath)
	if err != nil {
		return err
	}

	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		return fmt.Errorf("当前有其他 EPM 传输任务正在执行，请稍候")
	}
	s.busy = true
	s.mu.Unlock()

	go func() {
		var finalErr error
		defer func() {
			s.mu.Lock()
			s.busy = false
			s.mu.Unlock()
			_, _ = s.Probe()
			if onDone != nil {
				onDone(finalErr)
			}
		}()

		report := func(pct int, stage, line string) {
			if onProgress != nil {
				onProgress(pct, stage, line)
			}
		}

		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		report(5, fmt.Sprintf("正在连接 EPM 设备推送干员「%s」...", opName),
			fmt.Sprintf("[干员推送] 准备推送 %s (%d 个文件, 目标=%s)", opName, len(entries), map[bool]string{true: "TF 卡", false: "板载 Flash"}[toSD]))

		c, err := OpenEPMClient()
		if err != nil {
			finalErr = err
			report(0, "连接 ePass WebUSB 失败", "[干员推送] "+err.Error())
			return
		}
		defer c.Close()
		if err := c.Hello(); err != nil {
			finalErr = err
			report(0, "EPM 握手失败", "[干员推送] "+err.Error())
			return
		}

		prefix := "assets"
		if toSD {
			prefix = "sd/assets"
		}
		opRoot := prefix + "/" + opID
		_ = c.Mkdir(prefix)
		if err := c.Mkdir(opRoot); err != nil {
			finalErr = err
			report(0, "创建干员目录失败", "[干员推送] mkdir "+opRoot+" 失败: "+err.Error())
			return
		}

		var totalBytes int64
		for _, e := range entries {
			totalBytes += int64(len(e.Data))
		}
		if totalBytes <= 0 {
			totalBytes = 1
		}

		madeDirs := map[string]bool{opRoot: true}
		var sentBase int64
		lastPct := 8

		for idx, e := range entries {
			remoteFile := opRoot + "/" + e.RelPath
			remoteDir := path.Dir(remoteFile)
			if !madeDirs[remoteDir] {
				if err := c.Mkdir(remoteDir); err != nil {
					finalErr = err
					report(lastPct, "创建子目录失败", "[干员推送] mkdir "+remoteDir+" 失败: "+err.Error())
					return
				}
				madeDirs[remoteDir] = true
			}
			report(lastPct, fmt.Sprintf("推送 %s (%d/%d): %s", opName, idx+1, len(entries), e.RelPath), "")
			if err := c.PutFileProgress(remoteFile, e.Data, func(done, _ int) {
				cur := sentBase + int64(done)
				pct := 8 + int((cur*84)/totalBytes)
				if pct > 92 {
					pct = 92
				}
				if pct >= lastPct+2 {
					lastPct = pct
					report(pct, fmt.Sprintf("推送 %s (%d/%d): %s · %.2f / %.2f MB",
						opName, idx+1, len(entries), e.RelPath,
						float64(cur)/(1024*1024), float64(totalBytes)/(1024*1024)), "")
				}
			}); err != nil {
				finalErr = err
				report(0, "写入干员素材失败", "[干员推送] 写入 "+remoteFile+" 失败: "+err.Error())
				return
			}
			sentBase += int64(len(e.Data))
		}

		report(95, "正在热刷新板端干员目录 (prts reload)...", "[干员推送] 文件传输完成，执行 prts reload...")
		out, rerr := c.ExecCommandTimeout("prts reload", 8000)
		if rerr != nil {
			report(99, fmt.Sprintf("已推送「%s」（刷新提示: %v）", opName, rerr),
				"[干员推送] prts reload 返回异常: "+rerr.Error())
		} else {
			report(100, fmt.Sprintf("干员「%s」已热安装到设备（无需重启，立即可切）", opName),
				"[干员推送] 热刷新完成: "+strings.TrimSpace(out))
		}
	}()
	return nil
}

// UninstallOperator deletes `assets/<opID>` and `sd/assets/<opID>` over EPM and triggers `prts reload`.
func (s *AppStoreService) UninstallOperator(opID, opName string, onProgress func(int, string, string), onDone func(error)) error {
	opID = sanitizePathSegment(opID)
	if opID == "" || opID == "unknown" {
		return fmt.Errorf("无效的干员目录 ID")
	}
	if opName == "" {
		opName = opID
	}
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		return fmt.Errorf("当前有其他 EPM 传输任务正在执行，请稍候")
	}
	s.busy = true
	s.mu.Unlock()

	go func() {
		var finalErr error
		defer func() {
			s.mu.Lock()
			s.busy = false
			s.mu.Unlock()
			_, _ = s.Probe()
			if onDone != nil {
				onDone(finalErr)
			}
		}()
		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		c, err := OpenEPMClient()
		if err != nil {
			finalErr = err
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[干员卸载] "+err.Error())
			}
			return
		}
		defer c.Close()
		_ = c.Hello()

		_ = c.DeletePath("assets/" + opID)
		_ = c.DeletePath("sd/assets/" + opID)
		out, _ := c.ExecCommandTimeout("prts reload", 8000)
		if onProgress != nil {
			onProgress(100, fmt.Sprintf("已从设备卸载干员「%s」", opName),
				fmt.Sprintf("[干员卸载] 已移除 %s，prts reload: %s", opID, strings.TrimSpace(out)))
		}
	}()
	return nil
}
