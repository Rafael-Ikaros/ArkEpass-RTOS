//go:build windows

package core

import (
	"fmt"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

const srcCopy = 0x00CC0020

var (
	modUser32            = syscall.NewLazyDLL("user32.dll")
	procGetSystemMetrics = modUser32.NewProc("GetSystemMetrics")
	modGdi32             = syscall.NewLazyDLL("gdi32.dll")
	procCreateCompatDC   = modGdi32.NewProc("CreateCompatibleDC")
	procSelectObject     = modGdi32.NewProc("SelectObject")
	procBitBlt           = modGdi32.NewProc("BitBlt")
	procDeleteDC         = modGdi32.NewProc("DeleteDC")
	procDeleteObject     = modGdi32.NewProc("DeleteObject")
	modComdlg32          = syscall.NewLazyDLL("comdlg32.dll")
	procGetOpenFileNameW = modComdlg32.NewProc("GetOpenFileNameW")
	procGetIpNetTable    = modIphlpapi.NewProc("GetIpNetTable")
)

type mibIpNetRow struct {
	Index       uint32
	PhysAddrLen uint32
	PhysAddr    [8]byte
	Addr        [4]byte
	Type        uint32
}

func readARPNeighborsPlatform() []arpNeighbor {
	var sz uint32
	_, _, _ = procGetIpNetTable.Call(0, uintptr(unsafe.Pointer(&sz)), 0)
	if sz < 4 || sz > 4*1024*1024 {
		return nil
	}
	buf := make([]byte, sz+256)
	bufLen := uint32(len(buf))
	r, _, _ := procGetIpNetTable.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&bufLen)), 0)
	if r != 0 {
		return nil
	}
	count := *(*uint32)(unsafe.Pointer(&buf[0]))
	rowSz := unsafe.Sizeof(mibIpNetRow{})
	out := make([]arpNeighbor, 0, count)
	for i := uint32(0); i < count; i++ {
		off := uintptr(4) + uintptr(i)*rowSz
		if off+rowSz > uintptr(len(buf)) {
			break
		}
		row := (*mibIpNetRow)(unsafe.Pointer(&buf[off]))
		// Only accept dynamic (3) and static (4) ARP entries with 6-byte Ethernet MACs.
		if (row.Type != 3 && row.Type != 4) || row.PhysAddrLen != 6 {
			continue
		}
		ip := net.IPv4(row.Addr[0], row.Addr[1], row.Addr[2], row.Addr[3])
		if !isUsableDeviceCandidateIP(ip) {
			continue
		}
		mac := normalizeMAC(fmt.Sprintf("%02x:%02x:%02x:%02x:%02x:%02x",
			row.PhysAddr[0], row.PhysAddr[1], row.PhysAddr[2],
			row.PhysAddr[3], row.PhysAddr[4], row.PhysAddr[5]))
		if mac == "" {
			continue
		}
		status := "dynamic"
		if row.Type == 4 {
			status = "static"
		}
		out = append(out, arpNeighbor{
			IP:     ip.String(),
			MAC:    mac,
			Iface:  fmt.Sprintf("if%d", row.Index),
			Status: status,
		})
	}
	return out
}

type rect struct {
	Left, Top, Right, Bottom int32
}

type openFileNameW struct {
	LStructSize       uint32
	HwndOwner         uintptr
	HInstance         uintptr
	LpstrFilter       *uint16
	LpstrCustomFilter *uint16
	NMaxCustFilter    uint32
	NFilterIndex      uint32
	LpstrFile         *uint16
	NMaxFile          uint32
	LpstrFileTitle    *uint16
	NMaxFileTitle     uint32
	LpstrInitialDir   *uint16
	LpstrTitle        *uint16
	Flags             uint32
	NFileOffset       uint16
	NFileExtension    uint16
	LpstrDefExt       *uint16
	LCustData         uintptr
	LpfnHook          uintptr
	LpTemplateName    *uint16
	PvReserved        unsafe.Pointer
	DwReserved        uint32
	FlagsEx           uint32
}

func openFileDialog(title, filter string) string {
	filterRunes := strings.ReplaceAll(filter, "|", "\x00") + "\x00\x00"
	filterUTF16 := syscall.StringToUTF16(filterRunes)
	titleUTF16, _ := syscall.UTF16PtrFromString(title)
	fileBuf := make([]uint16, 4096)

	ofn := openFileNameW{
		LStructSize: uint32(unsafe.Sizeof(openFileNameW{})),
		LpstrFilter: &filterUTF16[0],
		LpstrFile:   &fileBuf[0],
		NMaxFile:    uint32(len(fileBuf)),
		LpstrTitle:  titleUTF16,
		Flags:       0x00001000 | 0x00000800 | 0x00000008, // FILEMUSTEXIST | PATHMUSTEXIST | NOCHANGEDIR
	}
	r, _, _ := procGetOpenFileNameW.Call(uintptr(unsafe.Pointer(&ofn)))
	if r == 0 {
		return ""
	}
	return syscall.UTF16ToString(fileBuf)
}

func openURLInDefaultBrowser(rawURL string) {
	verb, _ := syscall.UTF16PtrFromString("open")
	target, _ := syscall.UTF16PtrFromString(rawURL)
	procShellExecuteW.Call(0, uintptr(unsafe.Pointer(verb)), uintptr(unsafe.Pointer(target)), 0, 0, 1)
}

// platformState holds Windows-only companion services and hardware flashing state.
// Embedded directly into AppState so existing Windows code/tests access fields seamlessly.
type platformState struct {
	castSvc     *CastService
	pcmonSvc    *PCMonService
	vddMgr      *VDDManager
	bambuBridge *BambuLANBridge

	felStatus FelDeviceStatus
	adbStatus ADBDeviceStatus
	mtpStatus MTPDeviceStatus
	adbBusy   bool

	// Batch preconfig (standard pass boards only: v0.2..v0.6)
	preBoardRev  uint8
	preScreen    uint8
	preSwapBR    bool
	preBootMode  uint8
	preUITheme   uint8
	preThemeID   string
	batchActive  bool
	batchWaiting bool
	batchOK      int
	batchFail    int
	batchStatus  string

	// SD writer
	usbDisks     []USBDisk
	selectedDisk int
}

