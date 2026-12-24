package main

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

// Zero-UAC Windows CCD (Connecting and Configuring Displays) & ChangeDisplaySettingsExW
// attach/detach manager for verified Root\MttVDD virtual displays.
// Once MttVDD is installed (one-time admin install), attaching and detaching the virtual
// monitor from the Windows desktop requires NO administrator privileges and NO UAC prompt.

var (
	procEnumDisplayDevicesW      = modUser32.NewProc("EnumDisplayDevicesW")
	procEnumDisplaySettingsExW   = modUser32.NewProc("EnumDisplaySettingsExW")
	procChangeDisplaySettingsExW = modUser32.NewProc("ChangeDisplaySettingsExW")
	procGetDisplayCfgBufSizes    = modUser32.NewProc("GetDisplayConfigBufferSizes")
	procQueryDisplayConfig       = modUser32.NewProc("QueryDisplayConfig")
	procSetDisplayConfig         = modUser32.NewProc("SetDisplayConfig")
	procDisplayCfgGetDeviceInfo  = modUser32.NewProc("DisplayConfigGetDeviceInfo")
)

const (
	hkeyLocalMachine = uintptr(0x80000002)
	regKeyRead       = uintptr(0x20019)

	dispFlagAttachedToDesktop = 0x1
	dispFlagPrimaryDevice     = 0x4

	dmPosition           = 0x00000020
	dmDisplayOrientation = 0x00000080
	dmPelsWidth          = 0x00080000
	dmPelsHeight         = 0x00100000
	dmDisplayFrequency   = 0x00400000

	cdsUpdateRegistry = 0x00000001
	enumCurrentMode   = ^uint32(0)

	qdcAllPaths = 0x00000001

	sdcTopologySupplied          = 0x00000010
	sdcUseSuppliedDisplayConfig  = 0x00000020
	sdcApply                     = 0x00000080
	sdcSaveToDatabase            = 0x00000200
	sdcAllowChanges              = 0x00000400
	sdcAllowPathOrderChanges     = 0x00002000

	dispCfgModeSource = 1
	dispCfgGetSrcName = 1
	dispCfgGetTgtName = 2
	dispCfgPathActive = 1
)

// Win32 DISPLAY_DEVICEW (840 bytes)
type vddDisplayDeviceW struct {
	Size   uint32
	Name   [32]uint16
	Desc   [128]uint16
	Flags  uint32
	ID     [128]uint16
	Key    [128]uint16
}

// Win32 DEVMODEW (220 bytes)
type vddDevModeW struct {
	Name                   [32]uint16
	Spec, Ver, Size, Extra uint16
	Fields                 uint32
	X, Y                   int32
	Rotate, Fixed          uint32
	Padding                [76]byte
	Bpp, W, H, Flags, Hz   uint32
	Tail                   [32]byte
}

// Win32 CCD structs (exact binary ABI sizes: path=72, mode=64, srcName=84, tgtName=420)
type ccdLUID struct{ Lo, Hi uint32 }

type ccdPathSource struct {
	Adapter     ccdLUID
	ID          uint32
	ModeIdx     uint32
	StatusFlags uint32
}

type ccdPathTarget struct {
	Adapter     ccdLUID
	ID          uint32
	ModeIdx     uint32
	Tech        uint32
	Rotation    uint32
	Scaling     uint32
	RateNum     uint32
	RateDen     uint32
	ScanOrder   uint32
	Available   uint32
	StatusFlags uint32
}

type ccdPathInfo struct {
	Source ccdPathSource
	Target ccdPathTarget
	Flags  uint32
}

type ccdModeInfo struct {
	Type    uint32
	ID      uint32
	Adapter ccdLUID
	Value   [12]uint32
}

type ccdDevInfoHeader struct {
	Type    uint32
	Size    uint32
	Adapter ccdLUID
	ID      uint32
}

type ccdSrcDeviceName struct {
	Header ccdDevInfoHeader
	Name   [32]uint16
}

type ccdTgtDeviceName struct {
	Header   ccdDevInfoHeader
	Extra    [4]uint32
	Friendly [64]uint16
	Path     [128]uint16
}

// Persisted virtual monitor geometry so re-attaching restores exact position/rotation.
type vddScreenLayout struct {
	X      int32  `json:"x"`
	Y      int32  `json:"y"`
	W      uint32 `json:"w"`
	H      uint32 `json:"h"`
	Rotate uint32 `json:"rotate"`
	Hz     uint32 `json:"hz"`
}

