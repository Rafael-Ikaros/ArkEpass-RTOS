package core

import (
	"bytes"
	"context"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

//go:embed webui/*
var webuiFS embed.FS

type logEntry struct {
	Seq  int    `json:"seq"`
	Line string `json:"line"`
}

// deviceHTTPClient creates a direct-connect HTTP client that explicitly bypasses
// system/environment HTTP proxies and binds to the matching local LAN/RNDIS NIC
// so RNDIS (192.168.7.1) and local LAN Wi-Fi device requests are never hijacked
// by local proxy TUN adapters (e.g. 198.18.0.0/15).
func deviceHTTPClient(timeout time.Duration) *http.Client {
	dialTimeout := timeout
	if dialTimeout <= 0 || dialTimeout > 1500*time.Millisecond {
		dialTimeout = 1500 * time.Millisecond
	}
	return &http.Client{
		Timeout: timeout,
		Transport: &http.Transport{
			Proxy: nil,
			DialContext: func(ctx context.Context, network, addr string) (net.Conn, error) {
				d := &net.Dialer{
					Timeout:   dialTimeout,
					KeepAlive: 15 * time.Second,
				}
				if host, _, err := net.SplitHostPort(addr); err == nil {
					if targetIP := net.ParseIP(host); targetIP != nil {
						if localIP := findLocalLANIP(targetIP); localIP != nil {
							localDialer := &net.Dialer{
								Timeout:   dialTimeout,
								KeepAlive: 15 * time.Second,
								LocalAddr: &net.TCPAddr{IP: localIP},
							}
							conn, derr := localDialer.DialContext(ctx, network, addr)
							if derr == nil {
								return conn, nil
							}
							if ne, ok := derr.(net.Error); ok && ne.Timeout() {
								return nil, derr
							}
						}
					}
				}
				return d.DialContext(ctx, network, addr)
			},
			DisableKeepAlives: true,
		},
	}
}

type rndisStatus struct {
	Online  bool
	IP      string
	Model   string
	Kernel  string
	Arch    string
	Screen  string
	Display string
}

// AppCapabilities describes which host-side features are available on the current OS/platform.
// The WebUI reads `state.capabilities` to adapt tabs and actions (e.g. hiding FEL/SD/Cast on Android).
type AppCapabilities struct {
	Platform    string `json:"platform"`
	Mobile      bool   `json:"mobile"`
	EPM         bool   `json:"epm"`
	OTA         bool   `json:"ota"`
	AppStore    bool   `json:"app_store"`
	Operators   bool   `json:"operators"`
	WiFi        bool   `json:"wifi"`
	Remote      bool   `json:"remote"`
	RNDIS       bool   `json:"rndis"`
	CLI         bool   `json:"cli"`
	BambuCloud  bool   `json:"bambu_cloud"`
	BambuBridge bool   `json:"bambu_bridge"`
	FEL         bool   `json:"fel"`
	ADB         bool   `json:"adb"`
	SDWriter    bool   `json:"sd_writer"`
	BatchFlash  bool   `json:"batch_flash"`
	Cast        bool   `json:"cast"`
	PCMon       bool   `json:"pcmon"`
	VDD         bool   `json:"vdd"`
	Tunnel      bool   `json:"tunnel"`
	SelfUpdate  bool   `json:"self_update"`
	FileDialog  bool   `json:"file_dialog"`
	FileUpload  bool   `json:"file_upload"`
}

// AppStateOptions configures platform-injected paths and callbacks (used by Android/gomobile host).
type AppStateOptions struct {
	DataDir    string
	MobileMode bool
	OpenURL    func(string)
	InstallAPK func(string) error
	OnQuit     func()
}

type AppState struct {
	mu sync.Mutex

	busy          bool
	isAdmin       bool
	mobileMode    bool
	progressPct   int
	progressStage string
	dataDir       string
	openURLFn     func(string)
	installAPKFn  func(string) error

	// Cross-platform services
	biliTunnel *BiliTunnel
	appStore   *AppStoreService
	updater    *UpdateManager
	cloudStore *CloudStoreManager
	fileCache  *DeviceFileCache

	// Device discovery & dynamic target IP (default 192.168.7.1 RNDIS, or wl0 LAN IP)
	targetIP           string
	rndis              rndisStatus
	rndisFailStreak    int
	rndisProbing       bool
	rndisSuppressUntil time.Time

	// Optional test hooks for deterministic unit testing of RNDIS/ARP auto-discovery & remote HTTP
	deviceProbeFn        func(ip string, timeout time.Duration) (string, bool)
	discoverCandidatesFn func(excludeIP string) []string
	remoteHTTPBaseURLFn  func(ip string) string

	// On-device XR819 Wi-Fi state
	wifiStatus   WifiStatus
	wifiAPs      []WifiAP
	wifiBusy     bool
	wifiLastErr  string
	wifiLastScan string
	wifiProbeRaw string

	// On-device remote metadata (works over RNDIS / Wi-Fi / EPM)
	httpOTA       OTAStatusInfo
	remoteApps    []string
	remoteBootApp string

	// Automatic & manual device clock synchronization
	lastTimeSyncKey     string
	lastTimeSyncAt      time.Time
	lastTimeSyncDisplay string
	timeSyncInFlight    bool

	// Multi-device EPM enumeration cache
	epmDevices        []EPMDeviceEntry
	epmModelCache     map[string]string
	epmPreprobedPaths map[string]bool
	epmPreprobing     bool
	deviceSwitchGen   uint64

	// Firmware & OTA bundle state
	variants        []*FirmwareVariant
	activeVariant   string
	customBundle    bool
	bundlePath      string
	fwPkg           *FirmwarePackage
	fwErr           string
	factoryClean    bool
	turboRAM        bool
	singlePreconfig bool
	singleBoardRev  uint8
	singleScreen    uint8
	singleSwapBR    bool
	singleBootMode  uint8
	singleUITheme   uint8
	singleThemeID   string

	// SD image state
	sdImg *SDImageInfo
	sdErr string

	// Bambu Cloud state (inline in App Store tab)
	bambuClient    *BambuCloudClient
	bambuSess      *BambuSession
	bambuDevices   []BambuDevice
	bambuDeviceCfg ParsedBambuConfig
	bambuStatus    string
	bambuBusy      bool

	// Incremental logs
	logSeq int
	logs   []logEntry

	// Optional shutdown hook (e.g. close WebView2 window on elevate)
	onQuit func()

	// Platform-specific state (Windows desktop services, FEL/ADB/SD/Batch, or empty on non-Windows)
	platformState
}

func newAppState() *AppState {
	return newAppStateWithOptions(AppStateOptions{})
}

func newAppStateWithOptions(opts AppStateOptions) *AppState {
	dataDir := strings.TrimSpace(opts.DataDir)
	var cfgPath, fwCacheDir, updDir, appsCacheDir, opsCacheDir string
	if dataDir != "" {
		cfgPath = filepath.Join(dataDir, "updater_config.json")
		fwCacheDir = filepath.Join(dataDir, "firmware")
		updDir = filepath.Join(dataDir, "updates")
		appsCacheDir = filepath.Join(dataDir, "store_apps")
		opsCacheDir = filepath.Join(dataDir, "store_operators")
		SetBambuSessionDir(dataDir)
	}

	upd := NewUpdateManager(cfgPath, fwCacheDir, updDir)
	cStore := NewCloudStoreManager(upd.Config, appsCacheDir, opsCacheDir)
	a := &AppState{
		mobileMode:      opts.MobileMode,
		dataDir:         dataDir,
		openURLFn:       opts.OpenURL,
		installAPKFn:    opts.InstallAPK,
		onQuit:          opts.OnQuit,
		biliTunnel:      &BiliTunnel{},
		appStore:        NewAppStoreService(),
		updater:         upd,
		cloudStore:      cStore,
		fileCache:       NewDeviceFileCache(),
		factoryClean:    true,
		turboRAM:        true,
		singlePreconfig: true,
		singleBoardRev:  3, // v0.6
		singleScreen:    0, // laowu
		singleSwapBR:    DefaultSwapBRForScreen(0),
		singleBootMode:  rfjBootQuickStart,
		singleUITheme:   1, // prts
		singleThemeID:   "prts",
		progressStage:   "就绪：等待开始操作",
		bambuClient:     NewBambuCloudClient(),
		bambuStatus:     "输入拓竹邮箱或手机号 → 发验证码 → 登录，自动拉取名下打印机并探测局域网 IP。",
		targetIP:        DefaultDeviceIP,
		rndis:           rndisStatus{IP: DefaultDeviceIP},
	}
	a.initPlatform()
	a.appStore.SetCloudAppDownloader(a.cloudStore.AppsCacheRoot(), func(slug string) (string, error) {
		return a.cloudStore.DownloadAppSync(slug, a.appendLog)
	})
	a.appStore.SetCloudAppPackDownloader(func(slug string, pack CloudAppDataPack, onProg DownloadProgressCallback) (string, error) {
		return a.cloudStore.EnsureAppDataPackDownloaded(slug, pack, onProg)
	})
	if sess, err := LoadBambuSession(); err == nil && sess != nil {
		a.bambuSess = sess
		a.bambuStatus = fmt.Sprintf("已恢复拓竹会话 (UID=%s, %s)，正在刷新打印机...", sess.UID, strings.ToUpper(sess.Region))
		go a.refreshBambuDevices()
	}
	return a
}

func (a *AppState) appendLog(line string) {
	ts := time.Now().Format("15:04:05")
	a.mu.Lock()
	a.logSeq++
	a.logs = append(a.logs, logEntry{Seq: a.logSeq, Line: "[" + ts + "] " + line})
	if len(a.logs) > 600 {
		a.logs = a.logs[len(a.logs)-600:]
	}
	a.mu.Unlock()
}

func (a *AppState) setProgress(pct int, stage, logLine string) {
	a.mu.Lock()
	if pct >= 0 {
		a.progressPct = pct
	}
	if stage != "" {
		a.progressStage = stage
	}
	a.mu.Unlock()
	if logLine != "" {
		a.appendLog(logLine)
	}
}

func (a *AppState) openExternalURL(rawURL string) {
	if a.openURLFn != nil {
		a.openURLFn(rawURL)
		return
	}
	openURLInDefaultBrowser(rawURL)
}

func (a *AppState) applyUnifiedBundle(res *UnifiedBundleResult) string {
	var parts []string
	a.mu.Lock()
	if res.FW != nil {
		a.fwPkg = res.FW
		a.fwErr = ""
		parts = append(parts, "板载固件 (.epu)")
	}
	if res.SD != nil {
		a.sdImg = res.SD
		a.sdErr = ""
		parts = append(parts, "TF 卡镜像 (.img)")
	}
	if res.SourcePath != "" {
		a.bundlePath = res.SourcePath
	}
	a.customBundle = true
	a.activeVariant = "custom"
	a.mu.Unlock()
	if len(parts) == 2 {
		return "融合包就绪（板载固件 + TF 卡镜像）"
	}
	if len(parts) == 1 {
		return "已加载 " + parts[0]
	}
	return ""
}

func (a *AppState) selectFirmwareVariant(id string) bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	for _, v := range a.variants {
		if v.ID == id {
			a.activeVariant = v.ID
			a.customBundle = false
			a.fwPkg = v.FW
			a.fwErr = ""
			a.sdImg = v.SD
			a.sdErr = ""
			switch v.Source {
			case "cache":
				a.bundlePath = "云端缓存 · " + v.Label
			case "offline":
				a.bundlePath = "离线包 · " + v.Label
			default:
				a.bundlePath = "本地 · " + v.Label
			}
			return true
		}
	}
	return false
}

// reloadFirmwareVariants rescans local offline + cached firmware directories and optionally selects preferVariant.
func (a *AppState) reloadFirmwareVariants(preferVariant string) {
	base := exeDir()
	cacheDir := ""
	if a.updater != nil {
		cacheDir = a.updater.CacheRoot()
	}
	variants := LoadLocalFirmwareVariants(base, cacheDir)

	a.mu.Lock()
	a.variants = variants
	curActive := a.activeVariant
	wasCustom := a.customBundle
	a.mu.Unlock()

	if len(variants) == 0 {
		return
	}
	if preferVariant != "" && a.selectFirmwareVariant(preferVariant) {
		return
	}
	if !wasCustom && curActive != "" && a.selectFirmwareVariant(curActive) {
		return
	}
	if !wasCustom {
		if !a.selectFirmwareVariant("standard") {
			a.selectFirmwareVariant(variants[0].ID)
		}
	}
}

// activateCachedFirmware loads a specific (version, variant) from the local firmware cache.
func (a *AppState) activateCachedFirmware(version, variantID string) error {
	if a.updater == nil {
		return fmt.Errorf("更新服务未初始化")
	}
	dir := CachedFirmwareDir(a.updater.CacheRoot(), version, variantID)
	v := loadDiskVariant(variantID, variantDisplayLabel(variantID), variantDisplayDesc(variantID), []string{dir}, "cache")
	if v == nil {
		return fmt.Errorf("缓存目录中未找到有效固件 (%s / %s)", version, variantID)
	}
	if v.Version == "" {
		v.Version = version
	}

	a.mu.Lock()
	replaced := false
	for i := range a.variants {
		if a.variants[i].ID == v.ID {
			a.variants[i] = v
			replaced = true
			break
		}
	}
	if !replaced {
		a.variants = append(a.variants, v)
	}
	a.mu.Unlock()

	a.selectFirmwareVariant(v.ID)
	a.appendLog(fmt.Sprintf("[固件缓存] 已切换至缓存固件: %s (%s)", v.Label, version))
	return nil
}

func (a *AppState) autoDiscoverFiles() {
	base := exeDir()
	cacheDir := ""
	if a.updater != nil {
		cacheDir = a.updater.CacheRoot()
	}
	variants := LoadLocalFirmwareVariants(base, cacheDir)
	if len(variants) > 0 {
		a.mu.Lock()
		a.variants = variants
		a.mu.Unlock()
		if !a.selectFirmwareVariant("standard") {
			a.selectFirmwareVariant(variants[0].ID)
		}
		var names []string
		for _, v := range variants {
			tag := variantVersionTag(v)
			src := "本地"
			switch v.Source {
			case "cache":
				src = "云端缓存"
			case "offline":
				src = "离线包"
			case "dev":
				src = "开发构建"
			}
			names = append(names, fmt.Sprintf("%s[%s %s]", v.Label, src, tag))
		}
		a.appendLog("已加载本地/缓存固件版本: " + strings.Join(names, " | "))
		return
	}

	searchDirs := []string{
		base,
		filepath.Join(base, "Firmware"),
		filepath.Join(base, "images"),
		filepath.Join(base, "..", "..", "build-arm", "images"),
		filepath.Join(base, "..", "..", "dist"),
	}
	for _, dir := range searchDirs {
		entries, err := os.ReadDir(dir)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if e.IsDir() {
				continue
			}
			low := strings.ToLower(e.Name())
			full := filepath.Join(dir, e.Name())
			if a.fwPkg == nil && strings.HasSuffix(low, ".epu") {
				if pkg, err := LoadFirmwarePackage(full); err == nil {
					a.mu.Lock()
					a.fwPkg = pkg
					a.fwErr = ""
					if a.bundlePath == "" {
						a.bundlePath = full
					}
					a.mu.Unlock()
					a.appendLog("自动加载固件: " + full + " (" + pkg.Summary() + ")")
				}
			}
			if a.sdImg == nil && (strings.HasSuffix(low, ".img") || strings.HasSuffix(low, ".img.zip")) && strings.Contains(low, "sd") {
				if info, err := InspectSDImage(full); err == nil {
					a.mu.Lock()
					a.sdImg = info
					a.sdErr = ""
					if a.bundlePath == "" {
						a.bundlePath = full
					}
					a.mu.Unlock()
					a.appendLog("自动加载 TF 卡镜像: " + full + " (" + info.Summary() + ")")
				}
			}
			if (a.fwPkg == nil || a.sdImg == nil) && strings.HasSuffix(low, ".zip") &&
				(strings.Contains(low, "bundle") || strings.Contains(low, "firmware")) {
				if res, err := LoadUnifiedBundle(full); err == nil {
					needFW := a.fwPkg == nil && res.FW != nil
					needSD := a.sdImg == nil && res.SD != nil
					if needFW || needSD {
						a.mu.Lock()
						if needFW {
							a.fwPkg = res.FW
							a.fwErr = ""
						}
						if needSD {
							a.sdImg = res.SD
							a.sdErr = ""
						}
						a.bundlePath = full
						a.mu.Unlock()
						a.appendLog("自动加载融合固件包: " + full)
					}
				}
			}
		}
	}
}

func (a *AppState) cacheEPMDeviceModelLocked(deviceID, serial, model string) {
	model = strings.TrimSpace(model)
	if model == "" {
		return
	}
	if a.epmModelCache == nil {
		a.epmModelCache = map[string]string{}
	}
	if id := strings.ToLower(strings.TrimSpace(deviceID)); id != "" {
		a.epmModelCache[id] = model
	}
	if ser := strings.ToLower(strings.TrimSpace(serial)); ser != "" {
		a.epmModelCache[ser] = model
	}
}

func (a *AppState) lookupEPMDeviceModelLocked(e EPMDeviceEntry) string {
	if a.epmModelCache == nil {
		return ""
	}
	if id := strings.ToLower(strings.TrimSpace(e.ID)); id != "" {
		if m := a.epmModelCache[id]; m != "" {
			return m
		}
	}
	if ser := strings.ToLower(strings.TrimSpace(e.Serial)); ser != "" {
		if m := a.epmModelCache[ser]; m != "" {
			return m
		}
	}
	return ""
}

func (a *AppState) preprobeUnknownEPMModelsAsync(candidates []EPMDeviceEntry) {
	if len(candidates) == 0 || hasCustomEPMTransportOpener() {
		return
	}
	a.mu.Lock()
	if a.epmPreprobing || a.busy {
		a.mu.Unlock()
		return
	}
	if a.epmPreprobedPaths == nil {
		a.epmPreprobedPaths = map[string]bool{}
	}
	filtered := make([]EPMDeviceEntry, 0, len(candidates))
	for _, entry := range candidates {
		key := strings.ToLower(strings.TrimSpace(entry.Path))
		if entry.Active || key == "" || a.epmPreprobedPaths[key] {
			continue
		}
		a.epmPreprobedPaths[key] = true
		filtered = append(filtered, entry)
	}
	if len(filtered) == 0 {
		a.mu.Unlock()
		return
	}
	a.epmPreprobing = true
	a.mu.Unlock()

	go func() {
		defer func() {
			a.mu.Lock()
			a.epmPreprobing = false
			a.mu.Unlock()
		}()
		updated := false
		for _, entry := range filtered {
			if model := a.appStore.ProbeInactiveDeviceModel(entry); model != "" {
				a.mu.Lock()
				a.cacheEPMDeviceModelLocked(entry.ID, entry.Serial, model)
				updated = true
				a.mu.Unlock()
			}
		}
		if updated {
			a.refreshEPMDevices()
		}
	}()
}