func (a *AppState) initPlatform() {
	a.isAdmin = IsRunningAsAdmin()
	a.castSvc = NewCastService()
	a.pcmonSvc = NewPCMonService()
	a.vddMgr = NewVDDManager()
	a.bambuBridge = NewBambuLANBridge()
	a.preBoardRev = 3 // v0.6
	a.preScreen = 0   // laowu
	a.preSwapBR = DefaultSwapBRForScreen(a.preScreen)
	a.preBootMode = rfjBootQuickStart
	a.preUITheme = 1
	a.preThemeID = "prts"
	a.batchStatus = "待机：选好出厂配置后点击「启动批量自动连刷」即可插机即刷"
}

func (a *AppState) platformCapabilities() AppCapabilities {
	return AppCapabilities{
		Platform:    "windows",
		Mobile:      false,
		EPM:         true,
		OTA:         true,
		AppStore:    true,
		Operators:   true,
		WiFi:        true,
		Remote:      true,
		RNDIS:       true,
		CLI:         true,
		BambuCloud:  true,
		BambuBridge: true,
		FEL:         true,
		ADB:         true,
		SDWriter:    true,
		BatchFlash:  true,
		Cast:        true,
		PCMon:       true,
		VDD:         true,
		Tunnel:      true,
		SelfUpdate:  true,
		FileDialog:  true,
		FileUpload:  true,
	}
}

func (a *AppState) refreshAdbAsync(verbose bool) {
	go func() {
		a.mu.Lock()
		busy := a.busy || a.adbBusy
		prev := a.adbStatus
		a.mu.Unlock()
		if busy {
			return
		}
		var st ADBDeviceStatus
		if verbose {
			st = ProbeADBDevice()
		} else {
			st = ProbeADBPresence()
			if st.Connected && prev.Connected && prev.Path == st.Path && prev.Banner != "" {
				st.Banner = prev.Banner
			}
		}
		a.mu.Lock()
		a.adbStatus = st
		a.mu.Unlock()
		if verbose {
			if st.Connected {
				if st.Banner != "" {
					a.appendLog(fmt.Sprintf("[ADB] 检测到原厂 Android ADB 设备: %s（可一键踢入 FEL 免拆机刷机）", st.Banner))
				} else if st.Error != "" {
					a.appendLog("[ADB] 检测到 ADB 接口，但握手异常: " + st.Error)
				} else {
					a.appendLog("[ADB] 检测到 Android ADB 设备（可一键踢入 FEL）")
				}
			} else {
				a.appendLog("[ADB] 未检测到 Android ADB 设备")
			}
		}
	}()
}

func (a *AppState) refreshMtpAsync(verbose bool) {
	go func() {
		st := ProbeMTPDevice()
		a.mu.Lock()
		a.mtpStatus = st
		a.mu.Unlock()
		if verbose {
			if st.Connected {
				a.appendLog(fmt.Sprintf("[MTP] 检测到设备处于 USB MTP 模式: %s", st.Name))
			} else {
				a.appendLog("[MTP] 未检测到 USB MTP 设备")
			}
		}
	}()
}

func (a *AppState) refreshFelAsync(verbose bool) {
	go func() {
		a.mu.Lock()
		busy := a.busy
		a.mu.Unlock()
		if busy {
			return
		}
		st := ProbeFelDevice()
		a.mu.Lock()
		a.felStatus = st
		a.mu.Unlock()
		if verbose {
			if st.Connected {
				a.appendLog(fmt.Sprintf("已检测到 FEL 设备: %s | NAND: %s", st.SocName, st.NandInfo))
			} else {
				a.appendLog("未检测到 FEL 设备: " + st.RawError)
			}
		}
	}()
}

func (a *AppState) refreshDisksAsync(verbose bool) {
	go func() {
		disks, err := ListUSBDisks()
		a.mu.Lock()
		a.usbDisks = disks
		if a.selectedDisk >= len(disks) {
			a.selectedDisk = 0
		}
		a.mu.Unlock()
		if verbose {
			if err != nil {
				a.appendLog("刷新 USB 磁盘失败: " + err.Error())
			} else {
				a.appendLog(fmt.Sprintf("已发现 %d 个可移动 USB 磁盘。", len(disks)))
			}
		}
	}()
}

func (a *AppState) currentBatchOpts() FlashOptions {
	a.mu.Lock()
	defer a.mu.Unlock()
	scr := SanitizeScreenType(a.preScreen)
	tid := a.preThemeID
	if tid == "" {
		tid = "prts"
	}
	return FlashOptions{
		TurboRAM:     true,
		FactoryClean: true,
		Preconfig:    true,
		BoardRev:     a.preBoardRev,
		ScreenType:   scr,
		SwapBR:       DefaultSwapBRForScreen(scr),
		BootMode:     a.preBootMode,
		Brightness:   6,
		UITheme:      a.preUITheme,
		ThemeID:      tid,
	}
}

