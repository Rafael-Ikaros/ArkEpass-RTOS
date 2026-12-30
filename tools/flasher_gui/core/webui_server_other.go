//go:build !windows

package core

import (
	"fmt"
	"net/http"
	"os"
	"os/exec"
	"runtime"
	"strings"
	"time"
)

func readARPNeighborsPlatform() []arpNeighbor {
	data, err := os.ReadFile("/proc/net/arp")
	if err != nil || len(data) == 0 {
		return nil
	}
	return parseARPTable(string(data))
}

func openURLInDefaultBrowser(rawURL string) {
	u := strings.TrimSpace(rawURL)
	if u == "" || runtime.GOOS == "android" || runtime.GOOS == "ios" {
		return
	}
	var bin string
	switch runtime.GOOS {
	case "darwin":
		bin = "open"
	case "linux":
		bin = "xdg-open"
	default:
		return
	}
	cmd := exec.Command(bin, u)
	_ = cmd.Start()
}

type platformState struct {
	felStatus FELDeviceStatus
}

func (a *AppState) initPlatform() {}

func (a *AppState) platformCapabilities() AppCapabilities {
	isMobile := runtime.GOOS == "android" || runtime.GOOS == "ios"
	return AppCapabilities{
		Platform:    runtime.GOOS,
		Mobile:      isMobile,
		EPM:         true,
		OTA:         true,
		AppStore:    true,
		Operators:   true,
		WiFi:        true,
		Remote:      true,
		RNDIS:       !isMobile,
		CLI:         !isMobile,
		BambuCloud:  true,
		BambuBridge: false,
		FEL:         HasFELTransportOpener(),
		ADB:         false,
		SDWriter:    false,
		BatchFlash:  false,
		Cast:        false,
		PCMon:       false,
		VDD:         false,
		Tunnel:      !isMobile,
		SelfUpdate:  a.installAPKFn != nil,
		FileDialog:  false,
		FileUpload:  true,
	}
}

func (a *AppState) refreshFelAsync(verbose bool) {
	if !HasFELTransportOpener() {
		return
	}
	go func() {
		a.mu.Lock()
		busy := a.busy
		a.mu.Unlock()
		if busy {
			return
		}
		st := ProbeFELViaTransport()
		a.mu.Lock()
		a.felStatus = st
		a.mu.Unlock()
		if verbose {
			if st.Connected {
				a.appendLog(fmt.Sprintf("[OTG FEL] 已检测到全志 FEL 设备: %s (0x%08X)", st.SocName, st.ChipID))
			} else if st.RawError != "" {
				a.appendLog("[OTG FEL] " + st.RawError)
			}
		}
	}()
}

func (a *AppState) onTargetIPChangedPlatform(ip string, changed bool) {}

func (a *AppState) onBambuConfigSyncedPlatform(cfg ParsedBambuConfig) {}

func (a *AppState) onBambuDevicesRefreshedPlatform(devs []BambuDevice) {}

func (a *AppState) onBambuBindPlatform(lanIP, camHost string, camPort int, cloudOnly bool) {}

func (a *AppState) probeAllPlatform(verbose bool) {
	a.refreshFelAsync(verbose)
}

func (a *AppState) startPlatformMonitors(stopCh <-chan struct{}) {
	a.refreshFelAsync(false)
}

func (a *AppState) isBackgroundMonitorPaused() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.busy
}

func (a *AppState) tickPlatformMonitors() {
	a.refreshFelAsync(false)
}

func (a *AppState) shutdownPlatform() {}

func (a *AppState) fillPlatformStateLocked(resp map[string]any) {
	if HasFELTransportOpener() {
		resp["fel"] = map[string]any{
			"connected":   a.felStatus.Connected,
			"soc":         a.felStatus.SocName,
			"raw_version": fmt.Sprintf("0x%08x", a.felStatus.ChipID),
			"nand":        a.felStatus.NandInfo,
			"err":         a.felStatus.RawError,
		}
	} else {
		resp["fel"] = map[string]any{
			"connected":   false,
			"soc":         "",
			"raw_version": "",
			"nand":        "",
			"err":         "当前平台不支持 FEL 底层线刷",
		}
	}
	resp["adb"] = map[string]any{
		"connected": false,
		"count":     0,
		"banner":    "",
		"err":       "",
		"busy":      false,
	}
	mtp := ProbeMTPDevice()
	resp["mtp"] = map[string]any{
		"connected": mtp.Connected,
		"count":     mtp.Count,
		"name":      mtp.Name,
		"serial":    mtp.Serial,
	}
	resp["batch"] = map[string]any{
		"pre_board_rev": 3,
		"pre_screen":    0,
		"pre_swap_br":   DefaultSwapBRForScreen(0),
		"pre_boot_mode": rfjBootQuickStart,
		"pre_theme_id":  "prts",
		"active":        false,
		"ok":            0,
		"fail":          0,
		"status":        "仅 Windows 桌面端支持批量线刷",
	}
}

