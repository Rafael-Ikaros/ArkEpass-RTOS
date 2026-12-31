package core

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
)

// Cross-platform Pure-Go Zero-CGO ePass Device Manager (epm.iccmc.cc) Protocol Client.
// Speaks the exact ArkEPass WebUSB/EPASS Bulk protocol (VID=0x1D6B, PID=0x0203,
// Bulk OUT 0x02 / IN 0x81) over a pluggable EPMTransport (WinUSB on Windows,
// Android UsbDeviceConnection via gomobile bridge on Android, or mock in tests).

const (
	epmMagic            = 0x45504153 // "EPAS" LE ("SAPE" on wire)
	epmVersion          = 1
	epmHeaderSize       = 24
	epmDefaultTimeoutMs   = 20000
	epmDeleteTimeoutMs    = 60000
	epmScreenTimeoutMs    = 3000
	epmMaxStaleFrames     = 8
	epmScreenFrameHdrSize = 12
	epmScreenFmtRGB565LE  = 1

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
	epmMsgScreenFrame  = 31

	epmPipeOut = 0x02
	epmPipeIn  = 0x81
)

// EPMTransport abstracts the raw USB Bulk OUT/IN byte stream used by EPMClient.
type EPMTransport interface {
	Write(p []byte) (int, error)
	Read(p []byte) (int, error)
	SetReadTimeout(timeoutMs uint32) error
	Close() error
}

// EPMDeviceEntry describes one physically attached ArkEPass EPM USB device.
type EPMDeviceEntry struct {
	ID     string `json:"id"`
	Serial string `json:"serial"`
	Path   string `json:"path"`
	Label  string `json:"label"`
	Model  string `json:"model,omitempty"`
	Active bool   `json:"active"`
}

// EPMDeviceEnumerator returns all currently attached EPM-capable devices.
type EPMDeviceEnumerator func() []EPMDeviceEntry

// EPMDeviceSelector switches the active EPM target device in the platform transport.
type EPMDeviceSelector func(deviceID string) error

// EPMTransportOpener opens a fresh EPMTransport session to a connected ArkEPass device.
type EPMTransportOpener func() (EPMTransport, error)

var (
	epmTransportMu      sync.RWMutex
	epmTransportOpener  EPMTransportOpener
	epmDeviceEnumerator EPMDeviceEnumerator
	epmDeviceSelector   EPMDeviceSelector
	epmSelectedDeviceID string
	epmLastOpenedEntry  EPMDeviceEntry
	epmHasLastOpened    bool
	epmOpenerGen        atomic.Uint64
)

// SetEPMTransportOpener overrides the platform default EPM transport opener.
// Passing nil restores the platform default (WinUSB on Windows).
func SetEPMTransportOpener(fn EPMTransportOpener) {
	epmTransportMu.Lock()
	epmTransportOpener = fn
	epmLastOpenedEntry = EPMDeviceEntry{}
	epmHasLastOpened = false
	epmTransportMu.Unlock()
	epmOpenerGen.Add(1)
}

// hasCustomEPMTransportOpener reports whether a non-default opener (test mock or Android bridge) is registered.
func hasCustomEPMTransportOpener() bool {
	epmTransportMu.RLock()
	custom := epmTransportOpener != nil
	epmTransportMu.RUnlock()
	return custom
}

// SetEPMDeviceEnumerator overrides the platform default EPM device enumerator.
func SetEPMDeviceEnumerator(fn EPMDeviceEnumerator) {
	epmTransportMu.Lock()
	epmDeviceEnumerator = fn
	epmTransportMu.Unlock()
}

// SetEPMDeviceSelector registers a platform hook invoked when the user selects a specific EPM device.
func SetEPMDeviceSelector(fn EPMDeviceSelector) {
	epmTransportMu.Lock()
	epmDeviceSelector = fn
	epmTransportMu.Unlock()
}

// ExtractEPMSerialFromPath extracts and normalizes the USB serial number from a
// Windows SetupAPI device interface path such as:
//   \\?\usb#vid_1d6b&pid_0203#ep-0203-44dc0dd1#{0d8e9a49-5db7-4d38-88a0-5a8c5a9a6401}
// Returns "" for legacy Windows port-generated instance IDs containing '&'.
func ExtractEPMSerialFromPath(devPath string) string {
	parts := strings.Split(strings.TrimSpace(devPath), "#")
	if len(parts) < 3 {
		return ""
	}
	inst := strings.TrimSpace(parts[2])
	if inst == "" || strings.Contains(inst, "&") {
		return ""
	}
	return strings.ToUpper(inst)
}

// BuildEPMDeviceEntriesFromPaths converts raw SetupAPI device paths into
// deduplicated, deterministically sorted EPMDeviceEntry items with normalized serials.
func BuildEPMDeviceEntriesFromPaths(paths []string) []EPMDeviceEntry {
	if len(paths) == 0 {
		return nil
	}
	seenPath := make(map[string]struct{}, len(paths))
	rawEntries := make([]EPMDeviceEntry, 0, len(paths))
	serialCounts := make(map[string]int, len(paths))
	for _, p := range paths {
		p = strings.TrimSpace(p)
		if p == "" {
			continue
		}
		lp := strings.ToLower(p)
		if _, dup := seenPath[lp]; dup {
			continue
		}
		seenPath[lp] = struct{}{}
		serial := ExtractEPMSerialFromPath(p)
		if serial != "" {
			serialCounts[serial]++
		}
		label := serial
		if label == "" {
			parts := strings.Split(p, "#")
			if len(parts) >= 3 && strings.TrimSpace(parts[2]) != "" {
				label = "USB-" + strings.ToUpper(strings.TrimSpace(parts[2]))
			} else {
				label = "ArkEPass USB"
			}
		}
		id := serial
		if id == "" {
			id = lp
		}
		rawEntries = append(rawEntries, EPMDeviceEntry{
			ID:     id,
			Serial: serial,
			Path:   p,
			Label:  label,
		})
	}
	// If two interfaces share the same serial string, disambiguate ID using the lowercase path.
	for i := range rawEntries {
		if rawEntries[i].Serial != "" && serialCounts[rawEntries[i].Serial] > 1 {
			rawEntries[i].ID = strings.ToLower(rawEntries[i].Path)
		}
	}
	sort.Slice(rawEntries, func(i, j int) bool {
		if rawEntries[i].Label != rawEntries[j].Label {
			return rawEntries[i].Label < rawEntries[j].Label
		}
		return strings.ToLower(rawEntries[i].Path) < strings.ToLower(rawEntries[j].Path)
	})
	return rawEntries
}

func epmEntryMatchesSelection(e EPMDeviceEntry, selectedID string) bool {
	sel := strings.TrimSpace(selectedID)
	if sel == "" {
		return false
	}
	return strings.EqualFold(e.ID, sel) ||
		(e.Serial != "" && strings.EqualFold(e.Serial, sel)) ||
		(e.Path != "" && strings.EqualFold(e.Path, sel))
}

// ResolveSelectedEPMDevice picks the matching entry for selectedID, falling back
// to entries[0] if selectedID is empty or the previously selected device was unplugged.
func ResolveSelectedEPMDevice(entries []EPMDeviceEntry, selectedID string) (EPMDeviceEntry, bool) {
	if len(entries) == 0 {
		return EPMDeviceEntry{}, false
	}
	if strings.TrimSpace(selectedID) != "" {
		for _, e := range entries {
			if epmEntryMatchesSelection(e, selectedID) {
				return e, true
			}
		}
	}
	return entries[0], true
}

// OrderEPMDeviceEntries places the selected device first (if present), followed by
// remaining entries as fallback candidates.
func OrderEPMDeviceEntries(entries []EPMDeviceEntry, selectedID string) []EPMDeviceEntry {
	if len(entries) <= 1 || strings.TrimSpace(selectedID) == "" {
		out := make([]EPMDeviceEntry, len(entries))
		copy(out, entries)
		return out
	}
	out := make([]EPMDeviceEntry, 0, len(entries))
	for _, e := range entries {
		if epmEntryMatchesSelection(e, selectedID) {
			out = append(out, e)
		}
	}
	for _, e := range entries {
		if !epmEntryMatchesSelection(e, selectedID) {
			out = append(out, e)
		}
	}
	return out
}