func (a *AppState) startBatchSingle() {
	a.mu.Lock()
	if a.busy || a.fwPkg == nil {
		a.mu.Unlock()
		return
	}
	pkg := a.fwPkg
	a.busy = true
	a.progressPct = 1
	a.progressStage = "正在执行单次预配置烧录..."
	a.mu.Unlock()

	opts := a.currentBatchOpts()
	a.appendLog(fmt.Sprintf("[批量预配置] 单次烧录: 主板=%s 屏幕=%s 红蓝反转=%v 开机=%s 主题=%s",
		BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode), opts.ThemeID))

	go func() {
		var detectedSerial string
		opts.OnSerialDetected = func(s string) { detectedSerial = s }
		err := a.prepareFlashThemePack(&opts)
		if err == nil {
			err = FlashSpinandOpts(pkg, opts, a.setProgress)
		}
		a.mu.Lock()
		a.busy = false
		if err != nil {
			a.batchFail++
			a.progressStage = "单次预配置烧录失败: " + err.Error()
			a.batchStatus = "上次烧录失败: " + err.Error()
		} else {
			a.batchOK++
			a.batchStatus = fmt.Sprintf("成功！已累计完成 %d 台。", a.batchOK)
		}
		a.mu.Unlock()
		if err != nil {
			a.appendLog("[错误] " + err.Error())
		} else if detectedSerial != "" {
			a.reportFelFlashTelemetry(detectedSerial, pkg, opts)
		}
		a.refreshFelAsync(false)
	}()
}

func (a *AppState) toggleBatchMode() {
	a.mu.Lock()
	if a.batchActive {
		a.batchActive = false
		a.batchWaiting = false
		a.batchStatus = fmt.Sprintf("已停止自动连刷（成功 %d / 失败 %d）", a.batchOK, a.batchFail)
		a.mu.Unlock()
		a.appendLog("[批量连刷] 已停止自动连刷。")
		return
	}
	if a.fwPkg == nil {
		a.mu.Unlock()
		a.appendLog("[批量连刷] 请先加载 .epu 通用固件包。")
		return
	}
	a.batchActive = true
	a.batchWaiting = false
	a.batchStatus = "等待接入下一台 FEL 设备（插机即自动开刷）..."
	a.mu.Unlock()
	a.appendLog("[批量连刷] 自动连刷模式已启动！")

	go func() {
		for {
			a.mu.Lock()
			active := a.batchActive
			busy := a.busy
			waiting := a.batchWaiting
			pkg := a.fwPkg
			a.mu.Unlock()
			if !active {
				return
			}
			if busy {
				time.Sleep(300 * time.Millisecond)
				continue
			}
			st := ProbeFelDevice()
			a.mu.Lock()
			a.felStatus = st
			a.mu.Unlock()

			if !st.Connected {
				if waiting {
					a.mu.Lock()
					a.batchWaiting = false
					a.batchStatus = "上一台已拔出，等待接入下一台 FEL 设备..."
					a.mu.Unlock()
				}
				time.Sleep(700 * time.Millisecond)
				continue
			}
			if waiting {
				time.Sleep(500 * time.Millisecond)
				continue
			}

			opts := a.currentBatchOpts()
			a.mu.Lock()
			a.busy = true
			a.progressPct = 2
			a.progressStage = "检测到新设备，自动烧录中..."
			a.batchStatus = fmt.Sprintf("正在自动烧录第 %d 台 (%s)...", a.batchOK+a.batchFail+1, st.SocName)
			a.mu.Unlock()

			var detectedSerial string
			opts.OnSerialDetected = func(s string) { detectedSerial = s }
			err := a.prepareFlashThemePack(&opts)
			if err == nil {
				err = FlashSpinandOpts(pkg, opts, a.setProgress)
			}
			a.mu.Lock()
			a.busy = false
			a.batchWaiting = true
			if err != nil {
				a.batchFail++
				a.progressStage = "失败: " + err.Error()
				a.batchStatus = fmt.Sprintf("失败（%s），请拔出后接入下一台...", err.Error())
			} else {
				a.batchOK++
				a.batchStatus = fmt.Sprintf("第 %d 台完成并重启！请拔出并接入下一台...", a.batchOK)
			}
			a.mu.Unlock()
			if err == nil && detectedSerial != "" {
				a.reportFelFlashTelemetry(detectedSerial, pkg, opts)
			}
			time.Sleep(1500 * time.Millisecond)
		}
	}()
}

func (a *AppState) onTargetIPChangedPlatform(ip string, changed bool) {
	if a.castSvc != nil {
		a.castSvc.SetTargetIP(ip)
	}
	if a.pcmonSvc != nil {
		a.pcmonSvc.SetTargetIP(ip)
		if changed {
			if pRun, _, _, _, _ := a.pcmonSvc.Snapshot(); pRun {
				a.pcmonSvc.Stop(nil)
				a.pcmonSvc.Start(func() {}, a.appendLog)
			}
		}
	}
}

func (a *AppState) onBambuConfigSyncedPlatform(cfg ParsedBambuConfig) {
	if a.bambuBridge == nil {
		return
	}
	if cfg.IP != "" && !cfg.CloudOnly {
		a.bambuBridge.SetDefaultPrinterIP(cfg.IP)
	}
	directCapable := a.isDirectRTSPSCapableDevice()
	snap := a.bambuBridge.Snapshot(a.getTargetIP())
	// Never auto-start the PC :6000 camera bridge for direct-RTSPS devices (B0.1 / 64 MiB F1C200s)
	// or when camera_host is empty; stop any redundant running bridge so it cannot contend for
	// X2D/H2D/X1C :322 camera sessions. Users can still start the bridge manually for 32 MiB boards.
	if directCapable || cfg.CameraHost == "" || cfg.CloudOnly || cfg.IP == "" {
		if snap.Running {
			a.bambuBridge.Stop(false, a.appendLog)
			if directCapable {
				a.appendLog("[拓竹局域网桥] 当前设备支持板端直连 RTSPS (:322)，已自动停止冗余的 PC 相机桥接")
			}
		}
		return
	}
	port := cfg.CameraPort
	if port <= 0 {
		port = 6000
	}
	if !snap.Running {
		if serr := a.bambuBridge.Start(cfg.IP, port, false, a.appendLog); serr == nil {
			a.appendLog(fmt.Sprintf("[拓竹局域网桥] 已根据设备配置自动启动 :%d → %s", port, cfg.IP))
		}
	}
}