func (a *AppState) fillPlatformServicesState(resp map[string]any) {
	resp["env"] = map[string]any{
		"xfel_ok":  false,
		"zadig_ok": false,
	}
	resp["vdd"] = map[string]any{
		"installed": false,
		"enabled":   false,
	}
	resp["cast"] = map[string]any{
		"running": false,
		"target":  "",
		"status":  "仅 Windows 桌面端支持副屏投屏",
		"mode":    "",
		"fps":     0,
		"kbps":    0,
		"sources": []map[string]any{},
		"cfg":     map[string]any{},
	}
	resp["pcmon"] = map[string]any{
		"running":   false,
		"target":    "",
		"hz":        0,
		"sent":      0,
		"cpu_pct":   0,
		"gpu_pct":   0,
		"ram_used":  0,
		"ram_total": 0,
	}
}

func (a *AppState) registerPlatformRoutes(mux *http.ServeMux) {
	unsupported := func(msg string) http.HandlerFunc {
		return func(w http.ResponseWriter, r *http.Request) {
			writeJSON(w, map[string]any{"error": msg})
		}
	}
	mux.HandleFunc("/api/pkg/pick", unsupported("当前平台请通过文件上传选择固件包"))
	mux.HandleFunc("/api/flash/pick-fw", unsupported("当前平台请通过文件上传选择固件"))
	mux.HandleFunc("/api/fel/probe", func(w http.ResponseWriter, r *http.Request) {
		if !HasFELTransportOpener() {
			writeJSON(w, map[string]any{"error": "当前平台未注册 USB OTG FEL 驱动"})
			return
		}
		a.refreshFelAsync(true)
		writeJSON(w, map[string]any{"ok": true, "message": "正在探测 USB OTG FEL 设备..."})
	})
	mux.HandleFunc("/api/fel/reset", func(w http.ResponseWriter, r *http.Request) {
		if !HasFELTransportOpener() {
			writeJSON(w, map[string]any{"error": "当前平台未注册 USB OTG FEL 驱动"})
			return
		}
		go func() {
			if err := ResetViaFELTransport(); err != nil {
				a.appendLog("[OTG FEL] 软件复位失败: " + err.Error())
			} else {
				a.appendLog("[OTG FEL] 已发送软件复位命令。")
			}
			time.Sleep(500 * time.Millisecond)
			a.refreshFelAsync(false)
		}()
		writeJSON(w, map[string]any{"ok": true, "message": "已发送 FEL 软件复位命令"})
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
				a.singleScreen = 6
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
		if !HasFELTransportOpener() {
			writeJSON(w, map[string]any{"error": "当前平台不支持 FEL 底层线刷，请使用免拆机 A/B OTA"})
			return
		}
		a.mu.Lock()
		if a.busy || a.fwPkg == nil {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择或下载 .epu 固件包，或等待当前任务结束"})
			return
		}
		pkg := a.fwPkg
		scr := SanitizeScreenType(a.singleScreen)
		tid := a.singleThemeID
		if tid == "" {
			tid = "prts"
		}
		opts := FlashOptions{
			TurboRAM:     true,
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
		a.progressStage = "准备启动 USB OTG FEL 极速烧录..."
		a.mu.Unlock()

		go func() {
			var detectedSerial string
			opts.OnSerialDetected = func(s string) { detectedSerial = s }
			err := a.prepareFlashThemePack(&opts)
			if err == nil {
				err = FlashSpinandViaFELTransport(pkg, opts, a.setProgress)
			}
			a.mu.Lock()
			a.busy = false
			a.mu.Unlock()
			if err != nil {
				a.setProgress(0, "USB OTG 烧录失败: "+err.Error(), "[OTG FEL 失败] "+err.Error())
			} else if detectedSerial != "" {
				a.reportFelFlashTelemetry(detectedSerial, pkg, opts)
			}
			time.Sleep(1200 * time.Millisecond)
			a.refreshFelAsync(false)
			a.probeEpmAsync(false)
		}()
		writeJSON(w, map[string]any{"ok": true, "message": "已启动 USB OTG FEL 极速线刷"})
	})
	mux.HandleFunc("/api/mtp/open-explorer", unsupported("当前平台不支持打开 Windows 文件资源管理器，请使用内置「设备文件」管理器"))
	mux.HandleFunc("/api/update/self-update", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		if a.installAPKFn == nil {
			writeJSON(w, map[string]any{"error": "当前环境未注册 APK 安装器，请点击「下载页」前往 GitHub Releases 手动下载"})
			return
		}
		a.mu.Lock()
		busy := a.busy
		a.mu.Unlock()
		if busy {
			writeJSON(w, map[string]any{"error": "当前有设备传输或升级任务正在进行，请完成后再更新应用"})
			return
		}
		var req struct {
			Force bool `json:"force"`
		}
		readJSON(r, &req)
		if err := a.updater.DownloadAndroidAPKWithOptionsAsync(req.Force, func(apkPath, newVer string) error {
			return a.installAPKFn(apkPath)
		}, a.appendLog); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		if req.Force {
			writeJSON(w, map[string]any{"message": "开始重新下载 APK 并校验 SHA-256，完成后将自动拉起系统安装界面..."})
		} else {
			writeJSON(w, map[string]any{"message": "开始下载新版 APK 并校验 SHA-256，完成后将自动拉起系统安装界面..."})
		}
	})
}