var vddCCDLock sync.Mutex

func vddLayoutPath() string {
	return filepath.Join(exeDir(), "vdd_layout.json")
}

func sanitizeVDDLayout(m vddScreenLayout, fallbackEdge int32) vddScreenLayout {
	if m.W == 0 || m.H == 0 || m.W > 4096 || m.H > 4096 {
		return vddScreenLayout{X: fallbackEdge, Y: 0, W: 640, H: 360, Rotate: 0, Hz: 60}
	}
	if m.Rotate > 3 {
		m.Rotate = 0
	}
	if m.Hz < 30 || m.Hz > 240 {
		m.Hz = 60
	}
	return m
}

func isMttVDDTargetPath(devPath string) bool {
	u := strings.ToUpper(devPath)
	return strings.Contains(u, "#MTT1337#") || strings.Contains(u, "MTTVDD")
}

func readRegStringHKLM(subKey, valueName string) (string, bool) {
	kPtr, err := syscall.UTF16PtrFromString(subKey)
	if err != nil {
		return "", false
	}
	var hKey uintptr
	r, _, _ := procRegOpenKeyExW.Call(hkeyLocalMachine, uintptr(unsafe.Pointer(kPtr)), 0, regKeyRead, uintptr(unsafe.Pointer(&hKey)))
	if r != 0 {
		return "", false
	}
	defer procRegCloseKey.Call(hKey)

	vPtr, err := syscall.UTF16PtrFromString(valueName)
	if err != nil {
		return "", false
	}
	var typ uint32
	var buf [256]uint16
	size := uint32(len(buf) * 2)
	r, _, _ = procRegQueryValueExW.Call(hKey, uintptr(unsafe.Pointer(vPtr)), 0, uintptr(unsafe.Pointer(&typ)), uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&size)))
	if r != 0 || size < 2 {
		return "", false
	}
	n := int(size / 2)
	if n > len(buf) {
		n = len(buf)
	}
	return syscall.UTF16ToString(buf[:n]), true
}

func vddQueryModeW(devName string, modeNum uint32) (vddDevModeW, bool) {
	var m vddDevModeW
	m.Size = uint16(unsafe.Sizeof(m))
	kPtr, err := syscall.UTF16PtrFromString(devName)
	if err != nil {
		return m, false
	}
	ok, _, _ := procEnumDisplaySettingsExW.Call(uintptr(unsafe.Pointer(kPtr)), uintptr(modeNum), uintptr(unsafe.Pointer(&m)), 0)
	return m, ok != 0
}

func vddApplyModeW(devName string, m vddDevModeW) error {
	kPtr, err := syscall.UTF16PtrFromString(devName)
	if err != nil {
		return err
	}
	m.Size = uint16(unsafe.Sizeof(m))
	m.Extra = 0
	r, _, _ := procChangeDisplaySettingsExW.Call(uintptr(unsafe.Pointer(kPtr)), uintptr(unsafe.Pointer(&m)), 0, cdsUpdateRegistry, 0)
	if int32(r) != 0 {
		return fmt.Errorf("ChangeDisplaySettingsExW 返回 %d", int32(r))
	}
	return nil
}