func (a *AppState) refreshEPMDevices() (devices []EPMDeviceEntry, changed bool) {
	list := ListEPMDevices()
	var unknown []EPMDeviceEntry
	a.mu.Lock()
	if a.epmModelCache == nil {
		a.epmModelCache = map[string]string{}
	}
	for i := range list {
		if list[i].Model == "" {
			if m := a.lookupEPMDeviceModelLocked(list[i]); m != "" {
				list[i].Model = m
			} else if len(list) >= 2 && !list[i].Active && list[i].Path != "" {
				unknown = append(unknown, list[i])
			}
		} else {
			a.cacheEPMDeviceModelLocked(list[i].ID, list[i].Serial, list[i].Model)
		}
	}
	if len(list) != len(a.epmDevices) {
		changed = true
	} else {
		for i := range list {
			if list[i].ID != a.epmDevices[i].ID ||
				list[i].Active != a.epmDevices[i].Active ||
				list[i].Model != a.epmDevices[i].Model {
				changed = true
				break
			}
		}
	}
	a.epmDevices = list
	a.mu.Unlock()
	if len(unknown) > 0 {
		a.preprobeUnknownEPMModelsAsync(unknown)
	}
	return list, changed
}

// SelectEPMDevice atomically switches the active EPM target device, completely clears
// stale HTTP/Wi-Fi/Bambu/metadata caches from the previous device, and synchronously
// refreshes the newly selected device's core metadata before returning.
func (a *AppState) SelectEPMDevice(targetID string) (activeID string, dev *EPMDeviceInfo, devices []EPMDeviceEntry, err error) {
	id := strings.TrimSpace(targetID)
	// Close any open persistent USB handle on the previous device first.
	a.appStore.CloseClient()
	if err = SetSelectedEPMDeviceID(id); err != nil {
		return GetSelectedEPMDeviceID(), nil, ListEPMDevices(), err
	}
	a.appStore.MarkDisconnected("正在切换目标通行证设备...")

	a.mu.Lock()
	prevIP := a.targetIP
	a.deviceSwitchGen++
	gen := a.deviceSwitchGen
	// Completely reset previous device's HTTP/Wi-Fi/RNDIS target state so a Wi-Fi IP
	// (e.g. B0.1 192.168.0.98) never leaks into a newly selected Wi-Fi-less device.
	a.targetIP = DefaultDeviceIP
	a.rndis = rndisStatus{IP: DefaultDeviceIP, Online: false}
	a.rndisFailStreak = 0
	a.rndisSuppressUntil = time.Time{}
	a.bambuDeviceCfg = ParsedBambuConfig{}
	a.wifiStatus = WifiStatus{}
	a.wifiAPs = nil
	a.wifiLastErr = ""
	a.wifiLastScan = ""
	a.wifiProbeRaw = ""
	a.httpOTA = OTAStatusInfo{}
	a.remoteApps = nil
	a.remoteBootApp = ""
	a.lastTimeSyncKey = ""
	a.lastTimeSyncAt = time.Time{}
	a.lastTimeSyncDisplay = ""
	a.mu.Unlock()

	if prevIP != "" && prevIP != DefaultDeviceIP {
		a.onTargetIPChangedPlatform(DefaultDeviceIP, true)
		if a.biliTunnel != nil && a.biliTunnel.IsRunning() {
			a.biliTunnel.Stop()
			_ = a.biliTunnel.Start(fmt.Sprintf("%s:%d", DefaultDeviceIP, TunnelTCPPort), a.appendLog)
		}
	}

	dev, probeErr := a.appStore.ProbeFull()
	if probeErr == nil && dev != nil && dev.Connected {
		a.mu.Lock()
		if a.deviceSwitchGen == gen {
			a.cacheEPMDeviceModelLocked(dev.DeviceID, dev.Serial, dev.Model)
		}
		a.mu.Unlock()

		// Synchronously refresh lightweight metadata over EPM (1-5ms per CLI call)
		// so the frontend receives complete, isolated state for the new device immediately.
		if out, cerr := a.appStore.ExecCommandTimeout("app list", 1500); cerr == nil {
			apps := ParseAppListOutput(out)
			a.mu.Lock()
			if a.deviceSwitchGen == gen {
				a.remoteApps = apps
			}
			a.mu.Unlock()
		}
		if out, cerr := a.appStore.ExecCommandTimeout("bootapp", 1500); cerr == nil {
			ba := ParseBootAppOutput(out)
			a.mu.Lock()
			if a.deviceSwitchGen == gen {
				a.remoteBootApp = ba
			}
			a.mu.Unlock()
		}
		if out, cerr := a.appStore.ExecCommandTimeout("wifi status", 1500); cerr == nil {
			if wst, perr := ParseWifiStatusOutput(out); perr == nil {
				wst.UpdatedAt = time.Now().Format("15:04:05")
				a.mu.Lock()
				if a.deviceSwitchGen == gen {
					a.wifiStatus = wst
					a.wifiLastErr = ""
				}
				a.mu.Unlock()
			}
		}
		_, _ = a.syncBambuFromDevice(false)
	}

	devices, _ = a.refreshEPMDevices()
	activeID = GetSelectedEPMDeviceID()
	if activeID == "" {
		if dev != nil && dev.DeviceID != "" {
			activeID = dev.DeviceID
		} else if resolved, ok := ResolveSelectedEPMDevice(devices, ""); ok {
			activeID = resolved.ID
		}
	}
	if dev != nil && dev.Connected {
		a.applyPureSDFallback(dev)
		a.appendLog(fmt.Sprintf("[EPM] 已切换至目标设备: %s (%s)", activeID, dev.Model))
		a.maybeAutoSyncDeviceTime(epmTimeSyncKey(dev, activeID))
		a.reportEPMTelemetryAsync(dev)
	} else if probeErr != nil {
		a.appendLog(fmt.Sprintf("[EPM] 切换目标设备 (%s) 探测失败: %v", id, probeErr))
	}
	return activeID, dev, devices, probeErr
}

func (a *AppState) probeEpmAsync(verbose bool) {
	go func() {
		a.mu.Lock()
		gen := a.deviceSwitchGen
		a.mu.Unlock()
		a.refreshEPMDevices()
		var (
			dev *EPMDeviceInfo
			err error
		)
		if verbose {
			dev, err = a.appStore.ProbeFull()
		} else {
			dev, err = a.appStore.Probe()
		}
		if verbose {
			if err != nil {
				a.appendLog("[EPM] " + err.Error())
			} else if dev != nil && dev.Connected {
				serTag := ""
				if dev.Serial != "" {
					serTag = " [" + dev.Serial + "]"
				}
				a.appendLog(fmt.Sprintf("[EPM] 已连接: %s%s (%s) Flash可用 %.1f MB",
					dev.Model, serTag, dev.Kernel, float64(dev.NANDFreeBytes)/(1024*1024)))
			}
		}
		if err == nil && dev != nil && dev.Connected {
			a.mu.Lock()
			if a.deviceSwitchGen != gen {
				a.mu.Unlock()
				return
			}
			a.cacheEPMDeviceModelLocked(dev.DeviceID, dev.Serial, dev.Model)
			a.clearUSBRndisOnlineLocked(0)
			needRead := !a.bambuDeviceCfg.Found
			wifiEmpty := a.wifiStatus.UpdatedAt == ""
			a.mu.Unlock()
			if needRead {
				_, _ = a.syncBambuFromDevice(false)
			}
			a.applyPureSDFallback(dev)
			if verbose || wifiEmpty {
				a.refreshWifiStatusAsync(false)
			}
			a.refreshDeviceMetaAsync()
			a.maybeAutoSyncDeviceTime(epmTimeSyncKey(dev, ""))
			a.reportEPMTelemetryAsync(dev)
		}
		a.refreshEPMDevices()
	}()
}

// applyPureSDFallback switches default install targets to TF card (0:/) when the connected
// device runs in pure SD mode (1:/ NAND unmounted and 0:/ SD mounted).
func (a *AppState) applyPureSDFallback(dev *EPMDeviceInfo) {
	if dev == nil || !dev.Connected || !dev.SDMounted || dev.NANDTotalBytes > 0 {
		return
	}
	if a.appStore != nil && !a.appStore.TargetSD() {
		a.appStore.SetTargetSD(true)
		a.appendLog("[EPM] 检测到纯 SD 卡系统（板载 1:/ 未挂载），已自动切换应用/素材默认安装目标至 TF 卡 (0:/)")
	}
}

func (a *AppState) reportEPMTelemetryAsync(dev *EPMDeviceInfo) {
	if dev == nil || !dev.Connected {
		return
	}
	serial := strings.TrimSpace(dev.Serial)
	if serial == "" {
		return
	}
	a.mu.Lock()
	mobile := a.mobileMode
	themeID := a.singleThemeID
	httpOTA := a.httpOTA
	updater := a.updater
	a.mu.Unlock()

	hubBase := DefaultOfficialHubURL
	if updater != nil {
		if hb := HubBaseURL(updater.Config().MirrorPrefix); hb != "" {
			hubBase = hb
		}
	}
	fwVer := activeOTATag(dev.OTAStatus)
	if fwVer == "" {
		fwVer = activeOTATag(httpOTA)
	}
	if fwVer == "" {
		fwVer = strings.TrimSpace(dev.Kernel)
	}
	clientType := "toolbox"
	if mobile {
		clientType = "android"
	}
	ReportDeviceTelemetryAsync(
		hubBase,
		serial,
		fwVer,
		dev.Model,
		dev.Screen,
		themeID,
		clientType,
		DisplayAppVersion(),
	)
}

func (a *AppState) reportFelFlashTelemetry(serial string, pkg *FirmwarePackage, opts FlashOptions) {
	ser := strings.TrimSpace(serial)
	if ser == "" {
		return
	}
	a.mu.Lock()
	mobile := a.mobileMode
	updater := a.updater
	a.mu.Unlock()

	hubBase := DefaultOfficialHubURL
	if updater != nil {
		if hb := HubBaseURL(updater.Config().MirrorPrefix); hb != "" {
			hubBase = hb
		}
	}
	fwVer := ""
	if pkg != nil {
		fwVer = strings.TrimSpace(pkg.ReleaseTag)
	}
	hwModel := BoardRevName(opts.BoardRev)
	if pkg != nil && strings.Contains(strings.ToLower(pkg.ReleaseTag), "lite") && opts.BoardRev != 4 {
		hwModel += " (Lite)"
	}
	screenType := ScreenName(opts.ScreenType)
	themeID := strings.TrimSpace(opts.ThemeID)
	if themeID == "" {
		themeID = "prts"
	}
	clientType := "toolbox-fel"
	if mobile {
		clientType = "android-fel"
	}
	ReportDeviceTelemetryForceAsync(
		hubBase,
		ser,
		fwVer,
		hwModel,
		screenType,
		themeID,
		clientType,
		DisplayAppVersion(),
	)
	a.appendLog(fmt.Sprintf("[遥测登记] 已向服务器登记 FEL 烧录设备: %s", ser))
}

func activeOTATag(st OTAStatusInfo) string {
	if !st.Available {
		return ""
	}
	if strings.EqualFold(st.BootedSlot, "B") && strings.TrimSpace(st.SlotBTag) != "" {
		return strings.TrimSpace(st.SlotBTag)
	}
	if strings.TrimSpace(st.SlotATag) != "" {
		return strings.TrimSpace(st.SlotATag)
	}
	return strings.TrimSpace(st.SlotBTag)
}

func (a *AppState) syncBambuFromDevice(verbose bool) (ParsedBambuConfig, error) {
	cfg, err := a.appStore.ReadBambuConfig()
	if err != nil {
		if verbose {
			a.appendLog("[拓竹配置] 读取设备配置失败: " + err.Error())
		}
		return ParsedBambuConfig{}, err
	}
	a.mu.Lock()
	a.bambuDeviceCfg = cfg
	a.mu.Unlock()

	if verbose {
		a.appendLog(fmt.Sprintf("[拓竹配置] 已读取设备 %s: IP=%s camera_host=%s:%d cloud_only=%v",
			cfg.SourcePath, cfg.IP, cfg.CameraHost, cfg.CameraPort, cfg.CloudOnly))
	}
	a.onBambuConfigSyncedPlatform(cfg)
	return cfg, nil
}

func (a *AppState) getTargetIP() string {
	a.mu.Lock()
	ip := a.targetIP
	a.mu.Unlock()
	if ip == "" {
		return DefaultDeviceIP
	}
	return ip
}

const usbRNDISSwitchSuppressWindow = 2 * time.Second

func isUSBRNDISIP(ip string) bool {
	return ip == "" || ip == DefaultDeviceIP
}

// isDirectRTSPSCapableDevice returns true for B0.1 and 64 MiB F1C200s devices
// that support onboard Cedrus H.264 RTSPS (:322) decoding directly over Wi-Fi.
func isDirectRTSPSCapableDevice(epmDev EPMDeviceInfo, rndis rndisStatus) bool {
	var parts []string
	if epmDev.Connected {
		parts = append(parts, epmDev.Model, epmDev.Screen, epmDev.Display, epmDev.Platform, epmDev.Kernel)
	}
	if rndis.Online {
		parts = append(parts, rndis.Model, rndis.Screen, rndis.Display, rndis.Kernel)
	}
	hay := strings.ToLower(strings.Join(parts, " "))
	if hay == "" {
		return false
	}
	for _, kw := range []string{"b0.1", "800x1280", "800×1280", "lcd10", "f1c200s", "64 mib"} {
		if strings.Contains(hay, kw) {
			return true
		}
	}
	return false
}

func (a *AppState) isDirectRTSPSCapableDevice() bool {
	_, epmDev, _, _, _ := a.appStore.Snapshot()
	a.mu.Lock()
	rndis := a.rndis
	a.mu.Unlock()
	return isDirectRTSPSCapableDevice(epmDev, rndis)
}

// clearUSBRndisOnlineLocked clears stale USB RNDIS online state when the device
// switches away from USB RNDIS (e.g. to EPM/MTP) or is confirmed on USB EPM.
// Wi-Fi LAN target IPs are unaffected because Wi-Fi can coexist with USB modes.
func (a *AppState) clearUSBRndisOnlineLocked(suppressFor time.Duration) {
	if !isUSBRNDISIP(a.targetIP) {
		return
	}
	a.rndis.Online = false
	if suppressFor > 0 {
		until := time.Now().Add(suppressFor)
		if until.After(a.rndisSuppressUntil) {
			a.rndisSuppressUntil = until
		}
	}
}

func (a *AppState) isUSBRndisSuppressedLocked(ip string) bool {
	return isUSBRNDISIP(ip) && time.Now().Before(a.rndisSuppressUntil)
}

const (
	// ArkEPass device & host RNDIS/Wi-Fi MAC OUI prefix (02:e5:50:...)
	arkEPassMACPrefix = "02:e5:50"
	// Consecutive background probe failures before an explicit Wi-Fi IP falls back to auto-discovery
	wifiFallbackFailThreshold = 3
	// Upper bound on candidate IPs probed per discovery cycle to keep latency low
	maxDiscoveryCandidates = 12
)

type arpNeighbor struct {
	IP     string
	MAC    string
	Iface  string
	Status string
}

type netIfaceSnapshot struct {
	Name  string
	Flags net.Flags
	MAC   string
	Addrs []string
}