// GetSelectedEPMDeviceID returns the currently selected EPM device identifier (or "" for auto).
func GetSelectedEPMDeviceID() string {
	epmTransportMu.RLock()
	defer epmTransportMu.RUnlock()
	return epmSelectedDeviceID
}

// SetSelectedEPMDeviceID selects a target EPM device by ID, serial, or interface path.
// Passing "" restores automatic selection of the first available device.
func SetSelectedEPMDeviceID(deviceID string) error {
	id := strings.TrimSpace(deviceID)
	epmTransportMu.Lock()
	epmSelectedDeviceID = id
	epmLastOpenedEntry = EPMDeviceEntry{}
	epmHasLastOpened = false
	selFn := epmDeviceSelector
	epmTransportMu.Unlock()
	epmOpenerGen.Add(1)
	if selFn != nil {
		return selFn(id)
	}
	return nil
}

func setLastOpenedEPMDevice(entry EPMDeviceEntry) {
	epmTransportMu.Lock()
	epmLastOpenedEntry = entry
	epmHasLastOpened = entry.ID != "" || entry.Path != "" || entry.Serial != ""
	if epmHasLastOpened && epmSelectedDeviceID != "" && !epmEntryMatchesSelection(entry, epmSelectedDeviceID) {
		// Selected device was unplugged and we fell back to another attached device.
		epmSelectedDeviceID = entry.ID
	}
	epmTransportMu.Unlock()
}

func getLastOpenedEPMDevice() (EPMDeviceEntry, bool) {
	epmTransportMu.RLock()
	defer epmTransportMu.RUnlock()
	return epmLastOpenedEntry, epmHasLastOpened
}