func (a *AppState) onBambuDevicesRefreshedPlatform(devs []BambuDevice) {
	if a.bambuBridge == nil {
		return
	}
	for i := range devs {
		if devs[i].LANIP != "" {
			a.bambuBridge.SetDefaultPrinterIP(devs[i].LANIP)
		}
	}
}

func (a *AppState) onBambuBindPlatform(lanIP, camHost string, camPort int, cloudOnly bool) {
	if camHost != "" && lanIP != "" && !cloudOnly && a.bambuBridge != nil {
		snap := a.bambuBridge.Snapshot(a.getTargetIP())
		if !snap.Running || snap.PrinterIP != lanIP || snap.ListenPort != camPort {
			_ = a.bambuBridge.Start(lanIP, camPort, true, a.appendLog)
		}
	}
}

func (a *AppState) probeAllPlatform(verbose bool) {
	a.refreshFelAsync(verbose)
	a.refreshAdbAsync(verbose)
	a.refreshMtpAsync(verbose)
}

func (a *AppState) startPlatformMonitors(stopCh <-chan struct{}) {
	a.refreshFelAsync(false)
	a.refreshAdbAsync(false)
	a.refreshMtpAsync(false)
	a.refreshDisksAsync(false)
	if a.castSvc != nil {
		a.castSvc.RefreshSources()
	}
	if a.vddMgr != nil {
		go a.vddMgr.Probe()
	}
	go func() {
		time.Sleep(1200 * time.Millisecond)
		if a.bambuBridge != nil && !a.isDirectRTSPSCapableDevice() {
			if enabled, pip, port := a.bambuBridge.AutoStartConfig(); enabled && pip != "" {
				_ = a.bambuBridge.Start(pip, port, false, a.appendLog)
			}
		}
	}()
}

func (a *AppState) isBackgroundMonitorPaused() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.busy || a.batchActive
}

func (a *AppState) tickPlatformMonitors() {
	a.refreshFelAsync(false)
	a.refreshAdbAsync(false)
	a.refreshMtpAsync(false)
}

func (a *AppState) shutdownPlatform() {
	a.mu.Lock()
	a.batchActive = false
	a.mu.Unlock()
	if a.castSvc != nil {
		a.castSvc.Stop(nil)
	}
	if a.pcmonSvc != nil {
		a.pcmonSvc.Stop(nil)
	}
	if a.bambuBridge != nil {
		a.bambuBridge.Stop(false, nil)
	}
}

func (a *AppState) fillPlatformStateLocked(resp map[string]any) {
	disks := make([]map[string]any, 0, len(a.usbDisks))
	for _, d := range a.usbDisks {
		disks = append(disks, map[string]any{"label": d.Label(), "number": d.Number})
	}
	if sdMap, ok := resp["sd"].(map[string]any); ok {
		sdMap["disks"] = disks
		sdMap["selected"] = a.selectedDisk
	}

	_, epmDev, _, _, _ := a.appStore.Snapshot()
	directCapable := isDirectRTSPSCapableDevice(epmDev, a.rndis)
	brSnap := a.bambuBridge.Snapshot(a.targetIP)
	camHostStale := !directCapable && a.bambuDeviceCfg.Found && !a.bambuDeviceCfg.CloudOnly && a.bambuDeviceCfg.IP != "" &&
		brSnap.HostIP != "" && a.bambuDeviceCfg.CameraHost != "" && a.bambuDeviceCfg.CameraHost != brSnap.HostIP
	if bambuMap, ok := resp["bambu"].(map[string]any); ok {
		bambuMap["camera_host_stale"] = camHostStale
		bambuMap["bridge"] = brSnap
	}

	resp["fel"] = map[string]any{
		"connected":   a.felStatus.Connected,
		"soc":         a.felStatus.SocName,
		"raw_version": fmt.Sprintf("0x%08x", a.felStatus.ChipID),
		"nand":        a.felStatus.NandInfo,
		"err":         a.felStatus.RawError,
	}
	resp["adb"] = map[string]any{
		"connected": a.adbStatus.Connected,
		"count":     a.adbStatus.Count,
		"banner":    a.adbStatus.Banner,
		"err":       a.adbStatus.Error,
		"busy":      a.adbBusy,
	}
	resp["mtp"] = map[string]any{
		"connected": a.mtpStatus.Connected,
		"count":     a.mtpStatus.Count,
		"name":      a.mtpStatus.Name,
		"serial":    a.mtpStatus.Serial,
	}
	resp["batch"] = map[string]any{
		"pre_board_rev": a.preBoardRev,
		"pre_screen":    a.preScreen,
		"pre_swap_br":   a.preSwapBR,
		"pre_boot_mode": a.preBootMode,
		"pre_ui_theme":  a.preUITheme,
		"ui_theme":      a.preUITheme,
		"pre_theme_id":  a.preThemeID,
		"active":        a.batchActive,
		"ok":            a.batchOK,
		"fail":          a.batchFail,
		"status":        a.batchStatus,
	}
}