func normalizeMAC(raw string) string {
	s := strings.TrimSpace(strings.ToLower(raw))
	if s == "" {
		return ""
	}
	sep := ":"
	if strings.Contains(s, "-") && !strings.Contains(s, ":") {
		sep = "-"
	}
	parts := strings.Split(s, sep)
	if len(parts) != 6 {
		return ""
	}
	var b [6]byte
	allZero := true
	allFF := true
	for i, p := range parts {
		if len(p) == 0 || len(p) > 2 {
			return ""
		}
		v, err := strconv.ParseUint(p, 16, 8)
		if err != nil {
			return ""
		}
		b[i] = byte(v)
		if b[i] != 0x00 {
			allZero = false
		}
		if b[i] != 0xff {
			allFF = false
		}
	}
	// Reject unspecified, broadcast, and multicast MAC addresses (LSB of first byte set)
	if allZero || allFF || (b[0]&0x01) != 0 {
		return ""
	}
	return fmt.Sprintf("%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5])
}

func isArkEPassMAC(mac string) bool {
	nm := normalizeMAC(mac)
	return nm != "" && strings.HasPrefix(nm, arkEPassMACPrefix+":")
}

func isUsableDeviceCandidateIP(ip net.IP) bool {
	if ip == nil {
		return false
	}
	v4 := ip.To4()
	if v4 == nil || !v4.IsGlobalUnicast() {
		return false
	}
	// Reject APIPA link-local (169.254.0.0/16) and Clash/Mihomo TUN fake-ip (198.18.0.0/15)
	if v4[0] == 169 && v4[1] == 254 {
		return false
	}
	if v4[0] == 198 && (v4[1] == 18 || v4[1] == 19) {
		return false
	}
	// Only probe RFC1918 private LAN/RNDIS ranges
	isRFC1918 := v4[0] == 10 ||
		(v4[0] == 172 && v4[1] >= 16 && v4[1] <= 31) ||
		(v4[0] == 192 && v4[1] == 168)
	if !isRFC1918 {
		return false
	}
	// Reject common /24 network and broadcast addresses
	if v4[3] == 0 || v4[3] == 255 {
		return false
	}
	return true
}

func parseARPTable(raw string) []arpNeighbor {
	var out []arpNeighbor
	curIface := ""
	for _, rawLine := range strings.Split(raw, "\n") {
		line := strings.TrimSpace(rawLine)
		if line == "" {
			continue
		}
		lower := strings.ToLower(line)
		// Windows arp -a header: "Interface: 192.168.7.2 --- 0x12" or "接口: 192.168.7.2 --- 0x12"
		if strings.HasPrefix(lower, "interface:") || strings.HasPrefix(line, "接口:") {
			if idx := strings.IndexAny(line, ":："); idx >= 0 {
				rest := strings.TrimSpace(line[idx+1:])
				fields := strings.Fields(rest)
				if len(fields) > 0 {
					curIface = fields[0]
				}
			}
			continue
		}
		// macOS / BSD arp -a format: "? (192.168.7.1) at 2:e5:50:0:1:1 on en7 ifscope [ethernet]"
		if strings.Contains(line, "(") && strings.Contains(line, ") at ") {
			lpar := strings.IndexByte(line, '(')
			rpar := strings.IndexByte(line, ')')
			if lpar >= 0 && rpar > lpar+1 {
				ipStr := strings.TrimSpace(line[lpar+1 : rpar])
				if ip := net.ParseIP(ipStr); isUsableDeviceCandidateIP(ip) {
					afterAt := strings.TrimSpace(line[rpar+1:])
					if strings.HasPrefix(strings.ToLower(afterAt), "at ") {
						fields := strings.Fields(afterAt[3:])
						if len(fields) > 0 {
							mac := normalizeMAC(fields[0])
							if mac != "" {
								iface := curIface
								for i := 1; i+1 < len(fields); i++ {
									if fields[i] == "on" {
										iface = fields[i+1]
										break
									}
								}
								out = append(out, arpNeighbor{
									IP:     ip.To4().String(),
									MAC:    mac,
									Iface:  iface,
									Status: "dynamic",
								})
							}
						}
					}
				}
			}
			continue
		}
		fields := strings.Fields(line)
		if len(fields) < 2 {
			continue
		}
		ip := net.ParseIP(fields[0])
		if !isUsableDeviceCandidateIP(ip) {
			continue
		}
		// Linux /proc/net/arp format: IP HWtype Flags HWaddress Mask Device
		if len(fields) >= 6 && strings.HasPrefix(strings.ToLower(fields[1]), "0x") && strings.HasPrefix(strings.ToLower(fields[2]), "0x") {
			if strings.EqualFold(fields[2], "0x0") {
				continue
			}
			mac := normalizeMAC(fields[3])
			if mac == "" {
				continue
			}
			out = append(out, arpNeighbor{
				IP:     ip.To4().String(),
				MAC:    mac,
				Iface:  fields[5],
				Status: fields[2],
			})
			continue
		}
		// Windows arp -a row: 192.168.7.1  02-e5-50-00-01-01  dynamic/动态/static/静态
		mac := normalizeMAC(fields[1])
		if mac == "" {
			continue
		}
		status := ""
		if len(fields) >= 3 {
			status = strings.ToLower(fields[2])
			if status == "invalid" || status == "无效" {
				continue
			}
		}
		out = append(out, arpNeighbor{
			IP:     ip.To4().String(),
			MAC:    mac,
			Iface:  curIface,
			Status: status,
		})
	}
	return out
}

func isLikelyRNDISInterface(iface netIfaceSnapshot, ipv4 net.IP) bool {
	if isArkEPassMAC(iface.MAC) {
		return true
	}
	if ipv4 != nil {
		v4 := ipv4.To4()
		if v4 != nil && v4[0] == 192 && v4[1] == 168 && v4[2] == 7 {
			return true
		}
	}
	name := strings.ToLower(iface.Name)
	for _, kw := range []string{"rndis", "arkepass", "remote ndis", "usb", "ncm"} {
		if strings.Contains(name, kw) {
			return true
		}
	}
	return false
}

func snapshotNetInterfaces() []netIfaceSnapshot {
	ifaces, err := net.Interfaces()
	if err != nil {
		return nil
	}
	out := make([]netIfaceSnapshot, 0, len(ifaces))
	for _, iface := range ifaces {
		snap := netIfaceSnapshot{
			Name:  iface.Name,
			Flags: iface.Flags,
			MAC:   normalizeMAC(iface.HardwareAddr.String()),
		}
		if addrs, aerr := iface.Addrs(); aerr == nil {
			for _, a := range addrs {
				snap.Addrs = append(snap.Addrs, a.String())
			}
		}
		out = append(out, snap)
	}
	return out
}

func extractRNDISCandidatesFromInterfaces(ifaces []netIfaceSnapshot) (peerIPs []string, rndisSubnets []*net.IPNet, localIPs map[string]bool) {
	localIPs = make(map[string]bool)
	seenPeer := make(map[string]bool)
	for _, iface := range ifaces {
		if (iface.Flags&net.FlagUp) == 0 || (iface.Flags&net.FlagLoopback) != 0 {
			continue
		}
		for _, cidr := range iface.Addrs {
			ip, ipNet, err := net.ParseCIDR(cidr)
			if err != nil {
				ip = net.ParseIP(cidr)
				if ip != nil {
					if v4 := ip.To4(); v4 != nil {
						localIPs[v4.String()] = true
					}
				}
				continue
			}
			v4 := ip.To4()
			if v4 == nil {
				continue
			}
			localIPs[v4.String()] = true
			if !isUsableDeviceCandidateIP(v4) {
				continue
			}
			if !isLikelyRNDISInterface(iface, v4) {
				continue
			}
			rndisSubnets = append(rndisSubnets, ipNet)
			ones, bits := ipNet.Mask.Size()
			if bits != 32 || ones < 16 || ones > 30 {
				continue
			}
			netBase := v4.Mask(ipNet.Mask).To4()
			if netBase == nil {
				continue
			}
			baseU32 := uint32(netBase[0])<<24 | uint32(netBase[1])<<16 | uint32(netBase[2])<<8 | uint32(netBase[3])
			hostCount := uint32(1) << uint(32-ones)
			// Derive common RNDIS peer addresses (.1 and .2 relative to subnet base)
			for _, offset := range []uint32{1, 2} {
				if offset >= hostCount-1 {
					continue
				}
				candU32 := baseU32 + offset
				candIP := net.IPv4(byte(candU32>>24), byte(candU32>>16), byte(candU32>>8), byte(candU32))
				candStr := candIP.String()
				if candStr == v4.String() || !isUsableDeviceCandidateIP(candIP) || seenPeer[candStr] {
					continue
				}
				seenPeer[candStr] = true
				peerIPs = append(peerIPs, candStr)
			}
		}
	}
	return peerIPs, rndisSubnets, localIPs
}

func buildRNDISCandidateIPs(ifaces []netIfaceSnapshot, neighbors []arpNeighbor, excludeIP string) []string {
	peerIPs, rndisSubnets, localIPs := extractRNDISCandidatesFromInterfaces(ifaces)
	inRNDISSubnet := func(ipStr string) bool {
		ip := net.ParseIP(ipStr)
		if ip == nil {
			return false
		}
		for _, sn := range rndisSubnets {
			if sn.Contains(ip) {
				return true
			}
		}
		return false
	}

	var out []string
	seen := make(map[string]bool)
	add := func(raw string) {
		if len(out) >= maxDiscoveryCandidates {
			return
		}
		ip := net.ParseIP(strings.TrimSpace(raw))
		if !isUsableDeviceCandidateIP(ip) {
			return
		}
		s := ip.To4().String()
		if s == excludeIP || localIPs[s] || seen[s] {
			return
		}
		seen[s] = true
		out = append(out, s)
	}

	// Priority 1a: ARP neighbors with ArkEPass MAC (02:e5:50:...) inside an RNDIS subnet
	for _, nb := range neighbors {
		if isArkEPassMAC(nb.MAC) && inRNDISSubnet(nb.IP) {
			add(nb.IP)
		}
	}
	// Priority 1b: ARP neighbors with ArkEPass MAC (02:e5:50:...) on any LAN/Wi-Fi subnet
	for _, nb := range neighbors {
		if isArkEPassMAC(nb.MAC) {
			add(nb.IP)
		}
	}
	// Priority 2: Peer IPs derived from local RNDIS / 02:e5:50 / 192.168.7.x interfaces
	for _, p := range peerIPs {
		add(p)
	}
	// Priority 3: Other ARP neighbors inside detected RNDIS subnets
	for _, nb := range neighbors {
		if inRNDISSubnet(nb.IP) {
			add(nb.IP)
		}
	}
	// Priority 4: Default RNDIS IP fallback
	add(DefaultDeviceIP)
	return out
}

func discoverRNDISCandidateIPs(excludeIP string) []string {
	return buildRNDISCandidateIPs(snapshotNetInterfaces(), readARPNeighborsPlatform(), excludeIP)
}

func isArkEPassProbeResponse(statusCode int, contentType string, body string) bool {
	if statusCode != http.StatusOK {
		return false
	}
	trimmed := strings.TrimSpace(body)
	if trimmed == "" {
		return false
	}
	ctLower := strings.ToLower(contentType)
	lower := strings.ToLower(trimmed)
	if strings.Contains(ctLower, "text/html") ||
		strings.HasPrefix(lower, "<") ||
		strings.Contains(lower, "<html") ||
		strings.Contains(lower, "<!doctype") {
		return false
	}
	if strings.HasPrefix(trimmed, "{") {
		var obj map[string]any
		if err := json.Unmarshal([]byte(trimmed), &obj); err == nil {
			if dev, ok := obj["device"].(string); ok && strings.Contains(strings.ToLower(dev), "arkepass") {
				return true
			}
			_, hasBootApp := obj["boot_app"]
			_, hasUptime := obj["uptime_ms"]
			if hasBootApp && hasUptime {
				return true
			}
			_, hasOpCount := obj["op_count"]
			_, hasBatMV := obj["bat_mv"]
			if hasOpCount && hasBatMV {
				return true
			}
			return false
		}
	}
	if strings.Contains(lower, "arkepass") ||
		strings.Contains(lower, "f1c200s") ||
		strings.Contains(lower, "f1c100s") ||
		strings.Contains(lower, "epass") {
		return true
	}
	if strings.Contains(lower, "freertos") &&
		(strings.Contains(lower, "cpu") || strings.Contains(lower, "uptime") || strings.Contains(lower, "heap")) {
		return true
	}
	return false
}

func parseDeviceModel(txt, tag string) string {
	lower := strings.ToLower(txt)
	if strings.Contains(lower, "b0.1") || strings.Contains(lower, "lcd10") || strings.Contains(lower, "800x1280") {
		return "ArkEPass B0.1 (10\" 800×1280)"
	}
	if strings.Contains(lower, "f1c200s") {
		return "ArkEPass F1C200s"
	}
	if strings.Contains(lower, "f1c100s") {
		return "ArkEPass F1C100s"
	}
	return "ArkEPass (" + tag + ")"
}

func extractKeyToken(txt, key string) string {
	prefix := strings.ToLower(key) + "="
	for _, field := range strings.Fields(txt) {
		clean := strings.Trim(field, "()[],;\"'")
		if strings.HasPrefix(strings.ToLower(clean), prefix) {
			return strings.TrimSpace(clean[len(prefix):])
		}
	}
	return ""
}

func parseRemoteDeviceMeta(infoTxt, syscfgTxt string) (model, kernel, arch, screen, display string) {
	combined := infoTxt + " " + syscfgTxt
	lower := strings.ToLower(combined)

	rev := extractKeyToken(syscfgTxt, "rev")
	scr := extractKeyToken(syscfgTxt, "screen")
	scrLower := strings.ToLower(scr)

	if strings.Contains(lower, "b0.1") || scrLower == "lcd10" || strings.Contains(lower, "800x1280") {
		model = "ArkEPass B0.1 (10\" 800×1280)"
		screen = "800x1280"
	} else if strings.Contains(lower, "f1c200s") {
		if rev != "" {
			model = "ArkEPass F1C200s " + rev
		} else {
			model = "ArkEPass F1C200s"
		}
		screen = "360x640"
	} else if strings.Contains(lower, "f1c100s") {
		if rev != "" {
			model = "ArkEPass F1C100s " + rev
		} else {
			model = "ArkEPass F1C100s"
		}
		screen = "360x640"
	} else if scr != "" || rev != "" {
		screen = "360x640"
	}

	if scr != "" && scrLower != "unknown" {
		if screen == "" {
			if scrLower == "lcd10" {
				screen = "800x1280"
			} else {
				screen = "360x640"
			}
		}
		display = screen + " (" + scr + ")"
	} else if screen != "" {
		display = screen
	}

	if strings.Contains(lower, "arm926ej-s") {
		arch = "ARM926EJ-S"
	} else if strings.Contains(lower, "armv5tejl") {
		arch = "armv5tejl"
	}
	if strings.Contains(lower, "arkepass rtos") || strings.Contains(lower, "freertos") {
		kernel = "ArkEPass RTOS (FreeRTOS)"
	}
	return
}

func probeDeviceBaseURL(baseURL string, tag string, timeout time.Duration) (string, bool) {
	cli := deviceHTTPClient(timeout)
	cli.CheckRedirect = func(*http.Request, []*http.Request) error {
		return http.ErrUseLastResponse
	}
	base := strings.TrimRight(baseURL, "/")
	var txt string
	matched := false
	for _, path := range []string{"/api/info", "/api/cmd?c=info"} {
		resp, err := cli.Get(base + path)
		if err != nil {
			continue
		}
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 4096))
		ct := resp.Header.Get("Content-Type")
		code := resp.StatusCode
		resp.Body.Close()
		s := strings.TrimSpace(string(body))
		if isArkEPassProbeResponse(code, ct, s) {
			txt = s
			matched = true
			break
		}
	}
	if !matched {
		return "", false
	}
	if resp2, err2 := cli.Get(base + "/api/cmd?c=syscfg"); err2 == nil {
		if resp2.StatusCode == http.StatusOK {
			b2, _ := io.ReadAll(io.LimitReader(resp2.Body, 1024))
			txt += " " + string(b2)
		}
		resp2.Body.Close()
	}
	return parseDeviceModel(txt, tag), true
}

func (a *AppState) probeSingleDeviceIP(ip string, timeout time.Duration) (string, bool) {
	if a.deviceProbeFn != nil {
		return a.deviceProbeFn(ip, timeout)
	}
	tag := "RNDIS"
	if ip != DefaultDeviceIP {
		tag = "Wi-Fi"
	}
	return probeDeviceBaseURL("http://"+ip, tag, timeout)
}

func (a *AppState) getDiscoveryCandidates(excludeIP string) []string {
	if a.discoverCandidatesFn != nil {
		return a.discoverCandidatesFn(excludeIP)
	}
	return discoverRNDISCandidateIPs(excludeIP)
}

func (a *AppState) setTargetIP(raw string) (string, error) {
	ip, err := ValidateDeviceIP(raw)
	if err != nil {
		return "", err
	}
	a.mu.Lock()
	prev := a.targetIP
	a.targetIP = ip
	a.rndisFailStreak = 0
	a.rndisSuppressUntil = time.Time{}
	if prev != ip {
		a.rndis.Online = false
		a.rndis.IP = ip
	}
	a.mu.Unlock()

	a.onTargetIPChangedPlatform(ip, prev != ip)

	if prev != ip {
		mode := "Wi-Fi 局域网"
		if ip == DefaultDeviceIP {
			mode = "USB RNDIS"
		}
		a.appendLog(fmt.Sprintf("[网络] 已切换设备目标 IP -> %s (%s)", ip, mode))
		if a.biliTunnel.IsRunning() {
			a.biliTunnel.Stop()
			_ = a.biliTunnel.Start(fmt.Sprintf("%s:%d", ip, TunnelTCPPort), a.appendLog)
		}
	}
	// Probe the newly selected IP directly without immediately overriding user selection.
	a.probeDeviceAsync(true, false)
	return ip, nil
}

func (a *AppState) tryDiscoverAndSwitchDevice(failedIP string) (newIP, model string, candidates []string, switched bool) {
	candidates = a.getDiscoveryCandidates(failedIP)
	for _, cand := range candidates {
		if a.getTargetIP() != failedIP {
			return "", "", candidates, false
		}
		m, ok := a.probeSingleDeviceIP(cand, 550*time.Millisecond)
		if !ok {
			continue
		}
		a.mu.Lock()
		if a.targetIP != failedIP || a.isUSBRndisSuppressedLocked(cand) {
			a.mu.Unlock()
			return "", "", candidates, false
		}
		a.targetIP = cand
		a.rndis = rndisStatus{Online: true, IP: cand, Model: m}
		a.rndisFailStreak = 0
		a.mu.Unlock()

		a.onTargetIPChangedPlatform(cand, cand != failedIP)
		if a.biliTunnel != nil && a.biliTunnel.IsRunning() {
			a.biliTunnel.Stop()
			_ = a.biliTunnel.Start(fmt.Sprintf("%s:%d", cand, TunnelTCPPort), a.appendLog)
		}
		a.appendLog(fmt.Sprintf("[RNDIS] 自动发现设备 IP: %s (%s)，已自动切换目标地址", cand, m))
		a.refreshWifiStatusAsync(false)
		a.refreshDeviceMetaAsync()
		if _, curEpm, _, _, _ := a.appStore.Snapshot(); !curEpm.Connected {
			a.maybeAutoSyncDeviceTime("http:" + cand)
		}
		return cand, m, candidates, true
	}
	return "", "", candidates, false
}

func (a *AppState) probeRndisAsync(verbose bool) {
	a.probeDeviceAsync(verbose, true)
}

func (a *AppState) probeDeviceAsync(verbose bool, allowFallback bool) {
	a.mu.Lock()
	if !verbose && a.rndisProbing {
		a.mu.Unlock()
		return
	}
	a.rndisProbing = true
	a.mu.Unlock()

	go func() {
		defer func() {
			a.mu.Lock()
			a.rndisProbing = false
			a.mu.Unlock()
		}()
		a.probeDeviceSync(verbose, allowFallback)
	}()
}