// ListEPMDevices enumerates all currently attached ArkEPass EPM devices and marks the active entry.
func ListEPMDevices() []EPMDeviceEntry {
	epmTransportMu.RLock()
	enumFn := epmDeviceEnumerator
	selID := epmSelectedDeviceID
	lastOpened := epmLastOpenedEntry
	hasLast := epmHasLastOpened
	epmTransportMu.RUnlock()

	var entries []EPMDeviceEntry
	if enumFn != nil {
		entries = enumFn()
	} else {
		entries = defaultListEPMDevices()
	}
	if len(entries) == 0 {
		return nil
	}
	out := make([]EPMDeviceEntry, len(entries))
	copy(out, entries)
	activeKey := selID
	if activeKey == "" && hasLast {
		activeKey = lastOpened.ID
	}
	resolved, ok := ResolveSelectedEPMDevice(out, activeKey)
	for i := range out {
		if ok && epmEntryMatchesSelection(out[i], resolved.ID) {
			out[i].Active = true
		} else {
			out[i].Active = false
		}
	}
	return out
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

// ---------- EPM Protocol Client ----------

type EPMClient struct {
	tr     EPMTransport
	reqSeq uint32
	rxBuf  []byte
}

// NewEPMClient wraps an existing EPMTransport with an EPM protocol client.
func NewEPMClient(tr EPMTransport) *EPMClient {
	return &EPMClient{
		tr:     tr,
		reqSeq: 1,
	}
}

// OpenEPMClient opens an EPM session using the registered opener or platform default.
func OpenEPMClient() (*EPMClient, error) {
	epmTransportMu.RLock()
	opener := epmTransportOpener
	epmTransportMu.RUnlock()
	if opener == nil {
		opener = defaultOpenEPMTransport
	}
	tr, err := opener()
	if err != nil {
		return nil, err
	}
	return NewEPMClient(tr), nil
}

func (c *EPMClient) Close() {
	if c.tr != nil {
		_ = c.tr.Close()
		c.tr = nil
	}
}

func (c *EPMClient) writeAll(data []byte) error {
	if c.tr == nil {
		return fmt.Errorf("EPM 传输已关闭")
	}
	for off := 0; off < len(data); {
		chunk := data[off:]
		if len(chunk) > 32768 {
			chunk = chunk[:32768]
		}
		sent, err := c.tr.Write(chunk)
		if err != nil {
			return err
		}
		if sent <= 0 {
			return fmt.Errorf("EPM 写入 0 字节")
		}
		off += sent
	}
	return nil
}

func (c *EPMClient) readExact(need int) ([]byte, error) {
	if c.tr == nil {
		return nil, fmt.Errorf("EPM 传输已关闭")
	}
	tmp := make([]byte, 16384)
	for len(c.rxBuf) < need {
		got, err := c.tr.Read(tmp)
		if got > 0 {
			c.rxBuf = append(c.rxBuf, tmp[:got]...)
		}
		if err != nil && len(c.rxBuf) < need {
			return nil, err
		}
		if got == 0 && err == nil {
			continue
		}
	}
	out := make([]byte, need)
	copy(out, c.rxBuf[:need])
	c.rxBuf = c.rxBuf[need:]
	return out, nil
}

type epmDeviceError struct {
	msg string
}

func (e *epmDeviceError) Error() string {
	return "设备返回错误: " + e.msg
}

func (c *EPMClient) roundtrip(msgType uint16, payload []byte) (uint16, []byte, error) {
	reqID := c.reqSeq
	c.reqSeq++
	pkt := epmEncodeFrame(msgType, reqID, payload)
	if err := c.writeAll(pkt); err != nil {
		c.rxBuf = nil
		return 0, nil, err
	}
	for skipped := 0; skipped <= epmMaxStaleFrames; skipped++ {
		hdr, err := c.readExact(epmHeaderSize)
		if err != nil {
			c.rxBuf = nil
			return 0, nil, err
		}
		rt, rid, plen, pcrc, err := epmParseHeader(hdr)
		if err != nil {
			c.rxBuf = nil
			return 0, nil, err
		}
		var body []byte
		if plen > 0 {
			body, err = c.readExact(int(plen))
			if err != nil {
				c.rxBuf = nil
				return 0, nil, err
			}
			if crc32.ChecksumIEEE(body) != pcrc {
				c.rxBuf = nil
				return 0, nil, fmt.Errorf("EPM 响应 CRC32 校验失败")
			}
		}
		// Drain late stale responses from an earlier timed-out request to keep USB Bulk IN aligned.
		if rid < reqID {
			continue
		}
		if rid != reqID {
			c.rxBuf = nil
			return 0, nil, fmt.Errorf("reqID 不匹配: got %d want %d", rid, reqID)
		}
		if rt == epmMsgError {
			kv, _ := epmDecodeKV(body)
			msg := kv["message"]
			if msg == "" {
				msg = "device error"
			}
			return rt, body, &epmDeviceError{msg: msg}
		}
		return rt, body, nil
	}
	c.rxBuf = nil
	return 0, nil, fmt.Errorf("EPM 连续丢弃过多过期响应帧 (want reqID=%d)", reqID)
}

type EPMDeviceInfo struct {
	Connected          bool
	DeviceID           string
	Serial             string
	Model              string
	Kernel             string
	Platform           string
	Arch               string
	Screen             string
	Display            string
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
		Serial:             strings.ToUpper(strings.TrimSpace(kv["serial"])),
		Model:              kv["model"],
		Kernel:             kv["kernel"],
		Platform:           kv["platform"],
		Arch:               kv["arch"],
		Screen:             kv["screen"],
		Display:            kv["display"],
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

// EPMFileEntry represents one directory or file entry returned by the device over EPM.
type EPMFileEntry struct {
	Name        string `json:"name"`
	Path        string `json:"path"`
	IsDir       bool   `json:"is_dir"`
	Size        uint64 `json:"size"`
	Protected   bool   `json:"protected"`
	DisplayName string `json:"display_name,omitempty"`
	Subtitle    string `json:"subtitle,omitempty"`
	Kind        string `json:"kind,omitempty"`
	ThumbURL    string `json:"thumb_url,omitempty"`
}

// NormalizeEPMFilePath normalizes a user/UI path into:
//   - drive:       "1:" (onboard SPI-NAND Flash) or "0:" (TF/SD card)
//   - displayPath: canonical UI path like "1:/", "1:/assets", "0:/", "0:/apps"
//   - epmRelPath:  firmware EPM responder relative path ("" for 1:/, "sd" for 0:/, "sd/assets" for 0:/assets)
// Rejects path traversal (".."), NUL bytes, and unsupported drive prefixes.
func NormalizeEPMFilePath(raw string) (drive, displayPath, epmRelPath string, err error) {
	s := strings.TrimSpace(raw)
	if strings.ContainsRune(s, 0) {
		return "", "", "", fmt.Errorf("路径包含非法空字节")
	}
	s = strings.ReplaceAll(s, "\\", "/")

	drive = "1:"
	rest := s
	switch {
	case strings.HasPrefix(s, "1:"):
		drive = "1:"
		rest = strings.TrimPrefix(s, "1:")
	case strings.HasPrefix(s, "0:"):
		drive = "0:"
		rest = strings.TrimPrefix(s, "0:")
	case strings.Contains(s, ":"):
		return "", "", "", fmt.Errorf("不支持的盘符路径: %s（仅支持 1:/ 板载 Flash 与 0:/ TF 卡）", raw)
	}

	rawParts := strings.Split(rest, "/")
	parts := make([]string, 0, len(rawParts))
	for _, seg := range rawParts {
		seg = strings.TrimSpace(seg)
		if seg == "" || seg == "." {
			continue
		}
		if seg == ".." {
			return "", "", "", fmt.Errorf("非法路径：不允许包含上级目录遍历 (..)")
		}
		if strings.Contains(seg, ":") {
			return "", "", "", fmt.Errorf("路径段包含非法字符: %s", seg)
		}
		parts = append(parts, seg)
	}

	// Map EPM responder alias "sd[/...]" or "/mnt/epass-data[/...]" transparently
	if drive == "1:" && len(parts) > 0 {
		if strings.EqualFold(parts[0], "sd") {
			drive = "0:"
			parts = parts[1:]
		} else if len(parts) >= 2 && strings.EqualFold(parts[0], "mnt") && strings.EqualFold(parts[1], "epass-data") {
			parts = parts[2:]
		}
	}

	sub := strings.Join(parts, "/")
	if drive == "0:" {
		if sub == "" {
			return "0:", "0:/", "sd", nil
		}
		return "0:", "0:/" + sub, "sd/" + sub, nil
	}
	if sub == "" {
		return "1:", "1:/", "", nil
	}
	return "1:", "1:/" + sub, sub, nil
}

// IsProtectedEPMPath returns true for storage roots and critical system config files
// that must never be deleted or overwritten via the file manager.
func IsProtectedEPMPath(raw string) bool {
	s := strings.TrimSpace(raw)
	if s == "" || s == "/" || s == "." {
		return true
	}
	_, displayPath, epmRel, err := NormalizeEPMFilePath(s)
	if err != nil {
		return true
	}
	if displayPath == "1:/" || displayPath == "0:/" || epmRel == "" || epmRel == "sd" {
		return true
	}
	low := strings.ToLower(displayPath)
	switch low {
	case "1:/epass_cfg_a.bin", "1:/epass_cfg_b.bin",
		"0:/epass_cfg_a.bin", "0:/epass_cfg_b.bin":
		return true
	}
	return false
}

func (c *EPMClient) StatPath(relPath string) (size uint64, isDir bool, err error) {
	if relPath == "" {
		relPath = "."
	}
	_, body, err := c.roundtrip(epmMsgFileStat, epmEncodeKV([]epmKV{{Key: "path", Val: relPath}}))
	if err != nil {
		return 0, false, err
	}
	kv, err := epmDecodeKV(body)
	if err != nil {
		return 0, false, err
	}
	sz, _ := strconv.ParseUint(strings.TrimSpace(kv["size"]), 10, 64)
	return sz, strings.EqualFold(strings.TrimSpace(kv["type"]), "dir"), nil
}

// ListEntries lists both subdirectories and files at rawPath (supporting 1:/, 0:/, and relative paths).
func (c *EPMClient) ListEntries(rawPath string) ([]EPMFileEntry, error) {
	drive, displayPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return nil, err
	}
	wirePath := epmRel
	if wirePath == "" {
		wirePath = "."
	}
	_, body, err := c.roundtrip(epmMsgFileList, epmEncodeKV([]epmKV{{Key: "path", Val: wirePath}}))
	if err != nil {
		return nil, err
	}
	kv, err := epmDecodeKV(body)
	if err != nil {
		return nil, err
	}

	joinDisplay := func(name string) string {
		if strings.HasSuffix(displayPath, "/") {
			return displayPath + name
		}
		return displayPath + "/" + name
	}
	joinRel := func(name string) string {
		if epmRel == "" {
			return name
		}
		return epmRel + "/" + name
	}

	var dirEntries []EPMFileEntry
	seenDir := map[string]bool{}
	for _, line := range strings.Split(kv["dirs"], "\n") {
		name := strings.TrimSpace(line)
		if name == "" || name == "." || name == ".." {
			continue
		}
		// Hide the firmware's virtual root "sd" alias on 1:/ because the UI provides a dedicated 0:/ drive switch.
		if drive == "1:" && epmRel == "" && strings.EqualFold(name, "sd") {
			continue
		}
		low := strings.ToLower(name)
		if seenDir[low] {
			continue
		}
		seenDir[low] = true
		p := joinDisplay(name)
		dirEntries = append(dirEntries, EPMFileEntry{
			Name:      name,
			Path:      p,
			IsDir:     true,
			Protected: IsProtectedEPMPath(p),
		})
	}

	var fileEntries []EPMFileEntry
	seenFile := map[string]bool{}
	for _, line := range strings.Split(kv["files"], "\n") {
		name := strings.TrimSpace(line)
		if name == "" || name == "." || name == ".." {
			continue
		}
		low := strings.ToLower(name)
		if seenFile[low] {
			continue
		}
		seenFile[low] = true
		p := joinDisplay(name)
		fileEntries = append(fileEntries, EPMFileEntry{
			Name:      name,
			Path:      p,
			IsDir:     false,
			Protected: IsProtectedEPMPath(p),
		})
	}

	// Fetch exact file sizes via FILE_STAT for reasonable directory sizes (non-fatal if unsupported).
	if len(fileEntries) <= 64 {
		for i := range fileEntries {
			if sz, _, serr := c.StatPath(joinRel(fileEntries[i].Name)); serr == nil {
				fileEntries[i].Size = sz
			}
		}
	}

	sort.Slice(dirEntries, func(i, j int) bool {
		return strings.ToLower(dirEntries[i].Name) < strings.ToLower(dirEntries[j].Name)
	})
	sort.Slice(fileEntries, func(i, j int) bool {
		return strings.ToLower(fileEntries[i].Name) < strings.ToLower(fileEntries[j].Name)
	})

	out := make([]EPMFileEntry, 0, len(dirEntries)+len(fileEntries))
	out = append(out, dirEntries...)
	out = append(out, fileEntries...)
	return out, nil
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
	if c.tr != nil {
		_ = c.tr.SetReadTimeout(epmDeleteTimeoutMs)
		defer func() {
			if c.tr != nil {
				_ = c.tr.SetReadTimeout(epmDefaultTimeoutMs)
			}
		}()
	}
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

func (c *EPMClient) GetFileRange(relPath string, offset, length uint64) ([]byte, error) {
	_, body, err := c.roundtrip(epmMsgFileGet, epmEncodeKV([]epmKV{
		{Key: "path", Val: relPath},
		{Key: "offset", Val: strconv.FormatUint(offset, 10)},
		{Key: "length", Val: strconv.FormatUint(length, 10)},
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
	if c.tr != nil {
		_ = c.tr.SetReadTimeout(30000)
		defer func() {
			if c.tr != nil {
				_ = c.tr.SetReadTimeout(epmDefaultTimeoutMs)
			}
		}()
	}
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

// ErrScreenFrameUnsupported indicates the connected firmware does not implement EPM_MSG_SCREEN_FRAME (31).
var ErrScreenFrameUnsupported = errors.New("screen_frame unsupported by device firmware")

// epmParseScreenFrame validates and splits an EPM_MSG_SCREEN_FRAME payload:
// [0:2]=width LE, [2:4]=height LE, [4:6]=format LE (1=RGB565 LE), [6:8]=reserved, [8:12]=seq LE,
// followed by width*height*2 bytes of raw RGB565 LE pixels.
func epmParseScreenFrame(body []byte) (w, h, fmtCode, seq uint32, pixels []byte, err error) {
	if len(body) < epmScreenFrameHdrSize {
		return 0, 0, 0, 0, nil, fmt.Errorf("screen_frame 响应过短 (%d 字节 < %d)", len(body), epmScreenFrameHdrSize)
	}
	w = uint32(binary.LittleEndian.Uint16(body[0:2]))
	h = uint32(binary.LittleEndian.Uint16(body[2:4]))
	fmtCode = uint32(binary.LittleEndian.Uint16(body[4:6]))
	seq = binary.LittleEndian.Uint32(body[8:12])
	if w == 0 || h == 0 || w > 2048 || h > 2048 {
		return 0, 0, 0, 0, nil, fmt.Errorf("screen_frame 尺寸非法: %dx%d", w, h)
	}
	if fmtCode != epmScreenFmtRGB565LE {
		return 0, 0, 0, 0, nil, fmt.Errorf("screen_frame 格式不支持: %d", fmtCode)
	}
	wantBytes := uint64(w) * uint64(h) * 2
	gotBytes := uint64(len(body) - epmScreenFrameHdrSize)
	if gotBytes != wantBytes {
		return 0, 0, 0, 0, nil, fmt.Errorf("screen_frame 像素长度不匹配: got %d want %d (%dx%d rgb565le)", gotBytes, wantBytes, w, h)
	}
	return w, h, fmtCode, seq, body[epmScreenFrameHdrSize:], nil
}

// GetScreenFrame captures a pure in-RAM RGB565 LE screen frame via EPM_MSG_SCREEN_FRAME (31)
// with zero SPI-NAND flash writes and a 3000ms read timeout.
func (c *EPMClient) GetScreenFrame(maxW, maxH uint32) (w, h, fmtCode, seq uint32, pixels []byte, err error) {
	if maxW == 0 {
		maxW = 180
	}
	if maxH == 0 {
		maxH = 320
	}
	if c.tr != nil {
		_ = c.tr.SetReadTimeout(epmScreenTimeoutMs)
		defer func() {
			if c.tr != nil {
				_ = c.tr.SetReadTimeout(epmDefaultTimeoutMs)
			}
		}()
	}
	payload := epmEncodeKV([]epmKV{
		{Key: "max_w", Val: strconv.FormatUint(uint64(maxW), 10)},
		{Key: "max_h", Val: strconv.FormatUint(uint64(maxH), 10)},
	})
	rt, body, err := c.roundtrip(epmMsgScreenFrame, payload)
	if err != nil {
		var devErr *epmDeviceError
		if errors.As(err, &devErr) && strings.Contains(strings.ToLower(devErr.msg), "unsupported") {
			return 0, 0, 0, 0, nil, fmt.Errorf("%w: %w", ErrScreenFrameUnsupported, devErr)
		}
		return 0, 0, 0, 0, nil, err
	}
	if rt != epmMsgScreenFrame {
		return 0, 0, 0, 0, nil, fmt.Errorf("screen_frame 响应消息类型异常: got %d want %d", rt, epmMsgScreenFrame)
	}
	return epmParseScreenFrame(body)
}

func (c *EPMClient) ExecCommand(cmd string) (string, error) {
	return c.ExecCommandTimeout(cmd, 10000)
}

func (c *EPMClient) ExecCommandTimeout(cmd string, timeoutMs uint32) (string, error) {
	if timeoutMs < 1000 {
		timeoutMs = 10000
	}
	// Extend transport read timeout when running long commands like `ota flash`
	if timeoutMs > epmDefaultTimeoutMs && c.tr != nil {
		_ = c.tr.SetReadTimeout(timeoutMs + 5000)
		defer func() {
			if c.tr != nil {
				_ = c.tr.SetReadTimeout(epmDefaultTimeoutMs)
			}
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

// AppDataPackEntry tracks user selection & local cache status for one app data pack.
type AppDataPackEntry struct {
	CloudAppDataPack
	Selected bool `json:"selected"`
	Cached   bool `json:"cached"`
}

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
	StorageHint      string
	DataPacks        []AppDataPackEntry
}

func buildDataPackEntries(cacheRoot, slug string, packs []CloudAppDataPack, prevSel map[string]bool) []AppDataPackEntry {
	if len(packs) == 0 {
		return nil
	}
	out := make([]AppDataPackEntry, 0, len(packs))
	for _, p := range packs {
		sel := p.Required || p.DefaultSelected
		if !p.Required && prevSel != nil {
			if prev, ok := prevSel[p.ID]; ok {
				sel = prev
			}
		}
		cached := false
		if dst := CachedAppDataPackPath(cacheRoot, slug, p.RelPath); dst != "" {
			if st, err := os.Stat(dst); err == nil && !st.IsDir() && st.Size() > 0 && (p.Size <= 0 || st.Size() == p.Size) {
				cached = true
			}
		}
		out = append(out, AppDataPackEntry{
			CloudAppDataPack: p,
			Selected:         sel,
			Cached:           cached,
		})
	}
	return out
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

	// 1. Load locally cached cloud apps from <cacheRoot>/<slug>/ (downloaded from store-apps branch)
	if cloudCacheRoot != "" {
		if cEntries, err := os.ReadDir(cloudCacheRoot); err == nil {
			for _, de := range cEntries {
				if !de.IsDir() {
					continue
				}
				dir := filepath.Join(cloudCacheRoot, de.Name())
				if entry, ok := loadAppFromDir(dir, de.Name(), "cloud_cached", false); ok {
					bySlug[entry.Manifest.Slug] = entry
				}
			}
		}
	}

	// 2. Load/override any offline external apps/<slug>/ placed next to ArkEPass-Flasher executable
	extRoot := filepath.Join(exeDir(), "apps")
	if extEntries, err := os.ReadDir(extRoot); err == nil {
		for _, de := range extEntries {
			if !de.IsDir() {
				continue
			}
			dir := filepath.Join(extRoot, de.Name())
			if entry, ok := loadAppFromDir(dir, de.Name(), "local", false); ok {
				bySlug[entry.Manifest.Slug] = entry
			}
		}
	}

	return sortAppCatalog(bySlug)
}

type AppStoreService struct {
	mu                     sync.Mutex
	ioMu                   sync.Mutex
	catalog                []AppCatalogEntry
	cloudCacheRoot         string
	cloudIndex             *CloudAppIndex
	cloudAppDownloader     func(slug string) (string, error)
	cloudAppPackDownloader func(slug string, pack CloudAppDataPack, onProg DownloadProgressCallback) (string, error)
	devInfo                EPMDeviceInfo
	toSD                   bool
	busy                   bool
	status                 string

	// Persistent reusable EPMClient (owned by ioMu) to eliminate per-click Open+Hello latency
	client             *EPMClient
	clientDevID        string
	clientPath         string
	ioClientGen        uint64
	ioOpenerGen        uint64
	clientGen          atomic.Uint64
	manifestsLoaded    bool
	lastAppDirKey      string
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

func (s *AppStoreService) SetCloudAppPackDownloader(fn func(slug string, pack CloudAppDataPack, onProg DownloadProgressCallback) (string, error)) {
	s.mu.Lock()
	s.cloudAppPackDownloader = fn
	s.mu.Unlock()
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
	packSelBySlug := map[string]map[string]bool{}
	for _, e := range s.catalog {
		selBySlug[e.Manifest.Slug] = e.Selected
		if len(e.DataPacks) > 0 {
			pm := make(map[string]bool, len(e.DataPacks))
			for _, p := range e.DataPacks {
				pm[p.ID] = p.Selected || p.Required
			}
			packSelBySlug[e.Manifest.Slug] = pm
		}
	}
	base := loadAppCatalogWithCache(s.cloudCacheRoot)
	bySlug := make(map[string]AppCatalogEntry, len(base))
	for _, e := range base {
		if prevSel, ok := selBySlug[e.Manifest.Slug]; ok {
			e.Selected = prevSel
		}
		e.StorageHint = e.Manifest.StorageHint
		e.DataPacks = buildDataPackEntries(s.cloudCacheRoot, e.Manifest.Slug, e.Manifest.DataPacks, packSelBySlug[e.Manifest.Slug])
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
				if ca.StorageHint != "" {
					existing.StorageHint = ca.StorageHint
					existing.Manifest.StorageHint = ca.StorageHint
				}
				if len(ca.DataPacks) > 0 {
					existing.Manifest.DataPacks = ca.DataPacks
					existing.DataPacks = buildDataPackEntries(s.cloudCacheRoot, ca.Slug, ca.DataPacks, packSelBySlug[ca.Slug])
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
					StorageHint: ca.StorageHint,
					DataPacks:   ca.DataPacks,
				}
				bySlug[ca.Slug] = AppCatalogEntry{
					Manifest:     man,
					Selected:     selBySlug[ca.Slug],
					Source:       "cloud",
					Cached:       false,
					CloudVersion: ca.Version,
					CloudSHA256:  ca.SHA256,
					CloudSize:    ca.Size,
					StorageHint:  ca.StorageHint,
					DataPacks:    buildDataPackEntries(s.cloudCacheRoot, ca.Slug, ca.DataPacks, packSelBySlug[ca.Slug]),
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
	for i := range cp {
		if len(cp[i].DataPacks) > 0 {
			dp := make([]AppDataPackEntry, len(cp[i].DataPacks))
			copy(dp, cp[i].DataPacks)
			cp[i].DataPacks = dp
		}
	}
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

func (s *AppStoreService) TargetSD() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.toSD
}

// ToggleAppDataPack updates selection of an optional data pack; required packs cannot be deselected.
func (s *AppStoreService) ToggleAppDataPack(slug, packID string, selected bool) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	for i := range s.catalog {
		if s.catalog[i].Manifest.Slug != slug {
			continue
		}
		for j := range s.catalog[i].DataPacks {
			if s.catalog[i].DataPacks[j].ID != packID {
				continue
			}
			if s.catalog[i].DataPacks[j].Required {
				s.catalog[i].DataPacks[j].Selected = true
				return false
			}
			s.catalog[i].DataPacks[j].Selected = selected
			return true
		}
		return false
	}
	return false
}

// SetAllOptionalAppDataPacks selects or deselects all non-required data packs of an app.
func (s *AppStoreService) SetAllOptionalAppDataPacks(slug string, selected bool) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	for i := range s.catalog {
		if s.catalog[i].Manifest.Slug != slug {
			continue
		}
		for j := range s.catalog[i].DataPacks {
			if s.catalog[i].DataPacks[j].Required {
				s.catalog[i].DataPacks[j].Selected = true
			} else {
				s.catalog[i].DataPacks[j].Selected = selected
			}
		}
		return true
	}
	return false
}

// CloseClient immediately closes any persistent EPM USB transport handle.
func (s *AppStoreService) CloseClient() {
	s.clientGen.Add(1)
	s.ioMu.Lock()
	s.closeClientLocked()
	s.ioMu.Unlock()
}

// MarkDisconnected clears cached EPM device info when the device switches away from EPM mode
// or falls back to another transport (e.g., RNDIS / Wi-Fi HTTP).
func (s *AppStoreService) MarkDisconnected(reason string) {
	s.clientGen.Add(1)
	s.mu.Lock()
	s.devInfo = EPMDeviceInfo{}
	s.manifestsLoaded = false
	s.lastAppDirKey = ""
	if strings.TrimSpace(reason) != "" {
		s.status = reason
	}
	s.mu.Unlock()
}

// closeClientLocked closes and discards the persistent EPMClient (caller must hold ioMu).
func (s *AppStoreService) closeClientLocked() {
	if s.client != nil {
		s.client.Close()
		s.client = nil
	}
	s.clientDevID = ""
	s.clientPath = ""
}

// ensureClientLocked returns an open, Hello-verified EPMClient, reusing the existing handle
// whenever the target device and opener generation have not changed (caller must hold ioMu).
func (s *AppStoreService) ensureClientLocked() (c *EPMClient, reused bool, err error) {
	wantDev := GetSelectedEPMDeviceID()
	curGen := s.clientGen.Load()
	curOpGen := epmOpenerGen.Load()
	if s.client != nil {
		sameGen := (s.ioClientGen == curGen && s.ioOpenerGen == curOpGen)
		sameDev := (wantDev == "" || strings.EqualFold(wantDev, s.clientDevID))
		if sameGen && sameDev {
			return s.client, true, nil
		}
		s.closeClientLocked()
	}

	c, err = OpenEPMClient()
	if err != nil {
		return nil, false, err
	}
	if err := c.Hello(); err != nil {
		c.Close()
		return nil, false, err
	}
	devID := wantDev
	devPath := ""
	if opened, ok := getLastOpenedEPMDevice(); ok {
		if opened.ID != "" {
			devID = opened.ID
		}
		devPath = opened.Path
	}
	s.client = c
	s.clientDevID = devID
	s.clientPath = devPath
	s.ioClientGen = curGen
	s.ioOpenerGen = curOpGen
	return c, false, nil
}

// acquireClientLocked returns a live, Hello-verified persistent EPMClient (caller must hold ioMu).
// If a reused handle fails a lightweight Hello ping (e.g. cable replug), it closes the stale
// handle first and reconnects once without ever opening two concurrent WinUSB handles.
func (s *AppStoreService) acquireClientLocked() (*EPMClient, error) {
	c, reused, err := s.ensureClientLocked()
	if err != nil {
		return nil, err
	}
	if reused {
		if err := c.Hello(); err != nil {
			s.closeClientLocked()
			c, _, err = s.ensureClientLocked()
			if err != nil {
				return nil, err
			}
		}
	}
	return c, nil
}

// handleClientErrLocked discards the persistent handle only on transport-level errors,
// preserving the healthy WinUSB connection for protocol-level device errors (*epmDeviceError).
func (s *AppStoreService) handleClientErrLocked(err error) {
	if err == nil {
		return
	}
	var devErr *epmDeviceError
	if errors.As(err, &devErr) {
		return
	}
	s.closeClientLocked()
}

// Ping checks whether an EPM device is reachable through the single persistent handle.
func (s *AppStoreService) Ping() error {
	return s.withClient(func(c *EPMClient) error {
		return c.Hello()
	})
}

// ProbeInactiveDeviceModel safely probes a non-active secondary EPM device path for its
// model string while holding ioMu so it can never open an already-active/selected WinUSB handle.
func (s *AppStoreService) ProbeInactiveDeviceModel(entry EPMDeviceEntry) string {
	if entry.Active || strings.TrimSpace(entry.Path) == "" {
		return ""
	}
	s.ioMu.Lock()
	defer s.ioMu.Unlock()

	if sel := GetSelectedEPMDeviceID(); sel != "" && epmEntryMatchesSelection(entry, sel) {
		return ""
	}
	if s.client != nil {
		if s.clientDevID != "" && epmEntryMatchesSelection(entry, s.clientDevID) {
			return ""
		}
		if s.clientPath != "" && strings.EqualFold(s.clientPath, entry.Path) {
			return ""
		}
	}
	if opened, ok := getLastOpenedEPMDevice(); ok {
		if opened.Path != "" && strings.EqualFold(opened.Path, entry.Path) {
			return ""
		}
		if opened.ID != "" && epmEntryMatchesSelection(entry, opened.ID) {
			return ""
		}
	}
	return probeEPMDeviceModelByPath(entry)
}

// withClient runs fn with a persistent EPMClient under ioMu, automatically reconnecting once
// if a previously reused handle hits a USB transport error (e.g. USB sleep/replug).
// Protocol-level device errors (*epmDeviceError, e.g. file not found) keep the healthy connection open.
func (s *AppStoreService) withClient(fn func(c *EPMClient) error) error {
	s.ioMu.Lock()
	defer s.ioMu.Unlock()

	c, reused, err := s.ensureClientLocked()
	if err != nil {
		return err
	}
	if err := fn(c); err != nil {
		var devErr *epmDeviceError
		if errors.As(err, &devErr) {
			return err
		}
		s.closeClientLocked()
		if !reused {
			return err
		}
		c2, _, err2 := s.ensureClientLocked()
		if err2 != nil {
			return err
		}
		if err3 := fn(c2); err3 != nil {
			if !errors.As(err3, &devErr) {
				s.closeClientLocked()
			}
			return err3
		}
	}
	return nil
}

// ExecCommandTimeout executes a board CLI command over the persistent USB EPM connection
// without repeating OpenEPMClient + Hello on every remote control button click.
func (s *AppStoreService) ExecCommandTimeout(cmd string, timeoutMs uint32) (string, error) {
	var out string
	err := s.withClient(func(c *EPMClient) error {
		var cerr error
		out, cerr = c.ExecCommandTimeout(cmd, timeoutMs)
		return cerr
	})
	return out, err
}

func (s *AppStoreService) Probe() (*EPMDeviceInfo, error) {
	return s.probeInternal(false)
}

// ProbeFull forces a full refresh of all installed app manifests in addition to device metadata.
func (s *AppStoreService) ProbeFull() (*EPMDeviceInfo, error) {
	return s.probeInternal(true)
}

func (s *AppStoreService) probeInternal(forceManifests bool) (*EPMDeviceInfo, error) {
	// If the currently cached persistent client's device disappeared from enumeration (unplugged),
	// invalidate it so Probe falls back cleanly to any remaining attached device.
	if entries := ListEPMDevices(); len(entries) > 0 {
		s.ioMu.Lock()
		if s.client != nil && s.clientDevID != "" {
			found := false
			for _, e := range entries {
				if epmEntryMatchesSelection(e, s.clientDevID) {
					found = true
					break
				}
			}
			if !found {
				s.closeClientLocked()
			}
		}
		s.ioMu.Unlock()
	}

	var info *EPMDeviceInfo
	var flashAppDirs, sdAppDirs []string

	// Phase 1: Fast device info + directory list + OTA status under short ioMu hold
	err := s.withClient(func(c *EPMClient) error {
		var derr error
		info, derr = c.DevInfo()
		if derr != nil {
			return derr
		}
		if dirs, err := c.ListDirs("apps"); err == nil {
			flashAppDirs = dirs
			for _, d := range dirs {
				info.InstalledFlash[d] = true
			}
		}
		if info.SDMounted {
			if dirs, err := c.ListDirs("sd/apps"); err == nil {
				sdAppDirs = dirs
				for _, d := range dirs {
					info.InstalledSD[d] = true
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
		return nil
	})
	if err != nil {
		s.mu.Lock()
		s.devInfo = EPMDeviceInfo{}
		s.manifestsLoaded = false
		s.lastAppDirKey = ""
		s.status = "未检测到 ePass WebUSB 设备（请在通行证「设置 → USB」切至 ePass 设备管理）"
		s.mu.Unlock()
		return nil, err
	}

	if opened, ok := getLastOpenedEPMDevice(); ok {
		if info.Serial == "" {
			info.Serial = opened.Serial
		}
		if info.DeviceID == "" {
			info.DeviceID = opened.ID
		}
	} else if entries := ListEPMDevices(); len(entries) > 0 {
		if resolved, ok := ResolveSelectedEPMDevice(entries, GetSelectedEPMDeviceID()); ok {
			if info.Serial == "" {
				info.Serial = resolved.Serial
			}
			if info.DeviceID == "" {
				info.DeviceID = resolved.ID
			}
		}
	}
	if info.DeviceID == "" && info.Serial != "" {
		info.DeviceID = info.Serial
	}

	sort.Strings(flashAppDirs)
	sort.Strings(sdAppDirs)
	appDirKey := info.DeviceID + "|" + strings.Join(flashAppDirs, ",") + "|" + strings.Join(sdAppDirs, ",")

	// Preserve cached manifests for unchanged slugs so regular 4s polls never spam GetFile(manifest.json)
	s.mu.Lock()
	prevFlashMeta := s.devInfo.InstalledFlashMeta
	prevSDMeta := s.devInfo.InstalledSDMeta
	needManifests := forceManifests || !s.manifestsLoaded || s.lastAppDirKey != appDirKey
	for _, d := range flashAppDirs {
		if m, ok := prevFlashMeta[d]; ok {
			info.InstalledFlashMeta[d] = m
		} else {
			needManifests = true
		}
	}
	for _, d := range sdAppDirs {
		if m, ok := prevSDMeta[d]; ok {
			info.InstalledSDMeta[d] = m
		} else {
			needManifests = true
		}
	}
	s.devInfo = *info
	if info.Serial != "" {
		s.status = fmt.Sprintf("已识别 %s [%s] · %s（与 epm.iccmc.cc 同协议，可热装/热卸 .epapp）", info.Model, info.Serial, info.Kernel)
	} else {
		s.status = fmt.Sprintf("已识别 %s · %s（与 epm.iccmc.cc 同协议，可热装/热卸 .epapp）", info.Model, info.Kernel)
	}
	s.mu.Unlock()

	// Phase 2: Fetch missing/changed app manifests one-by-one, releasing ioMu between reads
	// so interactive remote commands (ExecCommandTimeout) can interleave with near-zero latency.
	if needManifests {
		for _, d := range flashAppDirs {
			if !forceManifests {
				if _, ok := info.InstalledFlashMeta[d]; ok {
					continue
				}
			}
			var mb []byte
			if merr := s.withClient(func(c *EPMClient) error {
				var gerr error
				mb, gerr = c.GetFile("apps/" + d + "/manifest.json")
				return gerr
			}); merr == nil && len(mb) > 0 {
				var man AppPkgManifest
				if json.Unmarshal(mb, &man) == nil {
					info.InstalledFlashMeta[d] = man
					s.mu.Lock()
					if s.devInfo.Connected && s.devInfo.InstalledFlashMeta != nil {
						s.devInfo.InstalledFlashMeta[d] = man
					}
					s.mu.Unlock()
				}
			}
		}
		for _, d := range sdAppDirs {
			if !forceManifests {
				if _, ok := info.InstalledSDMeta[d]; ok {
					continue
				}
			}
			var mb []byte
			if merr := s.withClient(func(c *EPMClient) error {
				var gerr error
				mb, gerr = c.GetFile("sd/apps/" + d + "/manifest.json")
				return gerr
			}); merr == nil && len(mb) > 0 {
				var man AppPkgManifest
				if json.Unmarshal(mb, &man) == nil {
					info.InstalledSDMeta[d] = man
					s.mu.Lock()
					if s.devInfo.Connected && s.devInfo.InstalledSDMeta != nil {
						s.devInfo.InstalledSDMeta[d] = man
					}
					s.mu.Unlock()
				}
			}
		}
		s.mu.Lock()
		s.manifestsLoaded = true
		s.lastAppDirKey = appDirKey
		s.mu.Unlock()
	}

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
			_, _ = s.ProbeFull()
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
		packDlFn := s.cloudAppPackDownloader
		cacheRoot := s.cloudCacheRoot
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
				prevPacks := todo[i].DataPacks
				prevHint := todo[i].StorageHint
				if loaded, ok := loadAppFromDir(dir, todo[i].Manifest.Slug, "cloud_cached", true); ok {
					if len(prevPacks) > 0 {
						loaded.DataPacks = prevPacks
					} else if len(loaded.Manifest.DataPacks) > 0 {
						loaded.DataPacks = buildDataPackEntries(cacheRoot, loaded.Manifest.Slug, loaded.Manifest.DataPacks, nil)
					}
					if prevHint != "" {
						loaded.StorageHint = prevHint
					} else {
						loaded.StorageHint = loaded.Manifest.StorageHint
					}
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

		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		c, err := s.acquireClientLocked()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用商店] "+err.Error())
			}
			return
		}

		prefix := "apps"
		if toSD {
			prefix = "sd/apps"
		}
		_ = c.Mkdir(prefix)

		anyPackDownloaded := false
		for idx, app := range todo {
			pctBase := (idx * 90) / len(todo)
			pctSpan := 90 / len(todo)
			if pctSpan < 10 {
				pctSpan = 10
			}
			dir := prefix + "/" + app.Manifest.Slug
			if onProgress != nil {
				onProgress(pctBase+2, fmt.Sprintf("正在安装 %s (%d/%d)...", app.Manifest.Name, idx+1, len(todo)),
					fmt.Sprintf("[应用商店] 热安装 %s (%d KB) -> %s", app.Manifest.Name, len(app.EpappBin)/1024, dir))
			}
			if err := c.Mkdir(dir); err != nil {
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "创建目录失败", "[应用商店] mkdir "+dir+" 失败: "+err.Error())
				}
				return
			}
			if err := c.PutFile(dir+"/manifest.json", app.ManifestJSON); err != nil {
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "写入 manifest 失败", "[应用商店] "+err.Error())
				}
				return
			}
			if len(app.IconPNG) > 0 {
				if err := c.PutFile(dir+"/icon.png", app.IconPNG); err != nil {
					s.handleClientErrLocked(err)
					if onProgress != nil {
						onProgress(pctBase, "写入图标失败", "[应用商店] "+err.Error())
					}
					return
				}
			}
			if err := c.PutFile(dir+"/app.epapp", app.EpappBin); err != nil {
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "写入 .epapp 失败", "[应用商店] "+err.Error())
				}
				return
			}

			// Download (if not cached) and push all required + selected data packs
			var activePacks []AppDataPackEntry
			for _, dp := range app.DataPacks {
				if dp.Required || dp.Selected {
					activePacks = append(activePacks, dp)
				}
			}
			madeDirs := map[string]bool{dir: true}
			for pi, dp := range activePacks {
				cleanRel, rerr := sanitizeDataPackRelPath(dp.RelPath)
				if rerr != nil {
					if onProgress != nil {
						onProgress(pctBase, "扩展包路径非法", "[应用商店] "+rerr.Error())
					}
					return
				}
				localPath := CachedAppDataPackPath(cacheRoot, app.Manifest.Slug, cleanRel)
				packBasePct := pctBase + 5 + ((pi * (pctSpan - 5)) / len(activePacks))
				packStepSpan := (pctSpan - 5) / len(activePacks)
				if packStepSpan < 2 {
					packStepSpan = 2
				}
				if !verifyLocalFileSHA256(localPath, dp.SHA256, dp.Size) {
					if packDlFn == nil {
						if onProgress != nil {
							onProgress(pctBase, "缺少扩展包下载器", "[应用商店] 扩展包 "+dp.Name+" 未缓存且未配置下载器")
						}
						return
					}
					if onProgress != nil {
						onProgress(packBasePct, fmt.Sprintf("下载扩展包 (%d/%d): %s...", pi+1, len(activePacks), dp.Name),
							fmt.Sprintf("[应用商店] 开始下载扩展包 %s (%.2f MB)...", dp.Name, float64(dp.Size)/(1024*1024)))
					}
					dlPath, derr := packDlFn(app.Manifest.Slug, dp.CloudAppDataPack, func(done, total int64, pct, speedKB int) {
						if onProgress != nil {
							curPct := packBasePct + (pct*(packStepSpan/2))/100
							onProgress(curPct, fmt.Sprintf("下载 (%d/%d) %s · %.2f / %.2f MB (%d KB/s)",
								pi+1, len(activePacks), dp.Name,
								float64(done)/(1024*1024), float64(total)/(1024*1024), speedKB), "")
						}
					})
					if derr != nil {
						if onProgress != nil {
							onProgress(0, "扩展包下载失败", "[应用商店] 下载扩展包 "+dp.Name+" 失败: "+derr.Error())
						}
						return
					}
					localPath = dlPath
					anyPackDownloaded = true
				}
				packBytes, rdErr := os.ReadFile(localPath)
				if rdErr != nil || len(packBytes) == 0 {
					if onProgress != nil {
						onProgress(0, "读取扩展包失败", fmt.Sprintf("[应用商店] 读取缓存扩展包 %s 失败: %v", localPath, rdErr))
					}
					return
				}
				remoteFile := dir + "/" + cleanRel
				remoteDir := path.Dir(remoteFile)
				if !madeDirs[remoteDir] {
					if err := c.Mkdir(remoteDir); err != nil {
						s.handleClientErrLocked(err)
						if onProgress != nil {
							onProgress(packBasePct, "创建扩展包目录失败", "[应用商店] mkdir "+remoteDir+" 失败: "+err.Error())
						}
						return
					}
					madeDirs[remoteDir] = true
				}
				pushStartPct := packBasePct + packStepSpan/2
				if onProgress != nil {
					onProgress(pushStartPct, fmt.Sprintf("推送扩展包 (%d/%d): %s (%.2f MB)...", pi+1, len(activePacks), dp.Name, float64(len(packBytes))/(1024*1024)),
						fmt.Sprintf("[应用商店] 推送扩展包 %s (%.2f MB) -> %s", dp.Name, float64(len(packBytes))/(1024*1024), remoteFile))
				}
				lastReportDone := -1
				if err := c.PutFileProgress(remoteFile, packBytes, func(done, total int) {
					if onProgress == nil || total <= 0 {
						return
					}
					if done == total || lastReportDone < 0 || done-lastReportDone >= 512*1024 {
						lastReportDone = done
						curPct := pushStartPct + (done*(packStepSpan-packStepSpan/2))/total
						if curPct > 95 {
							curPct = 95
						}
						onProgress(curPct, fmt.Sprintf("推送 (%d/%d) %s · %.2f / %.2f MB",
							pi+1, len(activePacks), dp.Name,
							float64(done)/(1024*1024), float64(total)/(1024*1024)), "")
					}
				}); err != nil {
					s.handleClientErrLocked(err)
					if onProgress != nil {
						onProgress(packBasePct, "写入扩展包失败", "[应用商店] 写入 "+remoteFile+" 失败: "+err.Error())
					}
					return
				}
			}
		}
		if anyPackDownloaded {
			s.ReloadCatalog()
		}

		out, err := c.ExecCommand("app reload")
		if err != nil {
			s.handleClientErrLocked(err)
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
			_, _ = s.ProbeFull()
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

		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		c, err := s.acquireClientLocked()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用商店] "+err.Error())
			}
			return
		}

		for idx, app := range todo {
			pct := ((idx + 1) * 90) / len(todo)
			if err := c.DeletePath("apps/" + app.Manifest.Slug); err != nil {
				s.handleClientErrLocked(err)
			}
			if err := c.DeletePath("sd/apps/" + app.Manifest.Slug); err != nil {
				s.handleClientErrLocked(err)
			}
			if onProgress != nil {
				onProgress(pct, fmt.Sprintf("已卸载 %s", app.Manifest.Name),
					fmt.Sprintf("[应用商店] 已移除 %s", app.Manifest.Slug))
			}
		}
		out, rerr := c.ExecCommand("app reload")
		if rerr != nil {
			s.handleClientErrLocked(rerr)
		}
		if onProgress != nil {
			onProgress(100, fmt.Sprintf("已卸载 %d 个应用并释放空间", len(todo)),
				"[应用商店] 热刷新完成: "+strings.TrimSpace(out))
		}
	}()
}

// UploadBambuConfig pushes a local bambulab.txt directly to 1:/assets/bambulab.txt
// over USB EPM so users can configure LAN/Cloud Bambu printers without MTP.
func (s *AppStoreService) UploadBambuConfig(data []byte, onLog func(string)) error {
	err := s.withClient(func(c *EPMClient) error {
		_ = c.Mkdir("assets")
		return c.PutFile("assets/bambulab.txt", data)
	})
	if err != nil {
		return err
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[拓竹配置] 已通过 USB EPM 写入 1:/assets/bambulab.txt (%d B)，打开「拓竹副屏」即刻生效。", len(data)))
	}
	return nil
}

// ReadBambuConfig tries to read bambulab.txt from the connected device over EPM.
func (s *AppStoreService) ReadBambuConfig() (ParsedBambuConfig, error) {
	candidates := []string{
		"assets/bambulab.txt",
		"bambulab.txt",
		"sd/assets/bambulab.txt",
		"sd/bambulab.txt",
	}
	var (
		cfg   ParsedBambuConfig
		found bool
	)
	err := s.withClient(func(c *EPMClient) error {
		for _, p := range candidates {
			raw, gerr := c.GetFile(p)
			if gerr == nil && len(raw) > 0 {
				cfg = ParseBambuConfigText(raw, p)
				found = true
				return nil
			}
			if gerr != nil {
				var devErr *epmDeviceError
				if !errors.As(gerr, &devErr) {
					return gerr
				}
			}
		}
		return nil
	})
	if err != nil {
		return ParsedBambuConfig{}, err
	}
	if !found {
		return ParsedBambuConfig{}, fmt.Errorf("设备上未找到 bambulab.txt 配置文件")
	}
	return cfg, nil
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
			_, _ = s.ProbeFull()
			if onDone != nil {
				onDone()
			}
		}()

		s.ioMu.Lock()
		defer s.ioMu.Unlock()

		c, err := s.acquireClientLocked()
		if err != nil {
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[应用更新] "+err.Error())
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
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "创建目录失败", "[应用更新] mkdir "+dir+" 失败: "+err.Error())
				}
				return
			}
			if err := c.PutFile(dir+"/manifest.json", app.ManifestJSON); err != nil {
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "写入 manifest 失败", "[应用更新] "+err.Error())
				}
				return
			}
			if len(app.IconPNG) > 0 {
				if err := c.PutFile(dir+"/icon.png", app.IconPNG); err != nil {
					s.handleClientErrLocked(err)
					if onProgress != nil {
						onProgress(pctBase, "写入图标失败", "[应用更新] "+err.Error())
					}
					return
				}
			}
			if err := c.PutFile(dir+"/app.epapp", app.EpappBin); err != nil {
				s.handleClientErrLocked(err)
				if onProgress != nil {
					onProgress(pctBase, "写入 .epapp 失败", "[应用更新] "+err.Error())
				}
				return
			}
		}

		out, err := c.ExecCommand("app reload")
		if err != nil {
			s.handleClientErrLocked(err)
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

// StartOTAUpgrade uploads an .epu firmware package to the device via USB EPM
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
		report(3, "正在通过 USB EPM 连接设备...", "[OTA 升级] 建立 EPM 会话...")
		c, err := s.acquireClientLocked()
		if err != nil {
			report(0, "OTA 失败: "+err.Error(), "[OTA 升级] 连接 EPM 失败: "+err.Error())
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
			s.handleClientErrLocked(err)
			report(0, "上传 OTA 固件包失败", "[OTA 升级] 上传失败: "+err.Error())
			if onDone != nil {
				onDone(err)
			}
			return
		}

		report(60, "板端正在擦写非活动 A/B 槽并校验 CRC32（约 15~30 秒）...",
			"[OTA 升级] 上传完成，执行板端 `ota flash 1:/"+remotePath+"`...")
		out, err := c.ExecCommandTimeout("ota flash 1:/"+remotePath, 90000)
		if err != nil {
			s.handleClientErrLocked(err)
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
			s.closeClientLocked()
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
// `assets/<opID>/` (or `sd/assets/<opID>/`) over USB EPM, then invokes `prts reload`.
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
	sortOperatorPackEntries(entries)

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

		c, err := s.acquireClientLocked()
		if err != nil {
			finalErr = err
			report(0, "连接 ePass WebUSB 失败", "[干员推送] "+err.Error())
			return
		}

		prefix := "assets"
		if toSD {
			prefix = "sd/assets"
		}
		opRoot := prefix + "/" + opID
		_ = c.Mkdir(prefix)
		if err := c.Mkdir(opRoot); err != nil {
			s.handleClientErrLocked(err)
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
					s.handleClientErrLocked(err)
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
				s.handleClientErrLocked(err)
				finalErr = err
				report(0, "写入干员素材失败", "[干员推送] 写入 "+remoteFile+" 失败: "+err.Error())
				return
			}
			sentBase += int64(len(e.Data))
		}

		report(95, "正在热刷新板端干员目录 (prts reload)...", "[干员推送] 文件传输完成，执行 prts reload...")
		out, rerr := c.ExecCommandTimeout("prts reload", 12000)
		if rerr != nil {
			s.handleClientErrLocked(rerr)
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

		c, err := s.acquireClientLocked()
		if err != nil {
			finalErr = err
			if onProgress != nil {
				onProgress(0, "连接 ePass WebUSB 失败", "[干员卸载] "+err.Error())
			}
			return
		}

		if derr := c.DeletePath("assets/" + opID); derr != nil {
			s.handleClientErrLocked(derr)
		}
		if derr := c.DeletePath("sd/assets/" + opID); derr != nil {
			s.handleClientErrLocked(derr)
		}
		out, rerr := c.ExecCommandTimeout("prts reload", 8000)
		if rerr != nil {
			s.handleClientErrLocked(rerr)
		}
		if onProgress != nil {
			onProgress(100, fmt.Sprintf("已从设备卸载干员「%s」", opName),
				fmt.Sprintf("[干员卸载] 已移除 %s，prts reload: %s", opID, strings.TrimSpace(out)))
		}
	}()
	return nil
}

