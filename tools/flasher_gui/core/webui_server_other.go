//go:build !windows

package core

import (
	"net/http"
	"runtime"
)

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
		SelfUpdate:  false,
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
	mux.HandleFunc("/api/update/self-update", unsupported("移动端请通过 GitHub Releases 下载新版 APK 更新"))
}