func (a *AppState) probeDeviceSync(verbose bool, allowFallback bool) (online bool, ip string, model string, discovered bool) {
	ip = a.getTargetIP()
	a.mu.Lock()
	gen := a.deviceSwitchGen
	if a.isUSBRndisSuppressedLocked(ip) {
		a.mu.Unlock()
		return false, ip, "", false
	}
	a.mu.Unlock()
	isWifiIP := ip != DefaultDeviceIP
	tag := "RNDIS"
	if isWifiIP {
		tag = "Wi-Fi"
	}
	m, ok := a.probeSingleDeviceIP(ip, 900*time.Millisecond)
	if !ok {
		a.mu.Lock()
		sameTarget := a.targetIP == ip && a.deviceSwitchGen == gen
		failStreak := 0
		if sameTarget {
			a.rndis.Online = false
			a.rndis.IP = ip
			a.rndisFailStreak++
			failStreak = a.rndisFailStreak
		}
		a.mu.Unlock()

		if sameTarget && allowFallback && (!isWifiIP || verbose || failStreak >= wifiFallbackFailThreshold) {
			if newIP, newModel, _, switched := a.tryDiscoverAndSwitchDevice(ip); switched {
				return true, newIP, newModel, true
			}
		}
		if verbose {
			a.appendLog(fmt.Sprintf("[%s] 未检测到 %s 设备", tag, ip))
		}
		return false, ip, "", false
	}

	a.mu.Lock()
	if a.isUSBRndisSuppressedLocked(ip) || a.deviceSwitchGen != gen {
		a.mu.Unlock()
		return false, ip, "", false
	}
	wasOnline := a.rndis.Online
	wifiEmpty := a.wifiStatus.UpdatedAt == ""
	metaEmpty := !a.httpOTA.Available || len(a.remoteApps) == 0 || a.remoteBootApp == "" || a.rndis.Screen == "" || a.rndis.Arch == ""
	if a.targetIP == ip {
		prev := a.rndis
		a.rndis = rndisStatus{Online: true, IP: ip, Model: m}
		if prev.IP == ip {
			if prev.Model != "" && strings.HasPrefix(m, "ArkEPass (") {
				a.rndis.Model = prev.Model
			}
			a.rndis.Kernel = prev.Kernel
			a.rndis.Arch = prev.Arch
			a.rndis.Screen = prev.Screen
			a.rndis.Display = prev.Display
		}
		a.rndisFailStreak = 0
	}
	a.mu.Unlock()
	if verbose {
		a.appendLog(fmt.Sprintf("[%s] 设备在线: http://%s (%s)", tag, ip, m))
	}
	if verbose || !wasOnline || wifiEmpty {
		a.refreshWifiStatusAsync(false)
	}
	if verbose || !wasOnline || metaEmpty {
		a.refreshDeviceMetaAsync()
	}
	if _, curEpm, _, _, _ := a.appStore.Snapshot(); !curEpm.Connected {
		a.maybeAutoSyncDeviceTime("http:" + ip)
	}
	return true, ip, m, false
}

func (a *AppState) refreshDeviceMetaAsync() {
	go func() {
		a.mu.Lock()
		gen := a.deviceSwitchGen
		a.mu.Unlock()
		infoOut, _, infoErr := a.execRemoteCommandTimeout("info", 3*time.Second)
		syscfgOut, _, sysErr := a.execRemoteCommandTimeout("syscfg", 3*time.Second)
		if infoErr == nil || sysErr == nil {
			model, kernel, arch, screen, display := parseRemoteDeviceMeta(infoOut, syscfgOut)
			a.mu.Lock()
			if a.deviceSwitchGen != gen {
				a.mu.Unlock()
				return
			}
			if a.rndis.Online {
				if model != "" {
					a.rndis.Model = model
				}
				if kernel != "" {
					a.rndis.Kernel = kernel
				}
				if arch != "" {
					a.rndis.Arch = arch
				}
				if screen != "" {
					a.rndis.Screen = screen
				}
				if display != "" {
					a.rndis.Display = display
				}
			}
			a.mu.Unlock()
		}
		if out, _, err := a.execRemoteCommandTimeout("ota status", 4*time.Second); err == nil {
			st := ParseOTAStatusOutput(out)
			if st.Available {
				a.mu.Lock()
				if a.deviceSwitchGen == gen {
					a.httpOTA = st
				}
				a.mu.Unlock()
				if a.appStore != nil {
					_, curDev, _, _, _ := a.appStore.Snapshot()
					if curDev.Connected && curDev.Serial != "" {
						a.reportEPMTelemetryAsync(&curDev)
					}
				}
			}
		}
		if out, _, err := a.execRemoteCommandTimeout("app list", 3*time.Second); err == nil {
			if apps := ParseAppListOutput(out); len(apps) > 0 {
				a.mu.Lock()
				if a.deviceSwitchGen == gen {
					a.remoteApps = apps
				}
				a.mu.Unlock()
			}
		}
		if out, _, err := a.execRemoteCommandTimeout("bootapp", 3*time.Second); err == nil {
			if ba := ParseBootAppOutput(out); ba != "" {
				a.mu.Lock()
				if a.deviceSwitchGen == gen {
					a.remoteBootApp = ba
				}
				a.mu.Unlock()
			}
		}
	}()
}

func (a *AppState) refreshWifiStatusAsync(verbose bool) {
	go func() {
		_, _ = a.fetchWifiStatus(verbose)
	}()
}

func (a *AppState) fetchWifiStatus(verbose bool) (WifiStatus, error) {
	a.mu.Lock()
	gen := a.deviceSwitchGen
	a.mu.Unlock()
	out, via, err := a.execRemoteCommandTimeout("wifi status", 5*time.Second)
	if err != nil {
		if verbose {
			a.appendLog("[Wi-Fi] 获取状态失败: " + err.Error())
		}
		return WifiStatus{}, err
	}
	st, perr := ParseWifiStatusOutput(out)
	if perr != nil {
		a.mu.Lock()
		if a.deviceSwitchGen == gen {
			a.wifiLastErr = perr.Error()
		}
		a.mu.Unlock()
		if verbose {
			a.appendLog("[Wi-Fi] " + perr.Error())
		}
		return st, perr
	}
	st.UpdatedAt = time.Now().Format("15:04:05")
	a.mu.Lock()
	if a.deviceSwitchGen == gen {
		a.wifiStatus = st
		a.wifiLastErr = ""
	}
	a.mu.Unlock()
	if verbose {
		a.appendLog(fmt.Sprintf("[Wi-Fi:%s] state=%s hw=%v ssid=%s ip=%s rssi=%d", via, st.State, st.HWReady, st.SSID, st.IP, st.RSSI))
	}
	return st, nil
}

func (a *AppState) refreshBambuDevices() {
	a.mu.Lock()
	sess := a.bambuSess
	a.bambuBusy = true
	a.bambuStatus = "正在拉取拓竹云端打印机列表并扫描局域网 SSDP..."
	a.mu.Unlock()

	if sess == nil {
		a.mu.Lock()
		a.bambuBusy = false
		a.bambuStatus = "请先登录拓竹账号。"
		a.mu.Unlock()
		return
	}

	devs, err := a.bambuClient.FetchDevices(sess)
	if err != nil {
		a.appendLog("[拓竹账号] 获取打印机失败: " + err.Error())
		a.mu.Lock()
		a.bambuBusy = false
		a.bambuStatus = "获取打印机失败: " + err.Error()
		a.mu.Unlock()
		return
	}

	lanMap := DiscoverLANPrinters(2 * time.Second)
	for i := range devs {
		if ip, ok := lanMap[devs[i].Serial]; ok {
			devs[i].LANIP = ip
		} else if ip, _ := FetchPrinterLANInfoViaCloud(sess, devs[i].Serial); ip != "" {
			devs[i].LANIP = ip
		}
	}
	a.onBambuDevicesRefreshedPlatform(devs)

	a.mu.Lock()
	a.bambuDevices = devs
	a.bambuBusy = false
	if len(devs) == 0 {
		a.bambuStatus = "该账号下未发现绑定打印机。"
	} else {
		a.bambuStatus = fmt.Sprintf("已发现 %d 台拓竹打印机，选中后点击「一键写入设备」即可。", len(devs))
	}
	a.mu.Unlock()
	a.appendLog(fmt.Sprintf("[拓竹账号] 已识别 %d 台打印机。", len(devs)))
}

// execRemoteCommand sends a CLI command over the active transport (USB EPM or HTTP RNDIS/Wi-Fi)
// and transparently falls back to the secondary transport without blocking EPM on dead HTTP IPs.
func (a *AppState) execRemoteCommand(cmd string) (string, string, error) {
	return a.execRemoteCommandTimeout(cmd, 5000*time.Millisecond)
}

func (a *AppState) execRemoteCommandTimeout(cmd string, timeout time.Duration) (string, string, error) {
	cmd = strings.TrimSpace(cmd)
	if cmd == "" {
		return "", "", fmt.Errorf("命令为空")
	}
	if timeout <= 0 {
		timeout = 5000 * time.Millisecond
	}

	a.mu.Lock()
	rndisOnline := a.rndis.Online
	ip := a.targetIP
	remoteHTTPBaseURLFn := a.remoteHTTPBaseURLFn
	a.mu.Unlock()
	if ip == "" {
		ip = DefaultDeviceIP
	}
	via := "RNDIS"
	if ip != DefaultDeviceIP {
		via = "Wi-Fi"
	}

	_, epmDev, _, _, _ := a.appStore.Snapshot()
	epmConnected := epmDev.Connected
	caps := a.platformCapabilities()
	// On mobile (Android/iOS), there is no USB RNDIS NIC at 192.168.7.1; skip hopeless
	// 1.5s HTTP dials to DefaultDeviceIP while keeping explicit Wi-Fi LAN IP HTTP enabled.
	skipHTTP := caps.Mobile && isUSBRNDISIP(ip) && remoteHTTPBaseURLFn == nil

	tryHTTP := func() (string, string, error) {
		if skipHTTP {
			return "", "", fmt.Errorf("移动端未配置 Wi-Fi 局域网目标 IP")
		}
		cli := deviceHTTPClient(timeout)
		baseURL := "http://" + ip
		if remoteHTTPBaseURLFn != nil {
			if custom := strings.TrimRight(strings.TrimSpace(remoteHTTPBaseURLFn(ip)), "/"); custom != "" {
				baseURL = custom
			}
		}
		u := baseURL + "/api/cmd?c=" + url.QueryEscape(cmd)
		resp, err := cli.Get(u)
		if err != nil {
			return "", "", err
		}
		defer resp.Body.Close()
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 16384))
		a.mu.Lock()
		if a.targetIP == ip && !a.isUSBRndisSuppressedLocked(ip) {
			a.rndis.Online = true
			a.rndis.IP = ip
		}
		a.mu.Unlock()
		return string(body), via, nil
	}

	tryEPM := func() (string, string, error) {
		out, err := a.appStore.ExecCommandTimeout(cmd, uint32(timeout.Milliseconds()))
		if err != nil {
			return "", "", err
		}
		return out, "EPM", nil
	}

	// Only prefer HTTP first when RNDIS/Wi-Fi HTTP is confirmed online and EPM is not active.
	// Otherwise try EPM first (fails in <2ms when unplugged), avoiding 5s~22s HTTP stalls on EPM devices.
	if rndisOnline && !epmConnected && !skipHTTP {
		if out, v, err := tryHTTP(); err == nil {
			return out, v, nil
		}
		out, v, err := tryEPM()
		if err == nil {
			a.mu.Lock()
			if a.targetIP == ip {
				a.rndis.Online = false
			}
			a.mu.Unlock()
			return out, v, nil
		}
		return "", "", fmt.Errorf("未检测到 %s (%s) 或 USB EPM 设备（%v）", via, ip, err)
	}

	out, v, err := tryEPM()
	if err == nil {
		a.mu.Lock()
		a.clearUSBRndisOnlineLocked(0)
		a.mu.Unlock()
		return out, v, nil
	}
	if !skipHTTP {
		if outH, vH, errH := tryHTTP(); errH == nil {
			a.appStore.MarkDisconnected("当前通过 " + vH + " 通信（ePass WebUSB 未连接）")
			return outH, vH, nil
		}
	}
	if skipHTTP {
		return "", "", fmt.Errorf("未检测到 USB EPM 设备（如需无线遥控请先设置设备 Wi-Fi 局域网 IP：%v）", err)
	}
	return "", "", fmt.Errorf("未检测到 %s (%s) 或 USB EPM 设备（%v）", via, ip, err)
}

const autoTimeSyncInterval = 10 * time.Minute

// formatTimeSetCommand builds the firmware CLI command (`time set <unix_epoch_sec> <tz_offset_hours>`)
// and human-readable timestamp display for the given instant.
func formatTimeSetCommand(now time.Time) (cmd string, tzHours int, display string) {
	_, offSec := now.Zone()
	if offSec >= 0 {
		tzHours = (offSec + 1800) / 3600
	} else {
		tzHours = (offSec - 1800) / 3600
	}
	if tzHours < -12 {
		tzHours = -12
	} else if tzHours > 14 {
		tzHours = 14
	}
	cmd = fmt.Sprintf("time set %d %d", now.Unix(), tzHours)
	tzStr := fmt.Sprintf("UTC+%d", tzHours)
	if tzHours < 0 {
		tzStr = fmt.Sprintf("UTC%d", tzHours)
	}
	display = fmt.Sprintf("%s (%s)", now.Format("2006-01-02 15:04:05"), tzStr)
	return cmd, tzHours, display
}

func epmTimeSyncKey(dev *EPMDeviceInfo, fallbackID string) string {
	if dev != nil {
		if s := strings.TrimSpace(dev.Serial); s != "" {
			return "epm:" + s
		}
		if id := strings.TrimSpace(dev.DeviceID); id != "" {
			return "epm:" + id
		}
	}
	if fb := strings.TrimSpace(fallbackID); fb != "" {
		return "epm:" + fb
	}
	if sel := strings.TrimSpace(GetSelectedEPMDeviceID()); sel != "" {
		return "epm:" + sel
	}
	return "epm:default"
}

// syncDeviceTime synchronizes the host clock to the connected ArkEPass device via EPM CLI
// (`time set <epoch> <tz_hours>`) or HTTP (`GET /api/time?epoch=...&tz=...`).
func (a *AppState) syncDeviceTime(force bool) (string, error) {
	return a.syncDeviceTimeWithKey(force, "", 0)
}

func (a *AppState) syncDeviceTimeWithKey(force bool, targetKey string, expectedGen uint64) (string, error) {
	now := time.Now()
	cmd, tzHours, display := formatTimeSetCommand(now)

	_, epmDev, _, _, _ := a.appStore.Snapshot()
	a.mu.Lock()
	rndisOnline := a.rndis.Online
	ip := a.targetIP
	remoteHTTPBaseURLFn := a.remoteHTTPBaseURLFn
	a.mu.Unlock()
	if ip == "" {
		ip = DefaultDeviceIP
	}
	caps := a.platformCapabilities()
	skipHTTP := caps.Mobile && isUSBRNDISIP(ip) && remoteHTTPBaseURLFn == nil

	var (
		via    string
		synced bool
		err    error
	)

	// When only HTTP (RNDIS / Wi-Fi) is online, prefer the dedicated lightweight /api/time endpoint.
	if !epmDev.Connected && rndisOnline && !skipHTTP {
		cli := deviceHTTPClient(3500 * time.Millisecond)
		baseURL := "http://" + ip
		if remoteHTTPBaseURLFn != nil {
			if custom := strings.TrimRight(strings.TrimSpace(remoteHTTPBaseURLFn(ip)), "/"); custom != "" {
				baseURL = custom
			}
		}
		u := fmt.Sprintf("%s/api/time?epoch=%d&tz=%d", baseURL, now.Unix(), tzHours)
		if resp, herr := cli.Get(u); herr == nil {
			body, _ := io.ReadAll(io.LimitReader(resp.Body, 4096))
			resp.Body.Close()
			if resp.StatusCode == http.StatusOK && !strings.Contains(string(body), `"ok":false`) {
				via = "RNDIS"
				if ip != DefaultDeviceIP {
					via = "Wi-Fi"
				}
				synced = true
			} else {
				err = fmt.Errorf("HTTP /api/time 返回 %d", resp.StatusCode)
			}
		} else {
			err = herr
		}
	}

	if !synced {
		var out string
		out, via, err = a.execRemoteCommandTimeout(cmd, 3500*time.Millisecond)
		if err == nil {
			if strings.Contains(strings.ToLower(out), "unknown command") {
				err = fmt.Errorf("当前设备固件暂不支持 time set 校时指令")
			} else {
				synced = true
			}
		}
	}

	if !synced {
		return "", err
	}

	a.mu.Lock()
	if !force && expectedGen != 0 && a.deviceSwitchGen != expectedGen {
		a.mu.Unlock()
		return display, nil
	}
	key := strings.TrimSpace(targetKey)
	if key == "" {
		if epmDev.Connected {
			key = epmTimeSyncKey(&epmDev, "")
		} else {
			key = "http:" + ip
		}
	}
	a.lastTimeSyncKey = key
	a.lastTimeSyncAt = now
	a.lastTimeSyncDisplay = display
	a.mu.Unlock()

	if force {
		a.appendLog(fmt.Sprintf("[设备校时] 已同步设备时间: %s (%s)", display, via))
	} else {
		a.appendLog(fmt.Sprintf("[自动校时] 已同步设备时间: %s", display))
	}
	return display, nil
}

// maybeAutoSyncDeviceTime triggers a non-blocking automatic clock sync when a device first
// connects or switches, throttled to at most once every 10 minutes per deviceKey.
func (a *AppState) maybeAutoSyncDeviceTime(deviceKey string) {
	key := strings.TrimSpace(deviceKey)
	if key == "" {
		return
	}
	a.mu.Lock()
	if a.busy || a.timeSyncInFlight {
		a.mu.Unlock()
		return
	}
	if strings.EqualFold(a.lastTimeSyncKey, key) &&
		!a.lastTimeSyncAt.IsZero() &&
		time.Since(a.lastTimeSyncAt) < autoTimeSyncInterval {
		a.mu.Unlock()
		return
	}
	a.timeSyncInFlight = true
	gen := a.deviceSwitchGen
	a.mu.Unlock()

	go func() {
		defer func() {
			a.mu.Lock()
			a.timeSyncInFlight = false
			a.mu.Unlock()
		}()
		_, _ = a.syncDeviceTimeWithKey(false, key, gen)
	}()
}

type otaProgressReader struct {
	r       io.Reader
	total   int
	done    int
	lastPct int
	onPct   func(pct int, done, total int)
}

func (pr *otaProgressReader) Read(p []byte) (int, error) {
	n, err := pr.r.Read(p)
	if n > 0 {
		pr.done += n
		if pr.total > 0 && pr.onPct != nil {
			pct := 6 + (pr.done*48)/pr.total
			if pct >= pr.lastPct+3 || pr.done >= pr.total {
				pr.lastPct = pct
				pr.onPct(pct, pr.done, pr.total)
			}
		}
	}
	return n, err
}