// ---------- Thread-safe EPM Device File Manager Operations ----------

// ListFiles lists directories and files on the connected EPM device at rawPath (1:/ or 0:/).
func (s *AppStoreService) ListFiles(rawPath string) (drive, displayPath string, sdMounted bool, entries []EPMFileEntry, err error) {
	drive, displayPath, _, err = NormalizeEPMFilePath(rawPath)
	if err != nil {
		return "", "", false, nil, err
	}

	err = s.withClient(func(c *EPMClient) error {
		if info, derr := c.DevInfo(); derr == nil && info != nil {
			sdMounted = info.SDMounted
			s.mu.Lock()
			s.devInfo.SDMounted = info.SDMounted
			s.devInfo.NANDFreeBytes = info.NANDFreeBytes
			s.devInfo.NANDTotalBytes = info.NANDTotalBytes
			s.devInfo.SDFreeBytes = info.SDFreeBytes
			s.devInfo.SDTotalBytes = info.SDTotalBytes
			s.mu.Unlock()
		} else {
			s.mu.Lock()
			sdMounted = s.devInfo.SDMounted
			s.mu.Unlock()
		}
		if drive == "0:" && !sdMounted {
			return &epmDeviceError{msg: "未检测到已挂载的 TF 卡 (0:/)"}
		}
		var lerr error
		entries, lerr = c.ListEntries(displayPath)
		return lerr
	})
	return drive, displayPath, sdMounted, entries, err
}