func (a *AppState) fillPlatformServicesState(resp map[string]any) {
	cRun, cCfg, cSrcs, _, cStat, cMode, cFPS, cKbps, _ := a.castSvc.Snapshot()
	vddSt, _ := a.vddMgr.Snapshot()
	pRun, pHz, pSent, pPkt, _ := a.pcmonSvc.Snapshot()
	xfelPath, libusbOK := FindXfel()
	zadigPath := FindZadig()

	resp["env"] = map[string]any{
		"xfel_ok":  xfelPath != "" && libusbOK,
		"zadig_ok": zadigPath != "",
	}
	resp["vdd"] = map[string]any{
		"installed": vddSt.Installed,
		"enabled":   vddSt.Enabled,
	}

	srcOut := make([]map[string]any, 0, len(cSrcs))
	for _, s := range cSrcs {
		srcOut = append(srcOut, map[string]any{"name": s.Label})
	}
	resp["cast"] = map[string]any{
		"running": cRun,
		"target":  a.castSvc.TargetAddr(),
		"status":  cStat,
		"mode":    cMode,
		"fps":     cFPS,
		"kbps":    cKbps,
		"sources": srcOut,
		"cfg": map[string]any{
			"source_idx":     cCfg.SourceIdx,
			"landscape":      cCfg.Landscape,
			"target_fps":     cCfg.TargetFPS,
			"use_h264":       cCfg.UseH264,
			"quality_preset": cCfg.QualityPreset,
			"show_cursor":    cCfg.ShowCursor,
			"auto_vdd":       cCfg.AutoVDD,
		},
	}
	resp["pcmon"] = map[string]any{
		"running":   pRun,
		"target":    a.pcmonSvc.TargetAddr(),
		"hz":        pHz,
		"sent":      pSent,
		"cpu_pct":   float64(pPkt.CPUPctX10) / 10.0,
		"gpu_pct":   float64(pPkt.GPUPctX10) / 10.0,
		"ram_used":  pPkt.RAMUsedMB,
		"ram_total": pPkt.RAMTotalMB,
	}
}