func (a *AppState) startSmartOTAUpgrade(pkg *FirmwarePackage, autoReboot bool) {
	finish := func(err error) {
		a.mu.Lock()
		a.busy = false
		a.mu.Unlock()
		if err == nil {
			time.Sleep(1800 * time.Millisecond)
			a.probeEpmAsync(false)
			a.probeRndisAsync(false)
		}
	}

	_, epmDev, _, _, _ := a.appStore.Snapshot()
	if epmDev.Connected {
		a.appStore.StartOTAUpgrade(pkg, autoReboot, a.setProgress, finish)
		return
	}

	ip := a.getTargetIP()
	if a.platformCapabilities().Mobile && isUSBRNDISIP(ip) {
		err := fmt.Errorf("未检测到 USB OTG (EPM) 设备，也未配置板载 Wi-Fi 局域网 IP")
		a.setProgress(0, err.Error(), "[OTA 升级] "+err.Error())
		finish(err)
		return
	}
	via := "USB RNDIS"
	if ip != DefaultDeviceIP {
		via = "Wi-Fi 局域网"
	}

	go func() {
		var finalErr error
		defer func() { finish(finalErr) }()

		a.setProgress(4, fmt.Sprintf("正在通过 %s (%s) 上传固件包 (%.2f MB)...", via, ip, float64(len(pkg.Raw))/(1024*1024)),
			fmt.Sprintf("[OTA 升级:%s] 尝试 HTTP 直传 %s (%d B) -> http://%s/api/ota/upload", via, pkg.ReleaseTag, len(pkg.Raw), ip))

		pr := &otaProgressReader{
			r:       bytes.NewReader(pkg.Raw),
			total:   len(pkg.Raw),
			lastPct: 6,
			onPct: func(pct, done, total int) {
				a.setProgress(pct, fmt.Sprintf("正在上传 OTA 固件包 (%s)... %.2f / %.2f MB",
					via, float64(done)/(1024*1024), float64(total)/(1024*1024)), "")
			},
		}

		req, err := http.NewRequest("POST", "http://"+ip+"/api/ota/upload", pr)
		if err != nil {
			finalErr = err
			a.setProgress(0, "OTA 请求创建失败: "+err.Error(), "[OTA 升级] "+err.Error())
			return
		}
		req.ContentLength = int64(len(pkg.Raw))
		req.Header.Set("Content-Type", "application/octet-stream")

		upCli := deviceHTTPClient(90 * time.Second)
		resp, err := upCli.Do(req)
		if err != nil {
			finalErr = err
			a.setProgress(0, "HTTP OTA 上传失败: "+err.Error(), "[OTA 升级] 上传连接失败: "+err.Error())
			return
		}
		bodyBytes, _ := io.ReadAll(io.LimitReader(resp.Body, 4096))
		resp.Body.Close()

		var upRes struct {
			OK    bool   `json:"ok"`
			Bytes int    `json:"bytes"`
			Error string `json:"error"`
		}
		_ = json.Unmarshal(bodyBytes, &upRes)

		if resp.StatusCode != 200 || !upRes.OK {
			// Legacy firmware without POST /api/ota/upload returns /api/status JSON without "ok":true.
			isLegacyFallback := upRes.Error == "" && strings.Contains(string(bodyBytes), "\"device\"")
			if isLegacyFallback && ip == DefaultDeviceIP {
				a.setProgress(12, "检测到旧版固件，正在自动切换 USB 至 EPM 模式进行 OTA...",
					"[OTA 升级] 板端旧固件暂不支持 HTTP OTA，发送 `usb mode epm` 自动切至 EPM 通道...")
				shortCli := deviceHTTPClient(1500 * time.Millisecond)
				if r2, e2 := shortCli.Get("http://" + ip + "/api/cmd?c=" + url.QueryEscape("usb mode epm")); e2 == nil {
					_, _ = io.ReadAll(io.LimitReader(r2.Body, 256))
					r2.Body.Close()
				}
				a.mu.Lock()
				a.clearUSBRndisOnlineLocked(usbRNDISSwitchSuppressWindow)
				a.mu.Unlock()
				epmReady := false
				for i := 0; i < 20; i++ {
					time.Sleep(500 * time.Millisecond)
					if a.appStore.Ping() == nil {
						epmReady = true
						break
					}
				}
				if !epmReady {
					finalErr = fmt.Errorf("自动切换 EPM 模式超时，请手动切换设备到 EPM 模式后重试")
					a.setProgress(0, finalErr.Error(), "[OTA 升级] "+finalErr.Error())
					return
				}
				doneCh := make(chan error, 1)
				a.appStore.StartOTAUpgrade(pkg, autoReboot, a.setProgress, func(e error) { doneCh <- e })
				finalErr = <-doneCh
				return
			}
			if isLegacyFallback {
				finalErr = fmt.Errorf("当前板端旧固件暂不支持 Wi-Fi 无线 OTA，请插 USB 线完成本次升级（升级后即支持无线 OTA）")
			} else if upRes.Error != "" {
				finalErr = fmt.Errorf("板端接收 OTA 文件失败: %s", upRes.Error)
			} else {
				finalErr = fmt.Errorf("板端接收 OTA 文件失败 (HTTP %d): %s", resp.StatusCode, strings.TrimSpace(string(bodyBytes)))
			}
			a.setProgress(0, finalErr.Error(), "[OTA 升级] "+finalErr.Error())
			return
		}

		a.setProgress(56, "上传完成，启动板端 A/B 槽位擦写与 CRC32 回读校验...",
			fmt.Sprintf("[OTA 升级:%s] 上传完成 (%d B)，触发板端 /api/ota/flash...", via, upRes.Bytes))

		ctrlCli := deviceHTTPClient(8 * time.Second)
		fResp, err := ctrlCli.Post("http://"+ip+"/api/ota/flash", "application/json", nil)
		if err != nil {
			finalErr = err
			a.setProgress(0, "触发板端 OTA 擦写失败: "+err.Error(), "[OTA 升级] "+err.Error())
			return
		}
		fBody, _ := io.ReadAll(io.LimitReader(fResp.Body, 2048))
		fResp.Body.Close()
		var fRes struct {
			OK    bool   `json:"ok"`
			Error string `json:"error"`
		}
		_ = json.Unmarshal(fBody, &fRes)
		if !fRes.OK {
			msg := fRes.Error
			if msg == "" {
				msg = strings.TrimSpace(string(fBody))
			}
			finalErr = fmt.Errorf("板端启动 OTA 擦写失败: %s", msg)
			a.setProgress(0, finalErr.Error(), "[OTA 升级] "+finalErr.Error())
			return
		}

		deadline := time.Now().Add(150 * time.Second)
		lastStage := ""
		flashOK := false
		for time.Now().Before(deadline) {
			time.Sleep(500 * time.Millisecond)
			pResp, perr := ctrlCli.Get("http://" + ip + "/api/ota/progress")
			if perr != nil {
				continue
			}
			pBody, _ := io.ReadAll(io.LimitReader(pResp.Body, 2048))
			pResp.Body.Close()
			var pRes struct {
				Running bool   `json:"running"`
				Done    bool   `json:"done"`
				OK      bool   `json:"ok"`
				Pct     int    `json:"pct"`
				RC      int    `json:"rc"`
				Stage   string `json:"stage"`
				Error   string `json:"error"`
			}
			if json.Unmarshal(pBody, &pRes) != nil {
				continue
			}
			uiPct := 58 + (pRes.Pct*37)/100
			if uiPct > 95 {
				uiPct = 95
			}
			stg := pRes.Stage
			if stg == "" {
				stg = "板端正在擦写并校验 A/B 槽位..."
			}
			logLine := ""
			if stg != lastStage {
				lastStage = stg
				logLine = fmt.Sprintf("[OTA 升级:%s] %s (%d%%)", via, stg, pRes.Pct)
			}
			a.setProgress(uiPct, stg, logLine)
			if pRes.Done {
				if !pRes.OK {
					errTxt := pRes.Error
					if errTxt == "" {
						errTxt = fmt.Sprintf("板端 OTA 失败 (rc=%d)", pRes.RC)
					}
					finalErr = fmt.Errorf("%s", errTxt)
					a.setProgress(0, "OTA 写入失败: "+errTxt, "[OTA 升级] 失败: "+errTxt)
					return
				}
				flashOK = true
				break
			}
			if !pRes.Running && !pRes.Done {
				finalErr = fmt.Errorf("板端 OTA 任务意外中止")
				a.setProgress(0, finalErr.Error(), "[OTA 升级] "+finalErr.Error())
				return
			}
		}

		if !flashOK {
			finalErr = fmt.Errorf("等待板端 OTA 擦写完成超时（150 秒），请检查设备连接后刷新槽位状态")
			a.setProgress(0, finalErr.Error(), "[OTA 升级] "+finalErr.Error())
			return
		}

		if autoReboot {
			a.setProgress(97, "OTA 校验通过！正在重启进入新系统槽位...", "[OTA 升级] 校验通过，发送 reboot 试启动新槽位。")
			_, _, _ = a.execRemoteCommandTimeout("reboot", 3*time.Second)
			a.setProgress(100, "OTA 升级完成！设备正在重启进入新版本（异常将自动回滚）", "[OTA 升级] 已重启设备。")
		} else {
			a.setProgress(100, "OTA 写入并校验通过！重启设备即可进入新版本", "[OTA 升级] 写入完成，等待手动重启。")
		}
	}()
}

func (a *AppState) startBackgroundMonitors(stopCh <-chan struct{}) {
	caps := a.platformCapabilities()
	a.autoDiscoverFiles()
	a.probeEpmAsync(false)
	if caps.RNDIS {
		a.probeRndisAsync(false)
	}
	a.startPlatformMonitors(stopCh)

	// Quietly check for toolbox, firmware & cloud store updates in background if enabled
	if a.updater != nil && a.updater.Config().AutoCheck {
		go func() {
			time.Sleep(1800 * time.Millisecond)
			a.updater.CheckAsync(false, a.appendLog)
		}()
		if a.cloudStore != nil {
			go func() {
				time.Sleep(2400 * time.Millisecond)
				a.cloudStore.RefreshAppsAsync(a.appStore.MergeCloudApps, a.appendLog)
				a.cloudStore.RefreshOperatorsAsync(a.appendLog)
			}()
		}
	}

	// Auto-start reverse tunnel quietly on desktop so X2D RTSPS bridge & Bilibili work seamlessly
	if caps.Tunnel {
		go func() {
			time.Sleep(1200 * time.Millisecond)
			if !a.biliTunnel.IsRunning() {
				_ = a.biliTunnel.Start(fmt.Sprintf("%s:%d", a.getTargetIP(), TunnelTCPPort), a.appendLog)
			}
		}()
	}

	go func() {
		tick := time.NewTicker(4 * time.Second)
		defer tick.Stop()
		for {
			select {
			case <-stopCh:
				return
			case <-tick.C:
				if !a.isBackgroundMonitorPaused() {
					a.tickPlatformMonitors()
					if _, changed := a.refreshEPMDevices(); changed {
						a.probeEpmAsync(false)
					}
					if caps.RNDIS {
						// When an EPM device is already active on default IP, do not run ARP fallback
						// discovery that could hijack targetIP onto a different board's Wi-Fi IP.
						_, curEpm, _, _, _ := a.appStore.Snapshot()
						allowFallback := !curEpm.Connected
						a.probeDeviceAsync(false, allowFallback)
					} else if !isUSBRNDISIP(a.getTargetIP()) {
						a.probeDeviceAsync(false, false)
					}
				}
			}
		}
	}()
}

func (a *AppState) shutdown() {
	a.shutdownPlatform()
	if a.biliTunnel != nil {
		a.biliTunnel.Stop()
	}
}

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(v)
}

func readJSON(r *http.Request, dst any) {
	defer r.Body.Close()
	_ = json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(dst)
}

