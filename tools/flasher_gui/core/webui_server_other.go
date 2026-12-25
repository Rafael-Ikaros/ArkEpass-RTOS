//go:build !windows

package core

import (
	"net/http"
	"os"
	"runtime"
)

func readARPNeighborsPlatform() []arpNeighbor {
	data, err := os.ReadFile("/proc/net/arp")
	if err != nil || len(data) == 0 {
		return nil
	}
	return parseARPTable(string(data))
}

func openURLInDefaultBrowser(rawURL string) {
	// On Android/mobile, AppStateOptions.OpenURL should be supplied by the host shell.
}

type platformState struct{}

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
		FEL:         false,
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

func (a *AppState) onTargetIPChangedPlatform(ip string, changed bool) {}

func (a *AppState) onBambuConfigSyncedPlatform(cfg ParsedBambuConfig) {}

func (a *AppState) onBambuDevicesRefreshedPlatform(devs []BambuDevice) {}

func (a *AppState) onBambuBindPlatform(lanIP, camHost string, camPort int, cloudOnly bool) {}

func (a *AppState) probeAllPlatform(verbose bool) {}

func (a *AppState) startPlatformMonitors(stopCh <-chan struct{}) {}

func (a *AppState) isBackgroundMonitorPaused() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.busy
}

func (a *AppState) tickPlatformMonitors() {}

func (a *AppState) shutdownPlatform() {}

func (a *AppState) fillPlatformStateLocked(resp map[string]any) {
	resp["fel"] = map[string]any{
		"connected":   false,
		"soc":         "",
		"raw_version": "",
		"nand":        "",
		"err":         "当前平台不支持 FEL 底层线刷",
	}
	resp["adb"] = map[string]any{
		"connected": false,
		"count":     0,
		"banner":    "",
		"err":       "",
		"busy":      false,
	}
	resp["batch"] = map[string]any{
		"pre_board_rev": 3,
		"pre_screen":    0,
		"pre_swap_br":   DefaultSwapBRForScreen(0),
		"pre_boot_mode": rfjBootQuickStart,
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
	mux.HandleFunc("/api/flash/start", unsupported("当前平台不支持 FEL 底层线刷，请使用免拆机 A/B OTA"))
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
		if err := a.updater.DownloadAndroidAPKAsync(func(apkPath, newVer string) error {
			return a.installAPKFn(apkPath)
		}, a.appendLog); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": "开始下载新版 APK 并校验 SHA-256，完成后将自动拉起系统安装界面..."})
	})
}