func vddMatchesInstance(d vddDisplayDeviceW, instanceID string) bool {
	if instanceID == "" {
		return false
	}
	if strings.EqualFold(syscall.UTF16ToString(d.ID[:]), instanceID) {
		return true
	}
	desc := strings.ToLower(syscall.UTF16ToString(d.Desc[:]))
	if !strings.Contains(desc, "virtual display") && !strings.Contains(desc, "mttvdd") {
		return false
	}
	guid, ok := readRegStringHKLM(`SYSTEM\CurrentControlSet\Enum\`+instanceID+`\Device Parameters`, "VideoID")
	if ok && len(guid) > 30 && strings.Contains(strings.ToUpper(syscall.UTF16ToString(d.Key[:])), strings.ToUpper(guid)) {
		return true
	}
	return false
}

func findMttVDDDisplay(instanceID string) (dev vddDisplayDeviceW, rightEdge int32, found bool) {
	if instanceID == "" {
		return
	}
	for i := 0; i < 128; i++ {
		var d vddDisplayDeviceW
		d.Size = uint32(unsafe.Sizeof(d))
		r, _, _ := procEnumDisplayDevicesW.Call(0, uintptr(i), uintptr(unsafe.Pointer(&d)), 0)
		if r == 0 {
			break
		}
		if vddMatchesInstance(d, instanceID) {
			dev = d
			found = true
			continue
		}
		if d.Flags&dispFlagAttachedToDesktop != 0 {
			if m, ok := vddQueryModeW(syscall.UTF16ToString(d.Name[:]), enumCurrentMode); ok {
				if edge := m.X + int32(m.W); edge > rightEdge {
					rightEdge = edge
				}
			}
		}
	}
	return
}

func vddIsDesktopAttached(instanceID string) (attached bool, found bool) {
	dev, _, ok := findMttVDDDisplay(instanceID)
	if !ok {
		return false, false
	}
	return (dev.Flags & dispFlagAttachedToDesktop) != 0, true
}

func ccdLookupNames(adapter ccdLUID, srcID, tgtID uint32) (srcName, tgtPath string) {
	var s ccdSrcDeviceName
	s.Header = ccdDevInfoHeader{Type: dispCfgGetSrcName, Size: uint32(unsafe.Sizeof(s)), Adapter: adapter, ID: srcID}
	procDisplayCfgGetDeviceInfo.Call(uintptr(unsafe.Pointer(&s)))

	var t ccdTgtDeviceName
	t.Header = ccdDevInfoHeader{Type: dispCfgGetTgtName, Size: uint32(unsafe.Sizeof(t)), Adapter: adapter, ID: tgtID}
	procDisplayCfgGetDeviceInfo.Call(uintptr(unsafe.Pointer(&t)))

	return syscall.UTF16ToString(s.Name[:]), syscall.UTF16ToString(t.Path[:])
}

func ccdQueryAllPaths() ([]ccdPathInfo, []ccdModeInfo, error) {
	var n, m uint32
	r, _, _ := procGetDisplayCfgBufSizes.Call(qdcAllPaths, uintptr(unsafe.Pointer(&n)), uintptr(unsafe.Pointer(&m)))
	if r != 0 || n == 0 || m == 0 {
		return nil, nil, fmt.Errorf("GetDisplayConfigBufferSizes 失败 %d", r)
	}
	ps := make([]ccdPathInfo, n)
	ms := make([]ccdModeInfo, m+1)
	r, _, _ = procQueryDisplayConfig.Call(
		qdcAllPaths,
		uintptr(unsafe.Pointer(&n)), uintptr(unsafe.Pointer(&ps[0])),
		uintptr(unsafe.Pointer(&m)), uintptr(unsafe.Pointer(&ms[0])),
		0,
	)
	if r != 0 {
		return nil, nil, fmt.Errorf("QueryDisplayConfig 失败 %d", r)
	}
	return ps[:n], ms[:m], nil
}

func ccdAttachPath(devName string, layout vddScreenLayout) error {
	ps, ms, err := ccdQueryAllPaths()
	if err != nil {
		return err
	}
	var active []ccdPathInfo
	var extra ccdPathInfo
	for _, p := range ps {
		if p.Flags&dispCfgPathActive != 0 {
			active = append(active, p)
			continue
		}
		if p.Target.Available == 0 {
			continue
		}
		src, dst := ccdLookupNames(p.Source.Adapter, p.Source.ID, p.Target.ID)
		if strings.EqualFold(src, devName) && isMttVDDTargetPath(dst) {
			extra = p
		}
	}
	if len(active) == 0 || extra.Target.Available == 0 {
		return fmt.Errorf("未找到匹配的 MttVDD 副屏 CCD 路径")
	}

	extra.Flags = dispCfgPathActive
	extra.Source.ModeIdx = uint32(len(ms))
	extra.Target.ModeIdx = ^uint32(0)
	extra.Target.RateNum = layout.Hz
	extra.Target.RateDen = 1
	extra.Target.Rotation = 1 + layout.Rotate

	ms = append(ms, ccdModeInfo{
		Type:    dispCfgModeSource,
		ID:      extra.Source.ID,
		Adapter: extra.Source.Adapter,
		Value:   [12]uint32{layout.W, layout.H, 4, uint32(layout.X), uint32(layout.Y)},
	})
	active = append(active, extra)

	r, _, _ := procSetDisplayConfig.Call(
		uintptr(len(active)), uintptr(unsafe.Pointer(&active[0])),
		uintptr(len(ms)), uintptr(unsafe.Pointer(&ms[0])),
		sdcUseSuppliedDisplayConfig|sdcApply|sdcSaveToDatabase|sdcAllowChanges,
	)
	if r == 0 {
		return nil
	}
	for i := range active {
		active[i].Source.ModeIdx = ^uint32(0)
		active[i].Target.ModeIdx = ^uint32(0)
	}
	r, _, _ = procSetDisplayConfig.Call(
		uintptr(len(active)), uintptr(unsafe.Pointer(&active[0])),
		0, 0,
		sdcTopologySupplied|sdcApply|sdcAllowPathOrderChanges,
	)
	if r != 0 {
		return fmt.Errorf("SetDisplayConfig 附加副屏失败 %d", r)
	}
	return nil
}

func ccdDetachPath(devName string) error {
	ps, _, err := ccdQueryAllPaths()
	if err != nil {
		return err
	}
	var kept []ccdPathInfo
	removed := false
	for _, p := range ps {
		if p.Flags&dispCfgPathActive == 0 {
			continue
		}
		src, dst := ccdLookupNames(p.Source.Adapter, p.Source.ID, p.Target.ID)
		if strings.EqualFold(src, devName) && isMttVDDTargetPath(dst) {
			removed = true
			continue
		}
		p.Source.ModeIdx = ^uint32(0)
		p.Target.ModeIdx = ^uint32(0)
		kept = append(kept, p)
	}
	if !removed || len(kept) == 0 {
		return fmt.Errorf("未找到可分离的 MttVDD 活动路径")
	}
	r, _, _ := procSetDisplayConfig.Call(
		uintptr(len(kept)), uintptr(unsafe.Pointer(&kept[0])),
		0, 0,
		sdcTopologySupplied|sdcApply|sdcAllowPathOrderChanges,
	)
	if r != 0 {
		return fmt.Errorf("SetDisplayConfig 分离副屏失败 %d", r)
	}
	return nil
}

// vddSwitchScreenCCD attaches or detaches the verified Root\MttVDD display without UAC.
func vddSwitchScreenCCD(instanceID string, attach bool) error {
	vddCCDLock.Lock()
	defer vddCCDLock.Unlock()

	dev, rightEdge, ok := findMttVDDDisplay(instanceID)
	if !ok {
		if !attach {
			return nil
		}
		return fmt.Errorf("未在显示拓扑中找到 MttVDD 虚拟屏 (%s)", instanceID)
	}
	devName := syscall.UTF16ToString(dev.Name[:])
	currentlyAttached := (dev.Flags & dispFlagAttachedToDesktop) != 0
	if currentlyAttached == attach {
		return nil
	}
	// Safety rail: NEVER detach or alter the primary display!
	if dev.Flags&dispFlagPrimaryDevice != 0 || rightEdge <= 0 {
		return fmt.Errorf("安全保护：拒绝操作主显示器 (%s)", devName)
	}

	layoutFile := vddLayoutPath()
	const posFields = dmPosition | dmPelsWidth | dmPelsHeight

	if !attach {
		if m, valid := vddQueryModeW(devName, enumCurrentMode); valid && m.W > 0 && m.H > 0 {
			saved := sanitizeVDDLayout(vddScreenLayout{
				X: m.X, Y: m.Y, W: m.W, H: m.H, Rotate: m.Rotate, Hz: m.Hz,
			}, rightEdge)
			if b, err := json.Marshal(saved); err == nil {
				_ = os.WriteFile(layoutFile, b, 0600)
			}
		}
		if err := vddApplyModeW(devName, vddDevModeW{Fields: posFields}); err == nil {
			return nil
		}
		return ccdDetachPath(devName)
	}

	var saved vddScreenLayout
	if b, err := os.ReadFile(layoutFile); err == nil {
		_ = json.Unmarshal(b, &saved)
	}
	layout := sanitizeVDDLayout(saved, rightEdge)
	mode := vddDevModeW{
		Fields: posFields | dmDisplayFrequency | dmDisplayOrientation,
		X:      layout.X,
		Y:      layout.Y,
		W:      layout.W,
		H:      layout.H,
		Rotate: layout.Rotate,
		Hz:     layout.Hz,
	}
	if err := vddApplyModeW(devName, mode); err == nil {
		return nil
	}
	return ccdAttachPath(devName, layout)
}