func saveUploadedFormFile(r *http.Request, maxBytes int64) (tmpPath, origName string, err error) {
	if err := r.ParseMultipartForm(maxBytes); err != nil {
		return "", "", fmt.Errorf("解析上传文件失败: %w", err)
	}
	f, hdr, err := r.FormFile("file")
	if err != nil {
		return "", "", fmt.Errorf("缺少上传文件字段 file: %w", err)
	}
	defer f.Close()

	origName = filepath.Base(hdr.Filename)
	if origName == "" || origName == "." || origName == string(filepath.Separator) {
		origName = "upload.bin"
	}
	tmpDir, err := os.MkdirTemp("", "arkepass-upload-*")
	if err != nil {
		return "", "", err
	}
	tmpPath = filepath.Join(tmpDir, origName)
	dst, err := os.Create(tmpPath)
	if err != nil {
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	if _, err := io.Copy(dst, io.LimitReader(f, maxBytes)); err != nil {
		_ = dst.Close()
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	if err := dst.Close(); err != nil {
		_ = os.RemoveAll(tmpDir)
		return "", "", err
	}
	return tmpPath, origName, nil
}

func (a *AppState) startHTTPServer() (string, *http.Server, error) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return "", nil, err
	}
	mux := http.NewServeMux()

	// Serve embedded single-page WebUI
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" && r.URL.Path != "/index.html" {
			http.NotFound(w, r)
			return
		}
		data, err := webuiFS.ReadFile("webui/index.html")
		if err != nil {
			http.Error(w, err.Error(), 500)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(data)
	})

	mux.HandleFunc("/logo.png", func(w http.ResponseWriter, r *http.Request) {
		data, err := webuiFS.ReadFile("webui/logo.png")
		if err != nil {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "image/png")
		w.Header().Set("Cache-Control", "max-age=86400")
		_, _ = w.Write(data)
	})

	mux.HandleFunc("/favicon.ico", func(w http.ResponseWriter, r *http.Request) {
		data, err := webuiFS.ReadFile("webui/favicon.ico")
		if err != nil {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "image/x-icon")
		w.Header().Set("Cache-Control", "max-age=86400")
		_, _ = w.Write(data)
	})

	// App Store icon endpoint (bundled/local first, then cloud icon proxy/cache)
	mux.HandleFunc("/api/apps/icon/", func(w http.ResponseWriter, r *http.Request) {
		slug := strings.TrimPrefix(r.URL.Path, "/api/apps/icon/")
		cat, _, _, _, _ := a.appStore.Snapshot()
		for _, c := range cat {
			if c.Manifest.Slug == slug && len(c.IconPNG) > 0 {
				w.Header().Set("Content-Type", "image/png")
				w.Header().Set("Cache-Control", "max-age=3600")
				_, _ = w.Write(c.IconPNG)
				return
			}
		}
		if a.cloudStore != nil {
			if data, err := a.cloudStore.GetOrFetchAppIcon(slug); err == nil && len(data) > 0 {
				w.Header().Set("Content-Type", "image/png")
				w.Header().Set("Cache-Control", "max-age=3600")
				_, _ = w.Write(data)
				return
			}
		}
		http.NotFound(w, r)
	})

	// Operator preview image proxy/cache endpoint (long browser cache + upstream 6-way throttle)
	mux.HandleFunc("/api/store/operators/preview/", func(w http.ResponseWriter, r *http.Request) {
		opID := strings.TrimPrefix(r.URL.Path, "/api/store/operators/preview/")
		if a.cloudStore != nil && opID != "" {
			if data, mime, err := a.cloudStore.GetOrFetchOperatorPreview(opID); err == nil && len(data) > 0 {
				w.Header().Set("Content-Type", mime)
				w.Header().Set("Cache-Control", "public, max-age=86400")
				_, _ = w.Write(data)
				return
			}
		}
		http.NotFound(w, r)
	})

	// Paginated operator / theme / bootanim query endpoint
	mux.HandleFunc("/api/store/operators/page", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, CloudOperatorPage{Page: 1, PageSize: 24, TotalPages: 1, Factions: []string{}, Items: []CloudOperatorEntry{}})
			return
		}
		q := r.URL.Query()
		kind := strings.TrimSpace(q.Get("kind"))
		if kind == "" {
			kind = "all"
		}
		faction := strings.TrimSpace(q.Get("faction"))
		search := strings.TrimSpace(q.Get("q"))
		page, _ := strconv.Atoi(q.Get("page"))
		pageSize, _ := strconv.Atoi(q.Get("page_size"))
		_, epmDev, _, _, _ := a.appStore.Snapshot()
		res := a.cloudStore.QueryOperatorsPage(epmDev.InstalledOpsFlash, epmDev.InstalledOpsSD, kind, faction, search, page, pageSize)
		writeJSON(w, res)
	})

	// Unified live state polling endpoint
	mux.HandleFunc("/api/state", func(w http.ResponseWriter, r *http.Request) {
		since, _ := strconv.Atoi(r.URL.Query().Get("log_since"))

		cat, epmDev, toSD, _, _ := a.appStore.Snapshot()
		tRun, tReady, tAct, tTot := a.biliTunnel.Stats()
		caps := a.platformCapabilities()

		a.mu.Lock()
		var newLogs []logEntry
		for _, e := range a.logs {
			if e.Seq > since {
				newLogs = append(newLogs, e)
			}
		}
		fwSum := ""
		fwTag := ""
		if a.fwPkg != nil {
			fwSum = a.fwPkg.Summary()
			fwTag = a.fwPkg.ReleaseTag
		}
		sdSum := ""
		if a.sdImg != nil {
			sdSum = a.sdImg.Summary()
			if fwTag == "" {
				fwTag = a.sdImg.FWTag
			}
		}
		bundleName := ""
		if a.bundlePath != "" {
			bundleName = filepath.Base(a.bundlePath)
		}
		bDevs := make([]map[string]any, 0, len(a.bambuDevices))
		for _, d := range a.bambuDevices {
			bDevs = append(bDevs, map[string]any{
				"dev_id":           d.Serial,
				"name":             d.Name,
				"dev_product_name": d.ProdName,
				"model_code":       d.ModelCode(),
				"online":           d.Online,
				"lan_ip":           d.LANIP,
				"has_access_code":  d.AccessCode != "",
			})
		}
		bLogged := a.bambuSess != nil
		bUID, bReg := "", "cn"
		if a.bambuSess != nil {
			bUID = a.bambuSess.UID
			bReg = a.bambuSess.Region
		}

		varOut := make([]map[string]any, 0, len(a.variants))
		for _, v := range a.variants {
			vtag := ""
			if v.FW != nil {
				vtag = v.FW.ReleaseTag
			} else if v.SD != nil {
				vtag = v.SD.FWTag
			}
			varOut = append(varOut, map[string]any{
				"id":       v.ID,
				"label":    v.Label,
				"desc":     v.Desc,
				"source":   v.Source,
				"version":  v.Version,
				"embedded": v.Embedded,
				"has_fw":   v.FW != nil,
				"has_sd":   v.SD != nil,
				"tag":      vtag,
			})
		}

		otaOut := epmDev.OTAStatus
		if !otaOut.Available && a.httpOTA.Available {
			otaOut = a.httpOTA
		}
		appsCopy := make([]string, len(a.remoteApps))
		copy(appsCopy, a.remoteApps)

		resp := map[string]any{
			"app_version":  DisplayAppVersion(),
			"platform":     caps.Platform,
			"mobile_mode":  a.mobileMode || caps.Mobile,
			"capabilities": caps,
			"busy":         a.busy,
			"is_admin":     a.isAdmin,
			"progress":     map[string]any{"pct": a.progressPct, "stage": a.progressStage},
			"bundle": map[string]any{
				"source_name":    bundleName,
				"tag":            fwTag,
				"has_fw":         a.fwPkg != nil,
				"has_sd":         a.sdImg != nil,
				"fw_summary":     fwSum,
				"sd_summary":     sdSum,
				"active_variant": a.activeVariant,
				"custom":         a.customBundle,
				"variants":       varOut,
			},
			"epm": map[string]any{
				"connected":   epmDev.Connected,
				"device_id":   epmDev.DeviceID,
				"serial":      epmDev.Serial,
				"selected_id": func() string {
					if sel := GetSelectedEPMDeviceID(); sel != "" {
						return sel
					}
					if epmDev.DeviceID != "" {
						return epmDev.DeviceID
					}
					if resolved, ok := ResolveSelectedEPMDevice(a.epmDevices, ""); ok {
						return resolved.ID
					}
					return ""
				}(),
				"devices": func() []EPMDeviceEntry {
					cp := make([]EPMDeviceEntry, len(a.epmDevices))
					copy(cp, a.epmDevices)
					return cp
				}(),
				"model":      epmDev.Model,
				"kernel":     epmDev.Kernel,
				"platform":   epmDev.Platform,
				"arch":       epmDev.Arch,
				"screen":     epmDev.Screen,
				"display":    epmDev.Display,
				"sd_mounted": epmDev.SDMounted,
				"nand_total": epmDev.NANDTotalBytes,
				"nand_free":  epmDev.NANDFreeBytes,
			},
			"ota": otaOut,
			"remote": map[string]any{
				"apps":     appsCopy,
				"boot_app": a.remoteBootApp,
			},
			"rndis": map[string]any{
				"online":     a.rndis.Online,
				"ip":         a.rndis.IP,
				"target_ip":  a.targetIP,
				"is_wifi_ip": a.targetIP != DefaultDeviceIP,
				"model":      a.rndis.Model,
				"kernel":     a.rndis.Kernel,
				"arch":       a.rndis.Arch,
				"screen":     a.rndis.Screen,
				"display":    a.rndis.Display,
			},
			"wifi": map[string]any{
				"busy":      a.wifiBusy,
				"status":    a.wifiStatus,
				"has_ip":    a.wifiStatus.HasBoundIP(),
				"aps":       a.wifiAPs,
				"last_err":  a.wifiLastErr,
				"last_scan": a.wifiLastScan,
				"probe_raw": a.wifiProbeRaw,
			},
			"flash": map[string]any{
				"has_fw":        a.fwPkg != nil,
				"fw_summary":    fwSum,
				"fw_err":        a.fwErr,
				"factory_clean": a.factoryClean,
				"turbo_ram":     a.turboRAM,
				"preconfig":     a.singlePreconfig,
				"board_rev":     a.singleBoardRev,
				"screen_type":   a.singleScreen,
				"swap_br":       a.singleSwapBR,
				"boot_mode":     a.singleBootMode,
				"ui_theme":      a.singleUITheme,
				"theme_id":      a.singleThemeID,
			},
			"sd": map[string]any{
				"has_img":  a.sdImg != nil,
				"summary":  sdSum,
				"err":      a.sdErr,
				"disks":    []map[string]any{},
				"selected": 0,
			},
			"bambu": map[string]any{
				"logged_in":         bLogged,
				"uid":               bUID,
				"region":            bReg,
				"status":            a.bambuStatus,
				"busy":              a.bambuBusy,
				"devices":           bDevs,
				"device_cfg":        a.bambuDeviceCfg,
				"camera_host_stale": false,
				"bridge":            map[string]any{},
			},
			"time_sync": map[string]any{
				"synced_at": a.lastTimeSyncDisplay,
				"device":    a.lastTimeSyncKey,
			},
			"logs": newLogs,
		}
		a.fillPlatformStateLocked(resp)
		a.mu.Unlock()

		a.fillPlatformServicesState(resp)

		catOut := make([]map[string]any, 0, len(cat))
		outdatedCount := 0
		for _, c := range cat {
			var isInst bool
			var meta *AppPkgManifest
			if toSD {
				isInst = epmDev.InstalledSD[c.Manifest.Slug]
				if m, ok := epmDev.InstalledSDMeta[c.Manifest.Slug]; ok {
					mc := m
					meta = &mc
				}
			} else {
				isInst = epmDev.InstalledFlash[c.Manifest.Slug]
				if m, ok := epmDev.InstalledFlashMeta[c.Manifest.Slug]; ok {
					mc := m
					meta = &mc
				}
			}
			updSt, instVer := EvaluateAppUpdate(c.Manifest, meta, isInst)
			if updSt == "update_available" {
				outdatedCount++
			}
			appSize := len(c.EpappBin)
			if appSize == 0 {
				appSize = c.Manifest.Size
			}
			if appSize == 0 {
				appSize = c.CloudSize
			}
			catOut = append(catOut, map[string]any{
				"slug":                   c.Manifest.Slug,
				"name":                   c.Manifest.Name,
				"desc":                   c.Manifest.Desc,
				"version":                c.Manifest.Version,
				"author":                 c.Manifest.Author,
				"category":               c.Manifest.Category,
				"size":                   appSize,
				"selected":               c.Selected,
				"source":                 c.Source,
				"cached":                 c.Cached,
				"cloud_version":          c.CloudVersion,
				"cloud_update_available": c.CloudUpdateAvail,
				"installed_flash":        epmDev.InstalledFlash[c.Manifest.Slug],
				"installed_sd":           epmDev.InstalledSD[c.Manifest.Slug],
				"installed_version":      instVer,
				"update_status":          updSt,
				"storage_hint":           c.StorageHint,
				"data_packs":             c.DataPacks,
			})
		}
		resp["apps"] = map[string]any{"to_sd": toSD, "outdated_count": outdatedCount, "catalog": catOut}
		if a.cloudStore != nil {
			resp["store"] = a.cloudStore.SnapshotLite(epmDev.InstalledOpsFlash, epmDev.InstalledOpsSD)
		}

		resp["tunnel"] = map[string]any{
			"running": tRun,
			"target":  a.biliTunnel.TargetAddr(),
			"ready":   tReady,
			"active":  tAct,
			"total":   tTot,
		}
		if a.updater != nil {
			isMob := a.mobileMode || a.platformCapabilities().Mobile
			resp["update"] = a.updater.SnapshotWithOptions(DisplayAppVersion(), epmDev.OTAStatus, fwTag, isMob)
		}
		writeJSON(w, resp)
	})

	// Probe all interfaces
	mux.HandleFunc("/api/probe-all", func(w http.ResponseWriter, r *http.Request) {
		a.probeAllPlatform(true)
		a.probeEpmAsync(true)
		if a.platformCapabilities().RNDIS {
			a.probeRndisAsync(true)
		} else if !isUSBRNDISIP(a.getTargetIP()) {
			a.probeDeviceAsync(true, false)
		}
		writeJSON(w, map[string]any{"message": "正在探测连接中的设备接口..."})
	})

	// Switch active target EPM device when multiple ArkEPass units are attached simultaneously
	mux.HandleFunc("/api/device/select", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ID     string `json:"id"`
			Serial string `json:"serial"`
			Path   string `json:"path"`
		}
		readJSON(r, &req)
		target := strings.TrimSpace(req.ID)
		if target == "" {
			target = strings.TrimSpace(req.Serial)
		}
		if target == "" {
			target = strings.TrimSpace(req.Path)
		}
		activeID, dev, devices, err := a.SelectEPMDevice(target)
		if err != nil {
			writeJSON(w, map[string]any{
				"error":       err.Error(),
				"selected_id": activeID,
				"devices":     devices,
			})
			return
		}
		serial := activeID
		model := ""
		screen := ""
		display := ""
		if dev != nil {
			if dev.Serial != "" {
				serial = dev.Serial
			}
			model = dev.Model
			screen = dev.Screen
			display = dev.Display
		}
		msg := "已切换至自动选择设备"
		if model != "" && serial != "" {
			msg = fmt.Sprintf("已切换至 %s (%s)", model, serial)
		} else if serial != "" {
			msg = "已切换当前通行证：" + serial
		}
		writeJSON(w, map[string]any{
			"ok":          true,
			"selected_id": activeID,
			"serial":      serial,
			"model":       model,
			"screen":      screen,
			"display":     display,
			"devices":     devices,
			"message":     msg,
		})
	})

	// EPM Device File Manager REST API (cross-platform: Windows WinUSB + Android USB OTG)
	mux.HandleFunc("/api/files/list", func(w http.ResponseWriter, r *http.Request) {
		rawPath := r.URL.Query().Get("path")
		if strings.TrimSpace(rawPath) == "" {
			rawPath = "1:/"
		}
		drive, dispPath, sdMounted, entries, err := a.appStore.ListFiles(rawPath)
		if err != nil {
			writeJSON(w, map[string]any{
				"error":      err.Error(),
				"drive":      drive,
				"path":       dispPath,
				"sd_mounted": sdMounted,
				"entries":    []EPMFileEntry{},
			})
			return
		}
		if entries == nil {
			entries = []EPMFileEntry{}
		} else {
			entries = EnrichFileEntries(a.fileCache, a.appStore, dispPath, entries)
		}
		writeJSON(w, map[string]any{
			"ok":         true,
			"drive":      drive,
			"path":       dispPath,
			"sd_mounted": sdMounted,
			"entries":    entries,
		})
	})

	mux.HandleFunc("/api/files/thumb", a.handleFileThumb)
	a.registerThemePackRoutes(mux)

	mux.HandleFunc("/api/files/mkdir", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Path string `json:"path"`
			Dir  string `json:"dir"`
			Name string `json:"name"`
		}
		readJSON(r, &req)
		target := strings.TrimSpace(req.Path)
		if target == "" && strings.TrimSpace(req.Name) != "" {
			name := strings.TrimSpace(req.Name)
			if strings.ContainsAny(name, `/\`) || name == "." || name == ".." {
				writeJSON(w, map[string]any{"error": "文件夹名称不能包含路径分隔符或 .."})
				return
			}
			dir := strings.TrimSpace(req.Dir)
			if dir == "" {
				dir = "1:/"
			}
			if strings.HasSuffix(dir, "/") {
				target = dir + name
			} else {
				target = dir + "/" + name
			}
		}
		dispPath, err := a.appStore.Mkdir(target)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.invalidateFileCaches()
		a.appendLog("[设备文件] 新建文件夹: " + dispPath)
		writeJSON(w, map[string]any{"ok": true, "path": dispPath, "message": "已创建文件夹: " + dispPath})
	})

	mux.HandleFunc("/api/files/delete", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Path string `json:"path"`
		}
		readJSON(r, &req)
		dispPath, err := a.appStore.DeletePath(req.Path)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.invalidateFileCaches()
		a.appendLog("[设备文件] 已删除: " + dispPath)
		writeJSON(w, map[string]any{"ok": true, "path": dispPath, "message": "已删除: " + dispPath})
	})

	mux.HandleFunc("/api/files/upload", func(w http.ResponseWriter, r *http.Request) {
		const maxUploadBytes = 32 << 20
		if err := r.ParseMultipartForm(maxUploadBytes); err != nil {
			writeJSON(w, map[string]any{"error": "解析上传表单失败: " + err.Error()})
			return
		}
		dir := strings.TrimSpace(r.FormValue("dir"))
		if dir == "" {
			dir = "1:/"
		}
		f, hdr, err := r.FormFile("file")
		if err != nil {
			writeJSON(w, map[string]any{"error": "缺少上传文件字段 file: " + err.Error()})
			return
		}
		defer f.Close()
		fileName := filepath.Base(strings.ReplaceAll(hdr.Filename, "\\", "/"))
		if fileName == "" || fileName == "." || fileName == ".." || fileName == "/" {
			writeJSON(w, map[string]any{"error": "无效的上传文件名"})
			return
		}
		data, err := io.ReadAll(io.LimitReader(f, maxUploadBytes+1))
		if err != nil {
			writeJSON(w, map[string]any{"error": "读取上传文件失败: " + err.Error()})
			return
		}
		if len(data) > maxUploadBytes {
			writeJSON(w, map[string]any{"error": "单个上传文件超过 32 MB 限制"})
			return
		}
		target := dir
		if !strings.HasSuffix(target, "/") {
			target += "/"
		}
		target += fileName
		dispPath, err := a.appStore.UploadFile(target, data)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.invalidateFileCaches()
		a.appendLog(fmt.Sprintf("[设备文件] 已上传: %s (%d B)", dispPath, len(data)))
		writeJSON(w, map[string]any{
			"ok":      true,
			"path":    dispPath,
			"size":    len(data),
			"message": fmt.Sprintf("已上传 %s (%d B)", fileName, len(data)),
		})
	})

	mux.HandleFunc("/api/files/download", func(w http.ResponseWriter, r *http.Request) {
		rawPath := r.URL.Query().Get("path")
		dispPath, fileName, data, err := a.appStore.DownloadFile(rawPath)
		if err != nil {
			w.WriteHeader(http.StatusBadRequest)
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		safeName := strings.NewReplacer(`"`, "_", "\r", "", "\n", "").Replace(fileName)
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s"; filename*=UTF-8''%s`, safeName, url.PathEscape(fileName)))
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(data)
		a.appendLog(fmt.Sprintf("[设备文件] 已下载: %s (%d B)", dispPath, len(data)))
	})

	// Cross-platform multipart upload endpoints (used by mobile WebView <input type="file"> & drag-drop)
	mux.HandleFunc("/api/upload/pkg", func(w http.ResponseWriter, r *http.Request) {
		tmpPath, origName, err := saveUploadedFormFile(r, 256<<20)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		defer os.RemoveAll(filepath.Dir(tmpPath))
		res, err := LoadUnifiedBundle(tmpPath)
		if err != nil {
			a.appendLog("固件包校验失败: " + err.Error())
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		res.SourcePath = origName
		summary := a.applyUnifiedBundle(res)
		a.appendLog("已上传导入: " + origName + " -> " + summary)
		writeJSON(w, map[string]any{"ok": true, "message": summary + "：" + origName})
	})
	mux.HandleFunc("/api/upload/fw", func(w http.ResponseWriter, r *http.Request) {
		tmpPath, origName, err := saveUploadedFormFile(r, 64<<20)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		defer os.RemoveAll(filepath.Dir(tmpPath))
		pkg, err := LoadFirmwarePackage(tmpPath)
		a.mu.Lock()
		if err == nil {
			a.fwPkg = pkg
			a.fwErr = ""
			a.bundlePath = origName
			a.customBundle = true
			a.activeVariant = "custom"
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
		a.appendLog("已上传固件: " + origName + " (" + pkg.Summary() + ")")
		writeJSON(w, map[string]any{"ok": true, "message": "已加载固件: " + origName})
	})
	mux.HandleFunc("/api/upload/bambu-txt", func(w http.ResponseWriter, r *http.Request) {
		var raw []byte
		if strings.HasPrefix(r.Header.Get("Content-Type"), "multipart/form-data") {
			tmpPath, _, err := saveUploadedFormFile(r, 1<<20)
			if err != nil {
				writeJSON(w, map[string]any{"error": err.Error()})
				return
			}
			defer os.RemoveAll(filepath.Dir(tmpPath))
			raw, err = os.ReadFile(tmpPath)
			if err != nil {
				writeJSON(w, map[string]any{"error": err.Error()})
				return
			}
		} else {
			var req struct {
				Content string `json:"content"`
			}
			readJSON(r, &req)
			raw = []byte(req.Content)
		}
		if len(raw) == 0 {
			writeJSON(w, map[string]any{"error": "bambulab.txt 内容为空"})
			return
		}
		go func() {
			if err := a.appStore.UploadBambuConfig(raw, a.appendLog); err != nil {
				a.appendLog("[拓竹导入] 写入失败: " + err.Error())
				return
			}
			a.appendLog("[拓竹导入] 已写入 1:/assets/bambulab.txt")
		}()
		writeJSON(w, map[string]any{"ok": true, "message": "正在导入 bambulab.txt 到设备..."})
	})

	// Virtual Remote Control (B0.1 / v0.6)
	mux.HandleFunc("/api/remote/cmd", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Cmd string `json:"cmd"`
		}
		readJSON(r, &req)
		out, via, err := a.execRemoteCommand(req.Cmd)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		trimmedCmd := strings.ToLower(strings.TrimSpace(req.Cmd))
		if strings.HasPrefix(trimmedCmd, "bootapp") {
			if ba := ParseBootAppOutput(out); ba != "" {
				a.mu.Lock()
				a.remoteBootApp = ba
				a.mu.Unlock()
			}
		} else if trimmedCmd == "app list" {
			if apps := ParseAppListOutput(out); len(apps) > 0 {
				a.mu.Lock()
				a.remoteApps = apps
				a.mu.Unlock()
			}
		} else if fields := strings.Fields(trimmedCmd); len(fields) >= 3 && fields[0] == "usb" && fields[1] == "mode" && !strings.Contains(out, "Unknown USB mode") {
			targetMode := fields[2]
			if targetMode == "epm" || targetMode == "epass" {
				a.mu.Lock()
				a.clearUSBRndisOnlineLocked(usbRNDISSwitchSuppressWindow)
				a.mu.Unlock()
				go func() {
					time.Sleep(2200 * time.Millisecond)
					a.probeEpmAsync(true)
				}()
			} else if targetMode == "rndis" {
				a.mu.Lock()
				a.rndisSuppressUntil = time.Time{}
				a.mu.Unlock()
				a.appStore.MarkDisconnected("设备已切换 USB 模式至 RNDIS，ePass WebUSB 已断开")
				go func() {
					time.Sleep(2500 * time.Millisecond)
					a.probeDeviceAsync(true, true)
				}()
			} else {
				a.mu.Lock()
				a.clearUSBRndisOnlineLocked(usbRNDISSwitchSuppressWindow)
				a.mu.Unlock()
				a.appStore.MarkDisconnected("设备已切换 USB 模式至 " + strings.ToUpper(targetMode) + "，ePass WebUSB 已断开")
			}
		}
		a.appendLog(fmt.Sprintf("[遥控:%s] %s", via, req.Cmd))
		writeJSON(w, map[string]any{"via": via, "output": out})
	})

	mux.HandleFunc("/api/remote/sync-time", func(w http.ResponseWriter, r *http.Request) {
		display, err := a.syncDeviceTime(true)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{
			"ok":        true,
			"synced_at": display,
			"message":   "已同步设备时间: " + display,
		})
	})

	// Dynamic device target IP (RNDIS 192.168.7.1 or Wi-Fi wl0 LAN IP)
	mux.HandleFunc("/api/device/ip", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			IP string `json:"ip"`
		}
		readJSON(r, &req)
		ip, err := a.setTargetIP(req.IP)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{
			"ok":      true,
			"ip":      ip,
			"message": "已切换目标设备 IP 为 " + ip,
		})
	})

	// Manual trigger for RNDIS NIC & ARP neighbor auto-discovery
	mux.HandleFunc("/api/device/discover", func(w http.ResponseWriter, r *http.Request) {
		online, ip, model, discovered := a.probeDeviceSync(true, true)
		msg := "未发现可用的 ArkEPass 设备"
		if discovered {
			msg = fmt.Sprintf("已自动发现并切换目标设备 IP 为 %s (%s)", ip, model)
		} else if online {
			msg = fmt.Sprintf("当前目标设备 %s 在线 (%s)", ip, model)
		}
		writeJSON(w, map[string]any{
			"ok":         online,
			"online":     online,
			"discovered": discovered,
			"ip":         ip,
			"model":      model,
			"message":    msg,
		})
	})

	// XR819 Wi-Fi endpoints (use extended timeouts for scan / join / DHCP)
	mux.HandleFunc("/api/wifi/status", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Quiet bool `json:"quiet"`
		}
		readJSON(r, &req)
		st, err := a.fetchWifiStatus(!req.Quiet)
		if err != nil {
			if req.Quiet {
				writeJSON(w, map[string]any{"ok": false})
				return
			}
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"ok": true, "status": st})
	})

	mux.HandleFunc("/api/wifi/probe", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			out, via, err := a.execRemoteCommandTimeout("wifi probe", 12*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 探测失败: " + err.Error())
				return
			}
			a.mu.Lock()
			a.wifiProbeRaw = strings.TrimSpace(out)
			a.mu.Unlock()
			firstLine := strings.TrimSpace(strings.Split(strings.TrimSpace(out), "\n")[0])
			a.appendLog(fmt.Sprintf("[Wi-Fi:%s] %s", via, firstLine))
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": "正在探测板载 XR819 Wi-Fi 芯片..."})
	})

	mux.HandleFunc("/api/wifi/scan", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			a.appendLog("[Wi-Fi] 开始扫描 2.4GHz 热点（约 5 秒）...")
			out, via, err := a.execRemoteCommandTimeout("wifi scan", 18*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 扫描失败: " + err.Error())
				return
			}
			aps, perr := ParseWifiScanOutput(out)
			if perr != nil {
				a.mu.Lock()
				a.wifiLastErr = perr.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 扫描失败: " + perr.Error())
				return
			}
			a.mu.Lock()
			a.wifiAPs = aps
			a.wifiLastScan = time.Now().Format("15:04:05")
			a.wifiLastErr = ""
			a.mu.Unlock()
			a.appendLog(fmt.Sprintf("[Wi-Fi:%s] 扫描完成，共发现 %d 个 2.4GHz 热点。", via, len(aps)))
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": "正在扫描周边 2.4GHz 热点（约 5 秒）..."})
	})

	mux.HandleFunc("/api/wifi/join", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			SSID         string `json:"ssid"`
			Password     string `json:"password"`
			AutoSwitchIP bool   `json:"auto_switch_ip"`
			SaveConfig   bool   `json:"save_config"`
		}
		readJSON(r, &req)
		cmd, err := FormatWifiJoinCmd(req.SSID, req.Password)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		var saveCmd string
		if req.SaveConfig {
			saveCmd, err = FormatWifiSaveCmd(req.SSID, req.Password)
			if err != nil {
				writeJSON(w, map[string]any{"error": err.Error()})
				return
			}
		}
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			a.appendLog(fmt.Sprintf("[Wi-Fi] 正在连接热点 '%s'（含 WPA2 握手与 DHCP，最多 14 秒）...", req.SSID))
			out, via, err := a.execRemoteCommandTimeout(cmd, 22*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 连接请求失败: " + err.Error())
				return
			}
			ip, gw, pending, perr := ParseWifiJoinOutput(out)
			if perr != nil {
				a.mu.Lock()
				a.wifiLastErr = perr.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] " + perr.Error())
				_, _ = a.fetchWifiStatus(false)
				return
			}
			if pending {
				a.appendLog(fmt.Sprintf("[Wi-Fi:%s] 已关联 '%s'，DHCP 仍在分配中，请稍候点击刷新状态。", via, req.SSID))
			} else {
				a.appendLog(fmt.Sprintf("[Wi-Fi:%s] 已连接 '%s' -> IP=%s GW=%s", via, req.SSID, ip, gw))
			}
			if saveCmd != "" {
				sout, svia, serr := a.execRemoteCommandTimeout(saveCmd, 8*time.Second)
				if serr != nil {
					a.appendLog("[Wi-Fi] 保存开机配置失败: " + serr.Error())
				} else {
					a.appendLog(fmt.Sprintf("[Wi-Fi:%s] %s（下次开机将自动回连）", svia, strings.TrimSpace(sout)))
				}
			}
			_, _ = a.fetchWifiStatus(false)
			if req.AutoSwitchIP && ip != "" && ip != "0.0.0.0" {
				_, _ = a.setTargetIP(ip)
			}
		}()
		writeJSON(w, map[string]any{"message": fmt.Sprintf("正在连接 '%s'...", req.SSID)})
	})

	mux.HandleFunc("/api/wifi/save", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			SSID     string `json:"ssid"`
			Password string `json:"password"`
		}
		readJSON(r, &req)
		cmd, err := FormatWifiSaveCmd(req.SSID, req.Password)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			out, via, err := a.execRemoteCommandTimeout(cmd, 8*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 保存配置失败: " + err.Error())
				return
			}
			a.appendLog(fmt.Sprintf("[Wi-Fi:%s] %s", via, strings.TrimSpace(out)))
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": fmt.Sprintf("正在保存 Wi-Fi 配置 '%s' 到 Flash...", req.SSID)})
	})

	mux.HandleFunc("/api/wifi/clear", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			out, via, err := a.execRemoteCommandTimeout("wifi clear", 8*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 清除已存配置失败: " + err.Error())
				return
			}
			a.appendLog(fmt.Sprintf("[Wi-Fi:%s] %s", via, strings.TrimSpace(out)))
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": "正在清除板载已保存的 Wi-Fi 配置..."})
	})

	mux.HandleFunc("/api/wifi/disconnect", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		if a.wifiBusy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "正在执行其他 Wi-Fi 操作，请稍候"})
			return
		}
		a.wifiBusy = true
		a.wifiLastErr = ""
		prevWifiIP := a.wifiStatus.IP
		a.mu.Unlock()

		go func() {
			defer func() {
				a.mu.Lock()
				a.wifiBusy = false
				a.mu.Unlock()
			}()
			out, via, err := a.execRemoteCommandTimeout("wifi disconnect", 10*time.Second)
			if err != nil {
				a.mu.Lock()
				a.wifiLastErr = err.Error()
				a.mu.Unlock()
				a.appendLog("[Wi-Fi] 断开失败: " + err.Error())
				return
			}
			a.appendLog(fmt.Sprintf("[Wi-Fi:%s] %s", via, strings.TrimSpace(out)))
			if prevWifiIP != "" && a.getTargetIP() == prevWifiIP {
				_, _ = a.setTargetIP(DefaultDeviceIP)
			}
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": "正在断开 Wi-Fi 连接..."})
	})

	// Pure in-RAM high-FPS RGB565 LE screen frame stream over USB EPM (zero SPI-NAND flash writes)
	mux.HandleFunc("/api/epm/screen_frame", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		if a.appStore == nil {
			http.Error(w, "EPM device not connected", http.StatusServiceUnavailable)
			return
		}
		_, dev, _, _, _ := a.appStore.Snapshot()
		if !dev.Connected {
			http.Error(w, "EPM device not connected", http.StatusServiceUnavailable)
			return
		}

		maxW := uint32(180)
		maxH := uint32(320)
		if ws := strings.TrimSpace(r.URL.Query().Get("w")); ws != "" {
			if v, err := strconv.ParseUint(ws, 10, 32); err == nil && v > 0 {
				maxW = uint32(v)
			}
		}
		if hs := strings.TrimSpace(r.URL.Query().Get("h")); hs != "" {
			if v, err := strconv.ParseUint(hs, 10, 32); err == nil && v > 0 {
				maxH = uint32(v)
			}
		}

		var (
			fw, fh, ffmt, fseq uint32
			pixels             []byte
		)
		epmErr := a.appStore.withClient(func(c *EPMClient) error {
			var err error
			fw, fh, ffmt, fseq, pixels, err = c.GetScreenFrame(maxW, maxH)
			return err
		})
		if epmErr != nil {
			if errors.Is(epmErr, ErrScreenFrameUnsupported) {
				http.Error(w, epmErr.Error(), http.StatusNotImplemented)
				return
			}
			var devErr *epmDeviceError
			if errors.As(epmErr, &devErr) {
				http.Error(w, epmErr.Error(), http.StatusBadGateway)
				return
			}
			http.Error(w, epmErr.Error(), http.StatusServiceUnavailable)
			return
		}

		fmtName := "rgb565le"
		if ffmt != epmScreenFmtRGB565LE {
			fmtName = fmt.Sprintf("fmt_%d", ffmt)
		}
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Frame-Width", strconv.FormatUint(uint64(fw), 10))
		w.Header().Set("X-Frame-Height", strconv.FormatUint(uint64(fh), 10))
		w.Header().Set("X-Frame-Format", fmtName)
		w.Header().Set("X-Frame-Seq", strconv.FormatUint(uint64(fseq), 10))
		w.Header().Set("Content-Length", strconv.Itoa(len(pixels)))
		w.WriteHeader(http.StatusOK)
		if r.Method != http.MethodHead {
			_, _ = w.Write(pixels)
		}
	})

	mux.HandleFunc("/api/remote/screenshot", func(w http.ResponseWriter, r *http.Request) {
		if a.appStore != nil {
			_, dev, _, _, _ := a.appStore.Snapshot()
			if dev.Connected {
				var bmpData []byte
				epmErr := a.appStore.withClient(func(c *EPMClient) error {
					out, err := c.ExecCommandTimeout("screenshot 1:/screenshot.bmp", 15000)
					if err != nil {
						return err
					}
					if !strings.Contains(strings.ToUpper(out), "OK") {
						return fmt.Errorf("screenshot cmd failed: %s", strings.TrimSpace(out))
					}
					data, err := c.GetFile("screenshot.bmp")
					_ = c.DeletePath("screenshot.bmp")
					if err != nil {
						return err
					}
					if len(data) <= 54 || data[0] != 'B' || data[1] != 'M' {
						return fmt.Errorf("invalid bmp screenshot (%d bytes)", len(data))
					}
					bmpData = data
					return nil
				})
				if epmErr == nil && len(bmpData) > 54 {
					w.Header().Set("Content-Type", "image/bmp")
					w.Header().Set("Cache-Control", "no-store")
					_, _ = w.Write(bmpData)
					return
				}
			}
		}

		ip := a.getTargetIP()
		cli := deviceHTTPClient(15 * time.Second)
		resp, err := cli.Get("http://" + ip + "/api/screenshot")
		if err != nil {
			http.Error(w, err.Error(), 502)
			return
		}
		defer resp.Body.Close()
		ct := resp.Header.Get("Content-Type")
		if ct == "" {
			ct = "image/bmp"
		}
		w.Header().Set("Content-Type", ct)
		w.Header().Set("Cache-Control", "no-store")
		_, _ = io.Copy(w, resp.Body)
	})

	// Firmware variant selection (used by both FEL flash and EPM OTA)
	mux.HandleFunc("/api/fw/select-variant", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ID string `json:"id"`
		}
		readJSON(r, &req)
		if !a.selectFirmwareVariant(req.ID) {
			writeJSON(w, map[string]any{"error": "未找到对应的本地或缓存固件版本: " + req.ID})
			return
		}
		a.appendLog("[固件切换] 已切换到固件版本: " + req.ID)
		writeJSON(w, map[string]any{"ok": true, "message": "已切换固件版本"})
	})

	// Zero-FEL A/B OTA upgrade over USB EPM, USB RNDIS, or Wi-Fi HTTP
	mux.HandleFunc("/api/ota/upgrade", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			AutoReboot *bool `json:"auto_reboot"`
		}
		readJSON(r, &req)
		autoReboot := true
		if req.AutoReboot != nil {
			autoReboot = *req.AutoReboot
		}
		_, epmDev, _, _, _ := a.appStore.Snapshot()
		a.mu.Lock()
		if a.busy || a.fwPkg == nil {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择固件或等待当前任务完成"})
			return
		}
		if !epmDev.Connected && !a.rndis.Online {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "未检测到在线设备（请连接 USB RNDIS / EPM 或确认板端 Wi-Fi IP 在线）"})
			return
		}
		pkg := a.fwPkg
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备启动 A/B OTA 升级..."
		a.mu.Unlock()

		a.startSmartOTAUpgrade(pkg, autoReboot)
		writeJSON(w, map[string]any{"message": "已开始免拆机 A/B OTA 升级..."})
	})
	mux.HandleFunc("/api/ota/confirm", func(w http.ResponseWriter, r *http.Request) {
		out, via, err := a.execRemoteCommandTimeout("ota confirm", 5000*time.Millisecond)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.appendLog(fmt.Sprintf("[OTA:%s] %s", via, strings.TrimSpace(out)))
		a.probeEpmAsync(false)
		a.refreshDeviceMetaAsync()
		writeJSON(w, map[string]any{"message": "已确认当前 A/B 槽位稳定", "output": out})
	})
	mux.HandleFunc("/api/ota/rollback", func(w http.ResponseWriter, r *http.Request) {
		out, via, err := a.execRemoteCommandTimeout("ota rollback", 5000*time.Millisecond)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.appendLog(fmt.Sprintf("[OTA:%s] %s", via, strings.TrimSpace(out)))
		a.probeEpmAsync(false)
		a.refreshDeviceMetaAsync()
		writeJSON(w, map[string]any{"message": "已标记回滚上一槽位，重启后生效", "output": out})
	})

	// App Store endpoints
	mux.HandleFunc("/api/epm/probe", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Quiet bool `json:"quiet"` }
		readJSON(r, &req)
		a.probeEpmAsync(!req.Quiet)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/apps/target", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ ToSD bool `json:"to_sd"` }
		readJSON(r, &req)
		a.appStore.SetTargetSD(req.ToSD)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/apps/toggle", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Index int `json:"index"` }
		readJSON(r, &req)
		a.appStore.ToggleSelect(req.Index)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/apps/select-all", func(w http.ResponseWriter, r *http.Request) {
		var req struct{ Selected bool `json:"selected"` }
		readJSON(r, &req)
		a.appStore.SelectAll(req.Selected)
		writeJSON(w, map[string]any{"ok": true})
	})
	mux.HandleFunc("/api/apps/packs/toggle", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Slug     string `json:"slug"`
			PackID   string `json:"pack_id"`
			Selected bool   `json:"selected"`
		}
		readJSON(r, &req)
		ok := a.appStore.ToggleAppDataPack(strings.TrimSpace(req.Slug), strings.TrimSpace(req.PackID), req.Selected)
		writeJSON(w, map[string]any{"ok": ok})
	})
	mux.HandleFunc("/api/apps/packs/select-optional", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Slug     string `json:"slug"`
			Selected bool   `json:"selected"`
		}
		readJSON(r, &req)
		ok := a.appStore.SetAllOptionalAppDataPacks(strings.TrimSpace(req.Slug), req.Selected)
		writeJSON(w, map[string]any{"ok": ok})
	})
	mux.HandleFunc("/api/apps/install", func(w http.ResponseWriter, r *http.Request) {
		a.appStore.InstallSelected(a.setProgress, func() {})
		writeJSON(w, map[string]any{"message": "已开始安装选中应用..."})
	})
	mux.HandleFunc("/api/apps/uninstall", func(w http.ResponseWriter, r *http.Request) {
		a.appStore.UninstallSelected(a.setProgress, func() {})
		writeJSON(w, map[string]any{"message": "已开始卸载选中应用..."})
	})
	mux.HandleFunc("/api/apps/update-all", func(w http.ResponseWriter, r *http.Request) {
		n := a.appStore.UpdateOutdated(a.setProgress, func() {})
		if n == 0 {
			writeJSON(w, map[string]any{"message": "当前所有已安装应用均已是最新版本"})
			return
		}
		writeJSON(w, map[string]any{"message": fmt.Sprintf("开始增量更新 %d 个应用...", n)})
	})

	// Dual-branch Cloud Store endpoints (store-apps & store-operators)
	mux.HandleFunc("/api/store/refresh", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, map[string]any{"error": "云端商店服务未初始化"})
			return
		}
		var req struct {
			Target string `json:"target"` // "all" | "apps" | "operators"
		}
		readJSON(r, &req)
		target := strings.ToLower(strings.TrimSpace(req.Target))
		if target == "" {
			target = "all"
		}
		startedApps := false
		startedOps := false
		if target == "all" || target == "apps" {
			startedApps = a.cloudStore.RefreshAppsAsync(a.appStore.MergeCloudApps, a.appendLog)
		}
		if target == "all" || target == "operators" {
			startedOps = a.cloudStore.RefreshOperatorsAsync(a.appendLog)
		}
		if !startedApps && !startedOps {
			writeJSON(w, map[string]any{"message": "云端商店正在同步中，请稍候..."})
			return
		}
		msg := "正在同步云端应用与干员素材库索引..."
		if target == "apps" {
			msg = "正在刷新云端第三方应用索引 (store-apps)..."
		} else if target == "operators" {
			msg = "正在刷新云端干员素材库索引 (store-operators)..."
		}
		writeJSON(w, map[string]any{"ok": true, "message": msg})
	})
	mux.HandleFunc("/api/store/apps/download", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, map[string]any{"error": "云端商店服务未初始化"})
			return
		}
		var req struct {
			Slug string `json:"slug"`
		}
		readJSON(r, &req)
		slug := strings.TrimSpace(req.Slug)
		item, ok := a.cloudStore.FindCloudApp(slug)
		if !ok {
			writeJSON(w, map[string]any{"error": "云端应用商店中未找到该应用"})
			return
		}
		go func() {
			if _, err := a.cloudStore.DownloadAppSync(slug, a.appendLog); err == nil {
				a.appStore.ReloadCatalog()
			}
		}()
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("开始下载云端应用「%s」...", item.Name)})
	})
	mux.HandleFunc("/api/store/operators/download", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, map[string]any{"error": "云端商店服务未初始化"})
			return
		}
		var req struct {
			ID string `json:"id"`
		}
		readJSON(r, &req)
		opID := strings.TrimSpace(req.ID)
		item, ok := a.cloudStore.FindCloudOperator(opID)
		if !ok {
			writeJSON(w, map[string]any{"error": "云端干员库中未找到该干员"})
			return
		}
		go func() {
			_, _ = a.cloudStore.DownloadOperatorSync(opID, a.appendLog)
		}()
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("开始下载干员素材「%s」...", item.Name)})
	})
	mux.HandleFunc("/api/store/operators/install", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, map[string]any{"error": "云端商店服务未初始化"})
			return
		}
		var req struct {
			ID   string `json:"id"`
			ToSD bool   `json:"to_sd"`
		}
		readJSON(r, &req)
		opID := strings.TrimSpace(req.ID)
		item, ok := a.cloudStore.FindCloudOperator(opID)
		if !ok {
			writeJSON(w, map[string]any{"error": "云端干员库中未找到该干员"})
			return
		}
		toSD := req.ToSD
		if !toSD && a.appStore != nil {
			_, dev, _, _, _ := a.appStore.Snapshot()
			if dev.Connected && dev.SDMounted && dev.NANDTotalBytes == 0 {
				toSD = true
			}
		}
		a.mu.Lock()
		if a.busy {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "当前有其他传输任务正在进行，请稍候"})
			return
		}
		a.busy = true
		a.progressPct = 2
		a.progressStage = fmt.Sprintf("准备推送干员「%s」...", item.Name)
		a.mu.Unlock()
		go func() {
			clearBusy := func() {
				a.mu.Lock()
				a.busy = false
				a.mu.Unlock()
			}
			zipPath := CachedOperatorZipPath(a.cloudStore.OpsCacheRoot(), opID)
			if st, err := os.Stat(zipPath); err != nil || st.IsDir() || st.Size() == 0 {
				a.setProgress(5, fmt.Sprintf("正在下载干员素材「%s」...", item.Name), "")
				downloaded, derr := a.cloudStore.DownloadOperatorSync(opID, a.appendLog)
				if derr != nil {
					a.setProgress(0, "干员素材下载失败: "+derr.Error(), "[干员推送] "+derr.Error())
					clearBusy()
					return
				}
				zipPath = downloaded
			}
			if err := a.appStore.InstallOperatorZip(item.ID, item.Name, zipPath, toSD, a.setProgress, func(err error) {
				clearBusy()
			}); err != nil {
				a.setProgress(0, "干员推送失败: "+err.Error(), "[干员推送] "+err.Error())
				clearBusy()
			}
		}()
		dstName := "板载 Flash"
		if toSD {
			dstName = "TF 卡"
		}
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("开始下载并热推送干员「%s」到%s...", item.Name, dstName)})
	})
	mux.HandleFunc("/api/store/operators/uninstall", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ID   string `json:"id"`
			Name string `json:"name"`
		}
		readJSON(r, &req)
		opID := strings.TrimSpace(req.ID)
		if opID == "" {
			writeJSON(w, map[string]any{"error": "请指定要卸载的干员 ID"})
			return
		}
		name := strings.TrimSpace(req.Name)
		if name == "" && a.cloudStore != nil {
			if item, ok := a.cloudStore.FindCloudOperator(opID); ok {
				name = item.Name
			}
		}
		if err := a.appStore.UninstallOperator(opID, name, a.setProgress, nil); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("正在从设备卸载干员「%s」...", opID)})
	})
	mux.HandleFunc("/api/store/operators/clear-cache", func(w http.ResponseWriter, r *http.Request) {
		if a.cloudStore == nil {
			writeJSON(w, map[string]any{"error": "云端商店服务未初始化"})
			return
		}
		freed, err := ClearOperatorCache(a.cloudStore.OpsCacheRoot())
		if err != nil {
			writeJSON(w, map[string]any{"error": "清理干员缓存失败: " + err.Error()})
			return
		}
		a.cloudStore.BumpOpsRev()
		msg := fmt.Sprintf("已清理本地干员缓存 %.1f MB", float64(freed)/(1024*1024))
		a.appendLog("[云端干员库] " + msg)
		writeJSON(w, map[string]any{"ok": true, "message": msg})
	})
	mux.HandleFunc("/api/store/open-branch", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Kind string `json:"kind"` // "apps" | "operators"
		}
		readJSON(r, &req)
		cfg := DefaultUpdaterConfig()
		if a.updater != nil {
			cfg = a.updater.Config()
		}
		branch := cfg.AppsBranch
		if req.Kind == "operators" {
			branch = cfg.OperatorsBranch
		}
		target := fmt.Sprintf("https://github.com/%s/tree/%s", cfg.Repo, branch)
		a.openExternalURL(target)
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("已在浏览器中打开支线 %s", branch)})
	})

	// Bambu Cloud inline endpoints
	mux.HandleFunc("/api/bambu/send-code", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Region  string `json:"region"`
			Account string `json:"account"`
		}
		readJSON(r, &req)
		if req.Account == "" {
			writeJSON(w, map[string]any{"error": "请输入拓竹账号"})
			return
		}
		a.mu.Lock()
		a.bambuStatus = "正在发送验证码..."
		a.mu.Unlock()
		go func() {
			if err := a.bambuClient.SendCode(req.Region, req.Account); err != nil {
				a.appendLog("[拓竹账号] 发送验证码失败: " + err.Error())
				a.mu.Lock()
				a.bambuStatus = "发送失败: " + err.Error()
				a.mu.Unlock()
				return
			}
			a.appendLog("[拓竹账号] 验证码已发送至 " + req.Account)
			a.mu.Lock()
			a.bambuStatus = "验证码已发送，请查收邮件/短信后填入并点击登录。"
			a.mu.Unlock()
		}()
		writeJSON(w, map[string]any{"message": "正在发送验证码..."})
	})
	mux.HandleFunc("/api/bambu/login", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Region  string `json:"region"`
			Account string `json:"account"`
			Code    string `json:"code"`
		}
		readJSON(r, &req)
		go func() {
			sess, err := a.bambuClient.Login(req.Region, req.Account, req.Code)
			if err != nil {
				a.appendLog("[拓竹账号] 登录失败: " + err.Error())
				a.mu.Lock()
				a.bambuStatus = "登录失败: " + err.Error()
				a.mu.Unlock()
				return
			}
			_ = SaveBambuSession(sess)
			a.mu.Lock()
			a.bambuSess = sess
			a.mu.Unlock()
			a.appendLog(fmt.Sprintf("[拓竹账号] 登录成功 (UID=%s, 区域=%s)", sess.UID, sess.Region))
			a.refreshBambuDevices()
		}()
		writeJSON(w, map[string]any{"message": "正在登录拓竹账号..."})
	})
	mux.HandleFunc("/api/bambu/refresh", func(w http.ResponseWriter, r *http.Request) {
		go a.refreshBambuDevices()
		writeJSON(w, map[string]any{"message": "正在刷新拓竹打印机列表..."})
	})
	mux.HandleFunc("/api/bambu/logout", func(w http.ResponseWriter, r *http.Request) {
		ClearBambuSession()
		a.mu.Lock()
		a.bambuSess = nil
		a.bambuDevices = nil
		a.bambuStatus = "已清除本地拓竹登录凭据。"
		a.mu.Unlock()
		writeJSON(w, map[string]any{"message": "已退出拓竹账号"})
	})
	mux.HandleFunc("/api/bambu/bind", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Index      int    `json:"index"`
			LANIP      string `json:"lan_ip"`
			AccessCode string `json:"access_code"`
			CloudOnly  bool   `json:"cloud_only"`
			UseBridge  *bool  `json:"use_bridge"`
			CameraHost string `json:"camera_host"`
			CameraPort int    `json:"camera_port"`
		}
		readJSON(r, &req)
		_, epmDev, _, _, _ := a.appStore.Snapshot()
		a.mu.Lock()
		sess := a.bambuSess
		if req.Index < 0 || req.Index >= len(a.bambuDevices) {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择一台拓竹打印机"})
			return
		}
		dev := a.bambuDevices[req.Index]
		directCapable := isDirectRTSPSCapableDevice(epmDev, a.rndis)
		a.mu.Unlock()
		if strings.TrimSpace(req.AccessCode) != "" {
			dev.AccessCode = strings.TrimSpace(req.AccessCode)
		}
		lanIP := strings.TrimSpace(req.LANIP)
		camHost := strings.TrimSpace(req.CameraHost)
		camPort := req.CameraPort
		// B0.1 / 64 MiB devices decode X2D/H2D/X1C RTSPS :322 directly over onboard Wi-Fi;
		// never write PC camera_host on direct-RTSPS devices or unless use_bridge=true is explicitly requested.
		if directCapable || req.UseBridge == nil || !*req.UseBridge {
			camHost = ""
			camPort = 0
		}
		if camHost != "" && camPort <= 0 {
			camPort = 6000
		}
		cfgTxt := BuildBambuConfigTextWithCamera(sess, dev, lanIP, req.CloudOnly, camHost, camPort)
		a.onBambuBindPlatform(lanIP, camHost, camPort, req.CloudOnly)
		go func() {
			if err := a.appStore.UploadBambuConfig([]byte(cfgTxt), a.appendLog); err != nil {
				a.appendLog("[拓竹绑定] 写入失败: " + err.Error())
				a.mu.Lock()
				a.bambuStatus = "写入失败: " + err.Error() + "（请先将设备切到 EPM 模式）"
				a.mu.Unlock()
				return
			}
			a.mu.Lock()
			a.bambuStatus = "绑定成功！已写入「" + dev.Name + "」，打开板端「拓竹副屏」即刻生效。"
			a.mu.Unlock()
		}()
		writeJSON(w, map[string]any{"message": "正在写入拓竹配置到设备..."})
	})
	mux.HandleFunc("/api/bambu/read-device", func(w http.ResponseWriter, r *http.Request) {
		cfg, err := a.syncBambuFromDevice(true)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": fmt.Sprintf("已读取设备配置（打印机 %s）", cfg.IP), "device_cfg": cfg})
	})

	// Reverse tunnel (pure Go, works on all platforms)
	mux.HandleFunc("/api/tunnel/toggle", func(w http.ResponseWriter, r *http.Request) {
		if a.biliTunnel.IsRunning() {
			a.biliTunnel.Stop()
			a.appendLog("免防火墙反向网络隧道已关闭。")
			writeJSON(w, map[string]any{"message": "反向隧道已停止"})
		} else {
			if err := a.biliTunnel.Start(fmt.Sprintf("%s:%d", a.getTargetIP(), TunnelTCPPort), a.appendLog); err != nil {
				writeJSON(w, map[string]any{"error": err.Error()})
				return
			}
			writeJSON(w, map[string]any{"message": "反向网络隧道已启动"})
		}
	})

	// Software & Firmware Update Center endpoints
	mux.HandleFunc("/api/update/check", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		if !a.updater.CheckAsync(true, a.appendLog) {
			writeJSON(w, map[string]any{"error": "正在检查更新，请稍候"})
			return
		}
		writeJSON(w, map[string]any{"message": "正在连接更新源检查软件与固件版本..."})
	})
	mux.HandleFunc("/api/update/config", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		var req struct {
			Repo            *string `json:"repo"`
			MirrorPrefix    *string `json:"mirror_prefix"`
			CustomManifest  *string `json:"custom_manifest"`
			AppsBranch      *string `json:"apps_branch"`
			OperatorsBranch *string `json:"operators_branch"`
			AutoCheck       *bool   `json:"auto_check"`
			CheckAfterSave  bool    `json:"check_after_save"`
		}
		readJSON(r, &req)
		cfg := a.updater.Config()
		if req.Repo != nil {
			cfg.Repo = *req.Repo
		}
		if req.MirrorPrefix != nil {
			cfg.MirrorPrefix = *req.MirrorPrefix
		}
		if req.CustomManifest != nil {
			cfg.CustomManifest = *req.CustomManifest
		}
		if req.AppsBranch != nil {
			cfg.AppsBranch = *req.AppsBranch
		}
		if req.OperatorsBranch != nil {
			cfg.OperatorsBranch = *req.OperatorsBranch
		}
		if req.AutoCheck != nil {
			cfg.AutoCheck = *req.AutoCheck
		}
		if err := a.updater.UpdateConfig(cfg); err != nil {
			writeJSON(w, map[string]any{"error": "保存更新源配置失败: " + err.Error()})
			return
		}
		a.appendLog(fmt.Sprintf("[更新源] 已保存配置 (仓库=%s, 镜像=%q, 应用支线=%s, 干员支线=%s, 自动检测=%v)",
			cfg.Repo, cfg.MirrorPrefix, cfg.AppsBranch, cfg.OperatorsBranch, cfg.AutoCheck))
		if req.CheckAfterSave {
			a.updater.CheckAsync(true, a.appendLog)
			if a.cloudStore != nil {
				a.cloudStore.RefreshAppsAsync(a.appStore.MergeCloudApps, a.appendLog)
				a.cloudStore.RefreshOperatorsAsync(a.appendLog)
			}
			writeJSON(w, map[string]any{"ok": true, "message": "已保存更新源配置，正在检查软件/固件与双支线商店..."})
			return
		}
		writeJSON(w, map[string]any{"ok": true, "message": "已保存更新源配置"})
	})
	mux.HandleFunc("/api/update/download-fw", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		var req struct {
			Variant string `json:"variant"`
			Part    string `json:"part"` // "epu" | "sdcard" | "both"
		}
		readJSON(r, &req)
		if req.Variant == "" {
			req.Variant = "standard"
		}
		if req.Part == "" {
			req.Part = "epu"
		}
		err := a.updater.DownloadFirmwareAsync(req.Variant, req.Part, func(variantID, part, filePath string) {
			a.reloadFirmwareVariants(variantID)
			a.appendLog(fmt.Sprintf("[固件缓存] 已自动加载并选中 %s（可直接 OTA 或烧录）", variantDisplayLabel(variantID)))
		}, a.appendLog)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": fmt.Sprintf("开始下载 %s（%s）...", variantDisplayLabel(req.Variant), req.Part)})
	})
	mux.HandleFunc("/api/update/activate-cache", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Version string `json:"version"`
			Variant string `json:"variant"`
		}
		readJSON(r, &req)
		if err := a.activateCachedFirmware(req.Version, req.Variant); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"ok": true, "message": fmt.Sprintf("已切换为缓存固件 %s (%s)", req.Version, variantDisplayLabel(req.Variant))})
	})
	mux.HandleFunc("/api/update/clear-cache", func(w http.ResponseWriter, r *http.Request) {
		if a.updater == nil {
			writeJSON(w, map[string]any{"error": "更新服务未初始化"})
			return
		}
		var req struct {
			KeepLatest bool `json:"keep_latest"`
		}
		readJSON(r, &req)
		keepVer := ""
		if req.KeepLatest {
			snap := a.updater.Snapshot(DisplayAppVersion(), OTAStatusInfo{}, "")
			keepVer = snap.FirmwareLatestVer
			if keepVer == "" && len(snap.Cached) > 0 {
				keepVer = snap.Cached[0].Version
			}
		}
		freed, err := ClearFirmwareCache(a.updater.CacheRoot(), keepVer)
		if err != nil {
			writeJSON(w, map[string]any{"error": "清理缓存失败: " + err.Error()})
			return
		}
		a.updater.RefreshCache()
		a.reloadFirmwareVariants("")
		msg := fmt.Sprintf("已清理缓存 %.1f MB", float64(freed)/(1024*1024))
		a.appendLog("[固件缓存] " + msg)
		writeJSON(w, map[string]any{"ok": true, "message": msg})
	})
	mux.HandleFunc("/api/update/open-release", func(w http.ResponseWriter, r *http.Request) {
		target := fmt.Sprintf("https://github.com/%s/releases", DefaultGitHubRepo)
		if a.updater != nil {
			snap := a.updater.Snapshot(DisplayAppVersion(), OTAStatusInfo{}, "")
			if snap.ReleaseURL != "" {
				target = snap.ReleaseURL
			} else if snap.Config.Repo != "" {
				target = fmt.Sprintf("https://github.com/%s/releases", snap.Config.Repo)
			}
		}
		a.openExternalURL(target)
		writeJSON(w, map[string]any{"ok": true, "message": "已在浏览器中打开 Release 页面"})
	})
	mux.HandleFunc("/api/logs/clear", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		a.logs = nil
		a.mu.Unlock()
		writeJSON(w, map[string]any{"ok": true})
	})

	// Register platform-specific HTTP endpoints (Windows FEL/ADB/SD/Batch/Cast/VDD/PCMon/Bridge/SelfUpdate, or stubs)
	a.registerPlatformRoutes(mux)

	srv := &http.Server{Handler: mux}
	go func() { _ = srv.Serve(ln) }()
	return "http://" + ln.Addr().String(), srv, nil
}