func (a *AppState) registerPlatformRoutes(mux *http.ServeMux) {
	// One-click ADB -> Allwinner FEL reboot (zero-disassembly)
	mux.HandleFunc("/api/adb/kick-fel", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.busy || a.adbBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他烧录或 ADB 操作，请稍候"})
			return
		}
		a.adbBusy = true
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.adbBusy = false
				a.mu.Unlock()
			}()
			a.appendLog("[ADB] 正在通过原生 WinUSB 发送 reboot:efex 踢入全志 FEL 模式...")
			msg, err := KickADBToFEL()
			if err != nil {
				a.appendLog("[ADB] 踢入 FEL 失败: " + err.Error())
				a.refreshAdbAsync(false)
				return
			}
			a.appendLog("[ADB] " + msg + "，等待 2~4 秒自动识别 FEL 设备...")
			a.mu.Lock()
			a.adbStatus = ADBDeviceStatus{}
			a.mu.Unlock()
			time.Sleep(2000 * time.Millisecond)
			a.refreshFelAsync(true)
			time.Sleep(2500 * time.Millisecond)
			a.refreshFelAsync(false)
			a.refreshAdbAsync(false)
		}()
		writeJSON(w, map[string]any{"message": "已发送 ADB reboot:efex，正在等待板子进入 FEL 模式..."})
	})

	// Unified firmware/bundle picker (.zip bundle, .epu/.epfw, or .img/.img.zip)
	mux.HandleFunc("/api/pkg/pick", func(w http.ResponseWriter, r *http.Request) {
		p := openFileDialog(
			"选择 ArkEPass 融合固件包 / 更新包 / TF卡镜像",
			"ArkEPass 全部固件与镜像 (*.zip;*.epu;*.epfw;*.img)|*.zip;*.epu;*.epfw;*.img|融合包/压缩镜像 (*.zip)|*.zip|板载固件 (*.epu;*.epfw)|*.epu;*.epfw|TF卡镜像 (*.img)|*.img|所有文件 (*.*)|*.*",
		)
		if p == "" {
			writeJSON(w, map[string]any{"ok": true})
			return
		}
		res, err := LoadUnifiedBundle(p)
		if err != nil {
			a.appendLog("固件包校验失败: " + err.Error())
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		summary := a.applyUnifiedBundle(res)
		a.appendLog("已导入: " + p + " -> " + summary)
		writeJSON(w, map[string]any{"message": summary + "：" + filepath.Base(p)})
	})

	// Flash & FEL endpoints
	mux.HandleFunc("/api/fel/probe", func(w http.ResponseWriter, r *http.Request) {
		a.refreshFelAsync(true)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/fel/reset", func(w http.ResponseWriter, r *http.Request) {
		go func() {
			xfel, ok := FindXfel()
			if xfel == "" || !ok {
				a.appendLog("未找到完整的 xfel.exe / libusb-1.0.dll")
				return
			}
			if _, err := runXfelHidden(xfel, "reset"); err != nil {
				a.appendLog("复位失败: " + err.Error())
			} else {
				a.appendLog("已发送 FEL 软件复位命令。")
			}
			a.refreshFelAsync(false)
		}()
		writeJSON(w, map[string]any{"message": "已发送复位命令"})
	})
	mux.HandleFunc("/api/flash/pick-fw", func(w http.ResponseWriter, r *http.Request) {
		p := openFileDialog("选择 ArkEPass 固件包 (.epu / .epfw)", "ArkEPass 固件 (*.epu;*.epfw)|*.epu;*.epfw|所有文件 (*.*)|*.*")
		if p == "" {
			writeJSON(w, map[string]any{"ok": true})
			return
		}
		pkg, err := LoadFirmwarePackage(p)
		a.mu.Lock()
		if err == nil {
			a.fwPkg = pkg
			a.fwErr = ""
		} else {
			a.fwPkg = nil
			a.fwErr = err.Error()
		}
		a.mu.Unlock()
		if err != nil {
			a.appendLog("固件校验失败: " + err.Error())
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.appendLog("已加载固件: " + p + " (" + pkg.Summary() + ")")
		writeJSON(w, map[string]any{"message": "已加载固件: " + filepath.Base(p)})
	})
	mux.HandleFunc("/api/flash/config", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			FactoryClean *bool   `json:"factory_clean"`
			TurboRAM     *bool   `json:"turbo_ram"`
			Preconfig    *bool   `json:"preconfig"`
			BoardRev     *uint8  `json:"board_rev"`
			ScreenType   *uint8  `json:"screen_type"`
			SwapBR       *bool   `json:"swap_br"`
			BootMode     *uint8  `json:"boot_mode"`
			UITheme      *uint8  `json:"ui_theme"`
			ThemeID      *string `json:"theme_id"`
		}
		readJSON(r, &req)
		a.mu.Lock()
		if req.FactoryClean != nil {
			a.factoryClean = *req.FactoryClean
		}
		if req.TurboRAM != nil {
			a.turboRAM = *req.TurboRAM
		}
		if req.Preconfig != nil {
			a.singlePreconfig = *req.Preconfig
		}
		if req.BoardRev != nil {
			a.singleBoardRev = *req.BoardRev
			if *req.BoardRev == 4 {
				a.singleScreen = 6 // B0.1 auto-pairs with LCD10
			} else if a.singleScreen == 6 {
				a.singleScreen = 0
			}
		}
		if req.ScreenType != nil {
			targetScr := SanitizeScreenType(*req.ScreenType)
			if a.singleBoardRev == 4 {
				targetScr = 6
			}
			a.singleScreen = targetScr
		}
		a.singleSwapBR = DefaultSwapBRForScreen(a.singleScreen)
		if req.BootMode != nil {
			a.singleBootMode = *req.BootMode
		}
		if req.ThemeID != nil || req.UITheme != nil {
			tid := ""
			if req.ThemeID != nil {
				tid = *req.ThemeID
			}
			resID, resIdx := resolveFlashThemeSelection(tid, req.UITheme)
			a.singleThemeID = resID
			a.singleUITheme = resIdx
		}
		a.mu.Unlock()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/flash/start", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.busy || a.fwPkg == nil {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先加载固件或等待当前任务结束"})
			return
		}
		pkg := a.fwPkg
		scr := SanitizeScreenType(a.singleScreen)
		tid := a.singleThemeID
		if tid == "" {
			tid = "prts"
		}
		opts := FlashOptions{
			TurboRAM:     a.turboRAM,
			FactoryClean: a.factoryClean,
			Preconfig:    a.singlePreconfig,
			BoardRev:     a.singleBoardRev,
			ScreenType:   scr,
			SwapBR:       DefaultSwapBRForScreen(scr),
			BootMode:     a.singleBootMode,
			Brightness:   6,
			UITheme:      a.singleUITheme,
			ThemeID:      tid,
		}
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备开始烧录 SPI-NAND..."
		a.mu.Unlock()
		if opts.Preconfig {
			a.appendLog(fmt.Sprintf("[单机预配置烧录] 主板=%s 屏幕=%s 红蓝反转=%v 开机=%s 主题=%s",
				BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode), opts.ThemeID))
		}
		go func() {
			var detectedSerial string
			opts.OnSerialDetected = func(s string) { detectedSerial = s }
			err := a.prepareFlashThemePack(&opts)
			if err == nil {
				err = FlashSpinandOpts(pkg, opts, a.setProgress)
			}
			a.mu.Lock()
			a.busy = false
			if err != nil {
				a.progressStage = "烧录失败: " + err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("[烧录失败] " + err.Error())
			} else if detectedSerial != "" {
				a.reportFelFlashTelemetry(detectedSerial, pkg, opts)
			}
			a.refreshFelAsync(false)
		}()
		writeJSON(w, map[string]any{"message": "已开始烧录 SPI-NAND..."})
	})

	// Batch preconfig (standard boards v0.2..v0.6 only; B0.1 excluded)
	mux.HandleFunc("/api/batch/config", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Rev        *uint8  `json:"pre_board_rev"`
			Screen     *uint8  `json:"pre_screen"`
			SwapBR     *bool   `json:"pre_swap_br"`
			BootMode   *uint8  `json:"pre_boot_mode"`
			PreUITheme *uint8  `json:"pre_ui_theme"`
			UITheme    *uint8  `json:"ui_theme"`
			PreThemeID *string `json:"pre_theme_id"`
			ThemeID    *string `json:"theme_id"`
		}
		readJSON(r, &req)
		a.mu.Lock()
		if req.Rev != nil && *req.Rev <= 3 {
			a.preBoardRev = *req.Rev
		}
		if req.Screen != nil && *req.Screen <= 5 {
			a.preScreen = SanitizeScreenType(*req.Screen)
		}
		a.preSwapBR = DefaultSwapBRForScreen(a.preScreen)
		if req.BootMode != nil {
			a.preBootMode = *req.BootMode
		}
		if req.PreThemeID != nil || req.ThemeID != nil || req.PreUITheme != nil || req.UITheme != nil {
			tid := ""
			if req.PreThemeID != nil {
				tid = *req.PreThemeID
			} else if req.ThemeID != nil {
				tid = *req.ThemeID
			}
			legacyIdx := req.PreUITheme
			if legacyIdx == nil {
				legacyIdx = req.UITheme
			}
			resID, resIdx := resolveFlashThemeSelection(tid, legacyIdx)
			a.preThemeID = resID
			a.preUITheme = resIdx
		}
		a.mu.Unlock()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/batch/toggle", func(w http.ResponseWriter, r *http.Request) {
		a.toggleBatchMode()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/batch/single", func(w http.ResponseWriter, r *http.Request) {
		a.startBatchSingle()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/batch/reset-count", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		a.batchOK, a.batchFail = 0, 0
		a.mu.Unlock()
		writeJSON(w, map[string]any{"message": "批量计数已清零"})
	})

	// SD card writer
	mux.HandleFunc("/api/sd/refresh", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Quiet bool `json:"quiet"` }
		readJSON(r, &req)
		a.refreshDisksAsync(!req.Quiet)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/sd/pick-img", func(w http.ResponseWriter, r *http.Request) {
		p := openFileDialog("选择 TF 卡冷启镜像 (.img / .img.zip)", "TF 卡镜像 (*.img;*.zip)|*.img;*.zip|所有文件 (*.*)|*.*")
		if p == "" {
			writeJSON(w, map[string]any{"ok": true})
			return
		}
		info, err := InspectSDImage(p)
		a.mu.Lock()
		if err == nil {
			a.sdImg = info
			a.sdErr = ""
		} else {
			a.sdImg = nil
			a.sdErr = err.Error()
		}
		a.mu.Unlock()
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.appendLog("已加载 TF 卡镜像: " + p)
		writeJSON(w, map[string]any{"message": "已加载镜像: " + filepath.Base(p)})
	})
	mux.HandleFunc("/api/sd/select", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Index int `json:"index"` }
		readJSON(r, &req)
		a.mu.Lock()
		a.selectedDisk = req.Index
		a.mu.Unlock()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/sd/elevate", func(w http.ResponseWriter, r *http.Request) {
		exe, err := os.Executable()
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		if err := ShellExecuteRunAs(exe, "--tab=flash"); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": "正在以管理员身份重启..."})
		go func() {
			time.Sleep(250 * time.Millisecond)
			if a.onQuit != nil {
				a.onQuit()
			}
		}()
	})
	mux.HandleFunc("/api/sd/write", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.busy || a.sdImg == nil || len(a.usbDisks) == 0 {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择镜像与目标磁盘"})
			return
		}
		img := a.sdImg
		disk := a.usbDisks[a.selectedDisk%len(a.usbDisks)]
		a.busy = true
		a.progressPct = 1
		a.progressStage = "正在写入 TF 卡..."
		a.mu.Unlock()
		go func() {
			err := WriteSDImageToDisk(img, disk, a.setProgress)
			a.mu.Lock()
			a.busy = false
			if err != nil {
				a.progressStage = "TF 卡写入失败: " + err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("[TF 卡失败] " + err.Error())
			}
		}()
		writeJSON(w, map[string]any{"message": "开始写入 TF 卡..."})
	})

	// Bambu LAN bridge & desktop file picker
	mux.HandleFunc("/api/bambu/bridge/start", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			PrinterIP  string `json:"printer_ip"`
			ListenPort int    `json:"listen_port"`
		}
		readJSON(r, &req)
		if req.ListenPort <= 0 {
			req.ListenPort = 6000
		}
		if err := a.bambuBridge.Start(req.PrinterIP, req.ListenPort, true, a.appendLog); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		snap := a.bambuBridge.Snapshot(a.getTargetIP())
		writeJSON(w, map[string]any{
			"message": fmt.Sprintf("局域网相机桥已启动 :%d → %s", snap.ListenPort, snap.PrinterIP),
			"bridge":  snap,
		})
	})
	mux.HandleFunc("/api/bambu/bridge/stop", func(w http.ResponseWriter, r *http.Request) {
		a.bambuBridge.Stop(true, a.appendLog)
		writeJSON(w, map[string]any{"message": "已停止局域网相机桥"})
	})
	mux.HandleFunc("/api/bambu/sync-bridge", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		cfg := a.bambuDeviceCfg
		sess := a.bambuSess
		a.mu.Unlock()
		if !cfg.Found || cfg.IP == "" {
			writeJSON(w, map[string]any{"error": "请先读取设备配置或绑定打印机"})
			return
		}
		snap := a.bambuBridge.Snapshot(a.getTargetIP())
		if snap.HostIP == "" {
			writeJSON(w, map[string]any{"error": "未能检测本机局域网 IP"})
			return
		}
		port := snap.ListenPort
		if port <= 0 {
			port = 6000
		}
		dev := BambuDevice{
			Serial:     cfg.Serial,
			Name:       cfg.PrinterName,
			AccessCode: cfg.AccessCode,
			LANIP:      cfg.IP,
		}
		txt := BuildBambuConfigTextWithCamera(sess, dev, cfg.IP, false, snap.HostIP, port)
		if !snap.Running || snap.PrinterIP != cfg.IP {
			_ = a.bambuBridge.Start(cfg.IP, port, true, a.appendLog)
		}
		go func() {
			if err := a.appStore.UploadBambuConfig([]byte(txt), a.appendLog); err != nil {
				a.appendLog("[拓竹同步] 写入失败: " + err.Error())
				return
			}
			_, _ = a.syncBambuFromDevice(false)
		}()
		writeJSON(w, map[string]any{"message": fmt.Sprintf("正在同步最新桥接地址 %s:%d 到设备...", snap.HostIP, port)})
	})
	mux.HandleFunc("/api/bambu/import-txt", func(w http.ResponseWriter, r *http.Request) {
		p := openFileDialog("选择本地 bambulab.txt", "拓竹配置 (*.txt)|*.txt|所有文件 (*.*)|*.*")
		if p == "" {
			writeJSON(w, map[string]any{"ok": true})
			return
		}
		raw, err := os.ReadFile(p)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		go func() {
			if err := a.appStore.UploadBambuConfig(raw, a.appendLog); err != nil {
				a.appendLog("[拓竹导入] 写入失败: " + err.Error())
				return
			}
			a.appendLog("[拓竹导入] 已写入 1:/assets/bambulab.txt")
		}()
		writeJSON(w, map[string]any{"message": "正在导入本地 bambulab.txt..."})
	})

	// Companion: Cast, VDD, PCMon
	mux.HandleFunc("/api/cast/refresh", func(w http.ResponseWriter, r *http.Request) {
		a.castSvc.RefreshSources()
		go a.vddMgr.Probe()
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/cast/config", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			SourceIdx     *int  `json:"source_idx"`
			Landscape     *bool `json:"landscape"`
			TargetFPS     *int  `json:"target_fps"`
			UseH264       *bool `json:"use_h264"`
			QualityPreset *int  `json:"quality_preset"`
			ShowCursor    *bool `json:"show_cursor"`
			AutoVDD       *bool `json:"auto_vdd"`
		}
		readJSON(r, &req)
		a.castSvc.UpdateCfg(func(cfg *CastConfig) {
			if req.SourceIdx != nil {
				cfg.SourceIdx = *req.SourceIdx
			}
			if req.Landscape != nil {
				cfg.Landscape = *req.Landscape
			}
			if req.TargetFPS != nil {
				cfg.TargetFPS = *req.TargetFPS
			}
			if req.UseH264 != nil {
				cfg.UseH264 = *req.UseH264
			}
			if req.QualityPreset != nil {
				cfg.QualityPreset = *req.QualityPreset
				cfg.BitrateK = BitrateForPreset(*req.QualityPreset)
			}
			if req.ShowCursor != nil {
				cfg.ShowCursor = *req.ShowCursor
			}
			if req.AutoVDD != nil {
				cfg.AutoVDD = *req.AutoVDD
			}
		})
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/cast/toggle", func(w http.ResponseWriter, r *http.Request) {
		run, cfg, _, _, _, _, _, _, _ := a.castSvc.Snapshot()
		if run {
			a.castSvc.Stop(a.appendLog)
			if cfg.AutoVDD {
				go func() {
					vst, _ := a.vddMgr.Snapshot()
					if vst.Installed && vst.Enabled && (vst.PnpOK || IsRunningAsAdmin()) {
						_ = a.vddMgr.SetEnabled(false, a.appendLog)
					}
				}()
			}
			writeJSON(w, map[string]any{"message": "已停止 USB 副屏投屏"})
		} else {
			go func() {
				if cfg.AutoVDD {
					vst, _ := a.vddMgr.Snapshot()
					if vst.Installed && !vst.Enabled && (vst.PnpOK || IsRunningAsAdmin()) {
						if err := a.vddMgr.SetEnabled(true, a.appendLog); err == nil {
							for i := 0; i < 6; i++ {
								time.Sleep(200 * time.Millisecond)
								a.castSvc.RefreshSources()
								_, _, srcs, _, _, _, _, _, _ := a.castSvc.Snapshot()
								if len(srcs) > 0 && srcs[0].Is1to1 {
									a.castSvc.UpdateCfg(func(c *CastConfig) { c.SourceIdx = 0 })
									break
								}
							}
						}
					}
				}
				a.castSvc.Start(func() {}, a.appendLog)
			}()
			writeJSON(w, map[string]any{"message": "已启动 USB 副屏投屏"})
		}
	})
	mux.HandleFunc("/api/vdd/install", func(w http.ResponseWriter, r *http.Request) {
		go func() {
			if err := a.vddMgr.Install(a.appendLog); err != nil {
				a.appendLog("[虚拟屏] 安装失败: " + err.Error())
			} else {
				a.castSvc.RefreshSources()
			}
		}()
		writeJSON(w, map[string]any{"message": "正在安装 MttVDD 虚拟扩展屏..."})
	})
	mux.HandleFunc("/api/vdd/toggle", func(w http.ResponseWriter, r *http.Request) {
		go func() {
			st, _ := a.vddMgr.Snapshot()
			if err := a.vddMgr.SetEnabled(!st.Enabled, a.appendLog); err != nil {
				a.appendLog("[虚拟屏] 切换失败: " + err.Error())
			} else {
				time.Sleep(800 * time.Millisecond)
				a.castSvc.RefreshSources()
			}
		}()
		writeJSON(w, map[string]any{"message": "正在切换虚拟屏状态..."})
	})
	mux.HandleFunc("/api/pcmon/hz", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Hz int `json:"hz"` }
		readJSON(r, &req)
		a.pcmonSvc.SetHz(req.Hz)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/pcmon/toggle", func(w http.ResponseWriter, r *http.Request) {
		run, _, _, _, _ := a.pcmonSvc.Snapshot()
		if run {
			a.pcmonSvc.Stop(a.appendLog)
			writeJSON(w, map[string]any{"message": "已停止性能推送"})
		} else {
			a.pcmonSvc.Start(func() {}, a.appendLog)
			writeJSON(w, map[string]any{"message": "已启动电脑性能推送"})
		}
	})
	mux.HandleFunc("/api/mtp/open-explorer", func(w http.ResponseWriter, r *http.Request) {
		openURLInDefaultBrowser("shell:MyComputerFolder")
		a.appendLog("[MTP] 已打开 Windows「此电脑」以便浏览 MTP 设备存储")
		writeJSON(w, map[string]any{"ok": true, "message": "已打开「此电脑」，请双击 ArkEPass MTP 便携设备浏览文件"})
	})
	mux.HandleFunc("/api/tools/zadig", func(w http.ResponseWriter, r *http.Request) {
		z := FindZadig()
		if z == "" {
			writeJSON(w, map[string]any{"error": "未找到 Drivers\\zadig-2.9.exe"})
			return
		}
		if err := ShellExecuteRunAs(z, ""); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.appendLog("已以管理员权限启动 Zadig: " + z)
		writeJSON(w, map[string]any{"message": "已启动 Zadig"})
	})
	mux.HandleFunc("/api/update/self-update", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		a.mu.Lock()
		busy := a.busy
		a.mu.Unlock()
		if busy {
			writeJSON(w, map[string]any{"error": "当前有烧录或写卡任务正在进行，请完成后再更新工具箱"})
			return
		}
		exePath, err := os.Executable()
		if err != nil || exePath == "" {
			writeJSON(w, map[string]any{"error": "无法定位当前程序路径"})
			return
		}
		if err := a.updater.DownloadToolboxUpdateAsync(exePath, a.relaunchAfterSelfUpdate, a.appendLog); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": "开始下载新版工具箱并校验 SHA-256，完成后将自动重启..."})
	})
}