// UploadFile uploads data into targetPath (e.g. "1:/assets/test.txt" or "0:/dispimg/a.png").
func (s *AppStoreService) UploadFile(rawPath string, data []byte) (string, error) {
	_, displayPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return "", err
	}
	if IsProtectedEPMPath(displayPath) {
		return "", fmt.Errorf("受系统保护路径，禁止覆盖或写入: %s", displayPath)
	}

	err = s.withClient(func(c *EPMClient) error {
		if dir := path.Dir(epmRel); dir != "" && dir != "." && dir != "sd" {
			_ = c.Mkdir(dir)
		}
		return c.PutFile(epmRel, data)
	})
	if err != nil {
		return "", err
	}
	return displayPath, nil
}

// DownloadFile downloads a file from the device over EPM (automatically chunking files > 4 MiB).
func (s *AppStoreService) DownloadFile(rawPath string) (displayPath, fileName string, data []byte, err error) {
	_, displayPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return "", "", nil, err
	}
	if epmRel == "" || epmRel == "sd" {
		return "", "", nil, fmt.Errorf("不能下载根目录: %s", displayPath)
	}
	fileName = path.Base(displayPath)

	err = s.withClient(func(c *EPMClient) error {
		const maxSingleGet = 4 * 1024 * 1024
		if sz, isDir, serr := c.StatPath(epmRel); serr == nil {
			if isDir {
				return &epmDeviceError{msg: "不支持直接下载文件夹: " + displayPath}
			}
			if sz > maxSingleGet {
				var out bytes.Buffer
				const chunkSz = 2 * 1024 * 1024
				for off := uint64(0); off < sz; off += chunkSz {
					want := uint64(chunkSz)
					if off+want > sz {
						want = sz - off
					}
					part, gerr := c.GetFileRange(epmRel, off, want)
					if gerr != nil {
						return gerr
					}
					out.Write(part)
					if uint64(len(part)) < want {
						break
					}
				}
				data = out.Bytes()
				return nil
			}
		}
		var gerr error
		data, gerr = c.GetFile(epmRel)
		return gerr
	})
	if err != nil {
		return "", "", nil, err
	}
	return displayPath, fileName, data, nil
}

// Mkdir creates a directory (and missing parents) on the device over EPM.
func (s *AppStoreService) Mkdir(rawPath string) (string, error) {
	_, displayPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return "", err
	}
	if epmRel == "" || epmRel == "sd" {
		return "", fmt.Errorf("根目录已存在，请输入要创建的子目录名")
	}

	err = s.withClient(func(c *EPMClient) error {
		return c.Mkdir(epmRel)
	})
	if err != nil {
		return "", err
	}
	return displayPath, nil
}

// DeletePath deletes a file or directory on the device, refusing storage roots and system config files.
func (s *AppStoreService) DeletePath(rawPath string) (string, error) {
	_, displayPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return "", err
	}
	if IsProtectedEPMPath(displayPath) {
		return "", fmt.Errorf("受系统保护路径，禁止删除: %s", displayPath)
	}

	err = s.withClient(func(c *EPMClient) error {
		return c.DeletePath(epmRel)
	})
	if err != nil {
		return "", err
	}
	return displayPath, nil
}
