//go:build windows

package main

import (
	"embed"
	"encoding/json"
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
	"syscall"
	"time"
	"unsafe"
)

//go:embed webui/*
var webuiFS embed.FS

const srcCopy = 0x00CC0020

var (
	modUser32              = syscall.NewLazyDLL("user32.dll")
	procGetSystemMetrics   = modUser32.NewProc("GetSystemMetrics")
	modGdi32               = syscall.NewLazyDLL("gdi32.dll")
	procCreateCompatDC     = modGdi32.NewProc("CreateCompatibleDC")
	procSelectObject       = modGdi32.NewProc("SelectObject")
	procBitBlt             = modGdi32.NewProc("BitBlt")
	procDeleteDC           = modGdi32.NewProc("DeleteDC")
	procDeleteObject       = modGdi32.NewProc("DeleteObject")
	modComdlg32          = syscall.NewLazyDLL("comdlg32.dll")
	procGetOpenFileNameW = modComdlg32.NewProc("GetOpenFileNameW")
)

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

type logEntry struct {
	Seq  int    `json:"seq"`
	Line string `json:"line"`
}

// deviceHTTPClient creates a direct-connect HTTP client that explicitly bypasses
// Windows system/environment HTTP proxies so RNDIS (192.168.7.1) and local LAN
// Wi-Fi device requests are never hijacked by local proxy software.
func deviceHTTPClient(timeout time.Duration) *http.Client {
	return &http.Client{
		Timeout: timeout,
		Transport: &http.Transport{
			Proxy: nil,
			DialContext: (&net.Dialer{
				Timeout:   timeout,
				KeepAlive: 15 * time.Second,
			}).DialContext,
			DisableKeepAlives: true,
		},
	}
}

type rndisStatus struct {
	Online bool
	IP     string
	Model  string
}

type AppState struct {
	mu sync.Mutex

	busy          bool
	isAdmin       bool
	progressPct   int
	progressStage string

	// Companion services
	castSvc    *CastService
	pcmonSvc   *PCMonService
	biliTunnel *BiliTunnel
	appStore   *AppStoreService
	vddMgr     *VDDManager
	updater    *UpdateManager
	cloudStore *CloudStoreManager

	// Device discovery & dynamic target IP (default 192.168.7.1 RNDIS, or wl0 LAN IP)
	targetIP  string
	felStatus FelDeviceStatus
	adbStatus ADBDeviceStatus
	adbBusy   bool
	rndis     rndisStatus

	// On-device XR819 Wi-Fi state
	wifiStatus   WifiStatus
	wifiAPs      []WifiAP
	wifiBusy     bool
	wifiLastErr  string
	wifiLastScan string
	wifiProbeRaw string

	// Firmware & NAND flash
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
	singleBootMode  uint8

	// Batch preconfig (standard pass boards only: v0.2..v0.6)
	preBoardRev  uint8
	preScreen    uint8
	preBootMode  uint8
	batchActive  bool
	batchWaiting bool
	batchOK      int
	batchFail    int
	batchStatus  string

	// SD writer
	usbDisks     []USBDisk
	selectedDisk int
	sdImg        *SDImageInfo
	sdErr        string

	// Bambu Cloud state (inline in App Store tab)
	bambuClient    *BambuCloudClient
	bambuSess      *BambuSession
	bambuDevices   []BambuDevice
	bambuDeviceCfg ParsedBambuConfig
	bambuStatus    string
	bambuBusy      bool
	bambuBridge    *BambuLANBridge

	// Incremental logs
	logSeq int
	logs   []logEntry

	// Optional shutdown hook (e.g. close WebView2 window on elevate)
	onQuit func()
}

func newAppState() *AppState {
	upd := NewUpdateManager("", "", "")
	cStore := NewCloudStoreManager(upd.Config, "", "")
	a := &AppState{
		isAdmin:       IsRunningAsAdmin(),
		castSvc:       NewCastService(),
		pcmonSvc:      NewPCMonService(),
		biliTunnel:    &BiliTunnel{},
		appStore:      NewAppStoreService(),
		vddMgr:        NewVDDManager(),
		updater:       upd,
		cloudStore:    cStore,
		factoryClean:    true,
		turboRAM:        true,
		singlePreconfig: false,
		singleBoardRev:  3, // v0.6
		singleScreen:    0, // laowu
		singleBootMode:  rfjBootQuickStart,
		preBoardRev:     3, // v0.6
		preScreen:       0, // laowu
		preBootMode:     rfjBootQuickStart,
		batchStatus:   "待机：选好出厂配置后点击「启动批量自动连刷」即可插机即刷",
		progressStage: "就绪：等待开始操作",
		bambuClient:   NewBambuCloudClient(),
		bambuStatus:   "输入拓竹邮箱或手机号 → 发验证码 → 登录，自动拉取名下打印机并探测局域网 IP。",
		bambuBridge:   NewBambuLANBridge(),
		targetIP:      DefaultDeviceIP,
		rndis:         rndisStatus{IP: DefaultDeviceIP},
	}
	a.appStore.SetCloudAppDownloader(a.cloudStore.AppsCacheRoot(), func(slug string) (string, error) {
		return a.cloudStore.DownloadAppSync(slug, a.appendLog)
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

func (a *AppState) probeEpmAsync(verbose bool) {
	go func() {
		dev, err := a.appStore.Probe()
		if verbose {
			if err != nil {
				a.appendLog("[EPM] " + err.Error())
			} else if dev != nil && dev.Connected {
				a.appendLog(fmt.Sprintf("[EPM] 已连接: %s (%s) Flash可用 %.1f MB",
					dev.Model, dev.Kernel, float64(dev.NANDFreeBytes)/(1024*1024)))
			}
		}
		if err == nil && dev != nil && dev.Connected {
			a.mu.Lock()
			needRead := !a.bambuDeviceCfg.Found
			a.mu.Unlock()
			if needRead {
				_, _ = a.syncBambuFromDevice(false)
			}
		}
	}()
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

	if cfg.IP != "" && !cfg.CloudOnly && a.bambuBridge != nil {
		a.bambuBridge.SetDefaultPrinterIP(cfg.IP)
		snap := a.bambuBridge.Snapshot(a.getTargetIP())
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

func (a *AppState) setTargetIP(raw string) (string, error) {
	ip, err := ValidateDeviceIP(raw)
	if err != nil {
		return "", err
	}
	a.mu.Lock()
	prev := a.targetIP
	a.targetIP = ip
	if prev != ip {
		a.rndis.Online = false
		a.rndis.IP = ip
	}
	a.mu.Unlock()

	a.castSvc.SetTargetIP(ip)
	a.pcmonSvc.SetTargetIP(ip)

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
		if pRun, _, _, _, _ := a.pcmonSvc.Snapshot(); pRun {
			a.pcmonSvc.Stop(nil)
			a.pcmonSvc.Start(func() {}, a.appendLog)
		}
	}
	a.probeRndisAsync(true)
	return ip, nil
}

func (a *AppState) probeRndisAsync(verbose bool) {
	go func() {
		ip := a.getTargetIP()
		isWifiIP := ip != DefaultDeviceIP
		tag := "RNDIS"
		if isWifiIP {
			tag = "Wi-Fi"
		}
		cli := deviceHTTPClient(900 * time.Millisecond)
		resp, err := cli.Get("http://" + ip + "/api/info")
		if err != nil {
			// Fallback: probe /api/cmd?c=info
			resp, err = cli.Get("http://" + ip + "/api/cmd?c=info")
		}
		if err != nil {
			a.mu.Lock()
			if a.targetIP == ip {
				a.rndis.Online = false
				a.rndis.IP = ip
			}
			a.mu.Unlock()
			if verbose {
				a.appendLog(fmt.Sprintf("[%s] 未检测到 %s 设备", tag, ip))
			}
			return
		}
		defer resp.Body.Close()
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 4096))
		txt := strings.TrimSpace(string(body))
		if resp2, err2 := cli.Get("http://" + ip + "/api/cmd?c=syscfg"); err2 == nil {
			b2, _ := io.ReadAll(io.LimitReader(resp2.Body, 1024))
			resp2.Body.Close()
			txt += " " + string(b2)
		}
		lower := strings.ToLower(txt)
		model := "ArkEPass (" + tag + ")"
		if strings.Contains(lower, "b0.1") || strings.Contains(lower, "lcd10") || strings.Contains(lower, "800x1280") {
			model = "ArkEPass B0.1 (10\" 800×1280)"
		} else if strings.Contains(lower, "f1c200s") {
			model = "ArkEPass F1C200s"
		} else if strings.Contains(lower, "f1c100s") {
			model = "ArkEPass F1C100s"
		}
		a.mu.Lock()
		wasOnline := a.rndis.Online
		wifiEmpty := a.wifiStatus.UpdatedAt == ""
		if a.targetIP == ip {
			a.rndis = rndisStatus{Online: true, IP: ip, Model: model}
		}
		a.mu.Unlock()
		if verbose {
			a.appendLog(fmt.Sprintf("[%s] 设备在线: http://%s (%s)", tag, ip, model))
		}
		if verbose || !wasOnline || wifiEmpty {
			a.refreshWifiStatusAsync(false)
		}
	}()
}

func (a *AppState) refreshWifiStatusAsync(verbose bool) {
	go func() {
		_, _ = a.fetchWifiStatus(verbose)
	}()
}

func (a *AppState) fetchWifiStatus(verbose bool) (WifiStatus, error) {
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
		a.wifiLastErr = perr.Error()
		a.mu.Unlock()
		if verbose {
			a.appendLog("[Wi-Fi] " + perr.Error())
		}
		return st, perr
	}
	st.UpdatedAt = time.Now().Format("15:04:05")
	a.mu.Lock()
	a.wifiStatus = st
	a.wifiLastErr = ""
	a.mu.Unlock()
	if verbose {
		a.appendLog(fmt.Sprintf("[Wi-Fi:%s] state=%s hw=%v ssid=%s ip=%s rssi=%d", via, st.State, st.HWReady, st.SSID, st.IP, st.RSSI))
	}
	return st, nil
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
	return FlashOptions{
		TurboRAM:     true,
		FactoryClean: true,
		Preconfig:    true,
		BoardRev:     a.preBoardRev,
		ScreenType:   a.preScreen,
		SwapBR:       DefaultSwapBRForScreen(a.preScreen),
		BootMode:     a.preBootMode,
		Brightness:   6,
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
	a.appendLog(fmt.Sprintf("[批量预配置] 单次烧录: 主板=%s 屏幕=%s 红蓝反转=%v 开机=%s",
		BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode)))

	go func() {
		err := FlashSpinandOpts(pkg, opts, a.setProgress)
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

			err := FlashSpinandOpts(pkg, opts, a.setProgress)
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
			time.Sleep(1500 * time.Millisecond)
		}
	}()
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
		if devs[i].LANIP != "" && a.bambuBridge != nil {
			a.bambuBridge.SetDefaultPrinterIP(devs[i].LANIP)
			snap := a.bambuBridge.Snapshot(a.getTargetIP())
			if !snap.Running {
				_ = a.bambuBridge.Start(devs[i].LANIP, 6000, false, a.appendLog)
			}
		}
	}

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

// execRemoteCommand sends a CLI command over HTTP (RNDIS or Wi-Fi LAN IP) first,
// then falls back to WinUSB EPM.
func (a *AppState) execRemoteCommand(cmd string) (string, string, error) {
	return a.execRemoteCommandTimeout(cmd, 2500*time.Millisecond)
}

func (a *AppState) execRemoteCommandTimeout(cmd string, timeout time.Duration) (string, string, error) {
	cmd = strings.TrimSpace(cmd)
	if cmd == "" {
		return "", "", fmt.Errorf("命令为空")
	}
	if timeout <= 0 {
		timeout = 2500 * time.Millisecond
	}

	ip := a.getTargetIP()
	via := "RNDIS"
	if ip != DefaultDeviceIP {
		via = "Wi-Fi"
	}

	// 1. Try device HTTP (<targetIP>/api/cmd?c=...)
	cli := deviceHTTPClient(timeout)
	u := "http://" + ip + "/api/cmd?c=" + url.QueryEscape(cmd)
	if resp, err := cli.Get(u); err == nil {
		defer resp.Body.Close()
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 16384))
		a.mu.Lock()
		if a.targetIP == ip {
			a.rndis.Online = true
			a.rndis.IP = ip
		}
		a.mu.Unlock()
		return string(body), via, nil
	}

	// 2. Fallback: WinUSB EPM ExecCommand
	epm, err := OpenEPMClient()
	if err != nil {
		return "", "", fmt.Errorf("未检测到 %s (%s) 或 WinUSB EPM 设备", via, ip)
	}
	defer epm.Close()
	out, err := epm.ExecCommand(cmd)
	if err != nil {
		return "", "EPM", err
	}
	return out, "EPM", nil
}

func (a *AppState) startBackgroundMonitors(stopCh <-chan struct{}) {
	a.autoDiscoverFiles()
	a.refreshFelAsync(false)
	a.refreshAdbAsync(false)
	a.probeEpmAsync(false)
	a.probeRndisAsync(false)
	a.refreshDisksAsync(false)
	a.castSvc.RefreshSources()
	go a.vddMgr.Probe()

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

	// Auto-start reverse tunnel quietly so X2D RTSPS bridge & Bilibili work seamlessly
	go func() {
		time.Sleep(1200 * time.Millisecond)
		if !a.biliTunnel.IsRunning() {
			_ = a.biliTunnel.Start(fmt.Sprintf("%s:%d", a.getTargetIP(), TunnelTCPPort), a.appendLog)
		}
		if a.bambuBridge != nil {
			if enabled, pip, port := a.bambuBridge.AutoStartConfig(); enabled && pip != "" {
				_ = a.bambuBridge.Start(pip, port, false, a.appendLog)
			}
		}
	}()

	go func() {
		tick := time.NewTicker(4 * time.Second)
		defer tick.Stop()
		for {
			select {
			case <-stopCh:
				return
			case <-tick.C:
				a.mu.Lock()
				busy := a.busy || a.batchActive
				a.mu.Unlock()
				if !busy {
					a.refreshFelAsync(false)
					a.refreshAdbAsync(false)
					a.probeRndisAsync(false)
				}
			}
		}
	}()
}

func (a *AppState) shutdown() {
	a.mu.Lock()
	a.batchActive = false
	a.mu.Unlock()
	if a.castSvc != nil {
		a.castSvc.Stop(nil)
	}
	if a.pcmonSvc != nil {
		a.pcmonSvc.Stop(nil)
	}
	if a.biliTunnel != nil {
		a.biliTunnel.Stop()
	}
	if a.bambuBridge != nil {
		a.bambuBridge.Stop(false, nil)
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

	// Operator preview image proxy/cache endpoint
	mux.HandleFunc("/api/store/operators/preview/", func(w http.ResponseWriter, r *http.Request) {
		opID := strings.TrimPrefix(r.URL.Path, "/api/store/operators/preview/")
		if a.cloudStore != nil && opID != "" {
			if data, mime, err := a.cloudStore.GetOrFetchOperatorPreview(opID); err == nil && len(data) > 0 {
				w.Header().Set("Content-Type", mime)
				w.Header().Set("Cache-Control", "max-age=3600")
				_, _ = w.Write(data)
				return
			}
		}
		http.NotFound(w, r)
	})

	// Unified live state polling endpoint
	mux.HandleFunc("/api/state", func(w http.ResponseWriter, r *http.Request) {
		since, _ := strconv.Atoi(r.URL.Query().Get("log_since"))

		cat, epmDev, toSD, _, _ := a.appStore.Snapshot()
		cRun, cCfg, cSrcs, _, cStat, cMode, cFPS, cKbps, _ := a.castSvc.Snapshot()
		vddSt, _ := a.vddMgr.Snapshot()
		pRun, pHz, pSent, pPkt, _ := a.pcmonSvc.Snapshot()
		tRun, tReady, tAct, tTot := a.biliTunnel.Stats()
		xfelPath, libusbOK := FindXfel()
		zadigPath := FindZadig()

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
		disks := make([]map[string]any, 0, len(a.usbDisks))
		for _, d := range a.usbDisks {
			disks = append(disks, map[string]any{"label": d.Label(), "number": d.Number})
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
		brSnap := a.bambuBridge.Snapshot(a.targetIP)
		camHostStale := a.bambuDeviceCfg.Found && !a.bambuDeviceCfg.CloudOnly && a.bambuDeviceCfg.IP != "" &&
			brSnap.HostIP != "" && a.bambuDeviceCfg.CameraHost != "" && a.bambuDeviceCfg.CameraHost != brSnap.HostIP

		resp := map[string]any{
			"app_version": DisplayAppVersion(),
			"busy":        a.busy,
			"is_admin":    a.isAdmin,
			"progress": map[string]any{"pct": a.progressPct, "stage": a.progressStage},
			"fel": map[string]any{
				"connected":   a.felStatus.Connected,
				"soc":         a.felStatus.SocName,
				"raw_version": fmt.Sprintf("0x%08x", a.felStatus.ChipID),
				"nand":        a.felStatus.NandInfo,
				"err":         a.felStatus.RawError,
			},
			"adb": map[string]any{
				"connected": a.adbStatus.Connected,
				"count":     a.adbStatus.Count,
				"banner":    a.adbStatus.Banner,
				"err":       a.adbStatus.Error,
				"busy":      a.adbBusy,
			},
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
				"connected":  epmDev.Connected,
				"model":      epmDev.Model,
				"kernel":     epmDev.Kernel,
				"arch":       epmDev.Arch,
				"sd_mounted": epmDev.SDMounted,
				"nand_total": epmDev.NANDTotalBytes,
				"nand_free":  epmDev.NANDFreeBytes,
			},
			"ota": epmDev.OTAStatus,
			"rndis": map[string]any{
				"online":     a.rndis.Online,
				"ip":         a.rndis.IP,
				"target_ip":  a.targetIP,
				"is_wifi_ip": a.targetIP != DefaultDeviceIP,
				"model":      a.rndis.Model,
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
				"swap_br":       DefaultSwapBRForScreen(a.singleScreen),
				"boot_mode":     a.singleBootMode,
			},
			"batch": map[string]any{
				"pre_board_rev": a.preBoardRev,
				"pre_screen":    a.preScreen,
				"pre_swap_br":   DefaultSwapBRForScreen(a.preScreen),
				"pre_boot_mode": a.preBootMode,
				"active":        a.batchActive,
				"ok":            a.batchOK,
				"fail":          a.batchFail,
				"status":        a.batchStatus,
			},
			"sd": map[string]any{
				"has_img":  a.sdImg != nil,
				"summary":  sdSum,
				"err":      a.sdErr,
				"disks":    disks,
				"selected": a.selectedDisk,
			},
			"bambu": map[string]any{
				"logged_in":         bLogged,
				"uid":               bUID,
				"region":            bReg,
				"status":            a.bambuStatus,
				"busy":              a.bambuBusy,
				"devices":           bDevs,
				"device_cfg":        a.bambuDeviceCfg,
				"camera_host_stale": camHostStale,
				"bridge":            brSnap,
			},
			"env": map[string]any{
				"xfel_ok":  xfelPath != "" && libusbOK,
				"zadig_ok": zadigPath != "",
			},
			"vdd": map[string]any{
				"installed": vddSt.Installed,
				"enabled":   vddSt.Enabled,
			},
			"logs": newLogs,
		}
		a.mu.Unlock()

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
			})
		}
		resp["apps"] = map[string]any{"to_sd": toSD, "outdated_count": outdatedCount, "catalog": catOut}
		if a.cloudStore != nil {
			resp["store"] = a.cloudStore.Snapshot(epmDev.InstalledOpsFlash, epmDev.InstalledOpsSD)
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
		resp["tunnel"] = map[string]any{
			"running": tRun,
			"target":  a.biliTunnel.TargetAddr(),
			"ready":   tReady,
			"active":  tAct,
			"total":   tTot,
		}
		if a.updater != nil {
			resp["update"] = a.updater.Snapshot(DisplayAppVersion(), epmDev.OTAStatus, fwTag)
		}
		writeJSON(w, resp)
	})

	// Probe all interfaces
	mux.HandleFunc("/api/probe-all", func(w http.ResponseWriter, r *http.Request) {
		a.refreshFelAsync(true)
		a.refreshAdbAsync(true)
		a.probeEpmAsync(true)
		a.probeRndisAsync(true)
		writeJSON(w, map[string]any{"message": "正在探测 FEL / ADB / EPM / RNDIS 设备..."})
	})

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
		a.appendLog(fmt.Sprintf("[遥控:%s] %s", via, req.Cmd))
		writeJSON(w, map[string]any{"via": via, "output": out})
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
			// If toolbox was targeting the disconnected Wi-Fi IP, fall back to RNDIS IP
			if prevWifiIP != "" && a.getTargetIP() == prevWifiIP {
				_, _ = a.setTargetIP(DefaultDeviceIP)
			}
			_, _ = a.fetchWifiStatus(false)
		}()
		writeJSON(w, map[string]any{"message": "正在断开 Wi-Fi 连接..."})
	})

	mux.HandleFunc("/api/remote/screenshot", func(w http.ResponseWriter, r *http.Request) {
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
	mux.HandleFunc("/api/flash/config", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			FactoryClean *bool  `json:"factory_clean"`
			TurboRAM     *bool  `json:"turbo_ram"`
			Preconfig    *bool  `json:"preconfig"`
			BoardRev     *uint8 `json:"board_rev"`
			ScreenType   *uint8 `json:"screen_type"`
			BootMode     *uint8 `json:"boot_mode"`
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
			if a.singleBoardRev == 4 {
				a.singleScreen = 6
			} else {
				a.singleScreen = *req.ScreenType
			}
		}
		if req.BootMode != nil {
			a.singleBootMode = *req.BootMode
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
		opts := FlashOptions{
			TurboRAM:     a.turboRAM,
			FactoryClean: a.factoryClean,
			Preconfig:    a.singlePreconfig,
			BoardRev:     a.singleBoardRev,
			ScreenType:   a.singleScreen,
			SwapBR:       DefaultSwapBRForScreen(a.singleScreen),
			BootMode:     a.singleBootMode,
			Brightness:   6,
		}
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备开始烧录 SPI-NAND..."
		a.mu.Unlock()
		if opts.Preconfig {
			a.appendLog(fmt.Sprintf("[单机预配置烧录] 主板=%s 屏幕=%s 红蓝反转=%v 开机=%s",
				BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode)))
		}
		go func() {
			err := FlashSpinandOpts(pkg, opts, a.setProgress)
			a.mu.Lock()
			a.busy = false
			if err != nil {
				a.progressStage = "烧录失败: " + err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("[烧录失败] " + err.Error())
			}
			a.refreshFelAsync(false)
		}()
		writeJSON(w, map[string]any{"message": "已开始烧录 SPI-NAND..."})
	})

	// Zero-FEL A/B OTA upgrade over WinUSB EPM
	mux.HandleFunc("/api/ota/upgrade", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			AutoReboot *bool `json:"auto_reboot"`
		}
		readJSON(r, &req)
		autoReboot := true
		if req.AutoReboot != nil {
			autoReboot = *req.AutoReboot
		}
		a.mu.Lock()
		if a.busy || a.fwPkg == nil {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择固件或等待当前任务完成"})
			return
		}
		pkg := a.fwPkg
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备启动 A/B OTA 升级..."
		a.mu.Unlock()

		a.appStore.StartOTAUpgrade(pkg, autoReboot, a.setProgress, func(err error) {
			a.mu.Lock()
			a.busy = false
			a.mu.Unlock()
			if err == nil {
				time.Sleep(1500 * time.Millisecond)
				a.probeEpmAsync(false)
			}
		})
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
		writeJSON(w, map[string]any{"message": "已标记回滚上一槽位，重启后生效", "output": out})
	})

	// Batch preconfig (standard boards v0.2..v0.6 only; B0.1 excluded)
	mux.HandleFunc("/api/batch/config", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Rev      *uint8 `json:"pre_board_rev"`
			Screen   *uint8 `json:"pre_screen"`
			BootMode *uint8 `json:"pre_boot_mode"`
		}
		readJSON(r, &req)
		a.mu.Lock()
		if req.Rev != nil && *req.Rev <= 3 {
			a.preBoardRev = *req.Rev
		}
		if req.Screen != nil && *req.Screen <= 5 {
			a.preScreen = *req.Screen
		}
		if req.BootMode != nil {
			a.preBootMode = *req.BootMode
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
		go func() {
			zipPath := CachedOperatorZipPath(a.cloudStore.OpsCacheRoot(), opID)
			if st, err := os.Stat(zipPath); err != nil || st.IsDir() || st.Size() == 0 {
				a.setProgress(5, fmt.Sprintf("正在下载干员素材「%s」...", item.Name), "")
				downloaded, derr := a.cloudStore.DownloadOperatorSync(opID, a.appendLog)
				if derr != nil {
					a.setProgress(0, "干员素材下载失败", "[干员推送] "+derr.Error())
					return
				}
				zipPath = downloaded
			}
			if err := a.appStore.InstallOperatorZip(item.ID, item.Name, zipPath, req.ToSD, a.setProgress, nil); err != nil {
				a.setProgress(0, "干员推送失败: "+err.Error(), "[干员推送] "+err.Error())
			}
		}()
		dstName := "板载 Flash"
		if req.ToSD {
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
		openURLInDefaultBrowser(target)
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
			CameraHost string `json:"camera_host"`
			CameraPort int    `json:"camera_port"`
		}
		readJSON(r, &req)
		a.mu.Lock()
		sess := a.bambuSess
		if req.Index < 0 || req.Index >= len(a.bambuDevices) {
			a.mu.Unlock()
			writeJSON(w, map[string]any{"error": "请先选择一台拓竹打印机"})
			return
		}
		dev := a.bambuDevices[req.Index]
		a.mu.Unlock()
		if strings.TrimSpace(req.AccessCode) != "" {
			dev.AccessCode = strings.TrimSpace(req.AccessCode)
		}
		lanIP := strings.TrimSpace(req.LANIP)
		camHost := strings.TrimSpace(req.CameraHost)
		camPort := req.CameraPort
		if camHost != "" && camPort <= 0 {
			camPort = 6000
		}
		cfgTxt := BuildBambuConfigTextWithCamera(sess, dev, lanIP, req.CloudOnly, camHost, camPort)
		if camHost != "" && lanIP != "" && !req.CloudOnly && a.bambuBridge != nil {
			snap := a.bambuBridge.Snapshot(a.getTargetIP())
			if !snap.Running || snap.PrinterIP != lanIP || snap.ListenPort != camPort {
				_ = a.bambuBridge.Start(lanIP, camPort, true, a.appendLog)
			}
		}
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
	mux.HandleFunc("/api/bambu/read-device", func(w http.ResponseWriter, r *http.Request) {
		cfg, err := a.syncBambuFromDevice(true)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		writeJSON(w, map[string]any{"message": fmt.Sprintf("已读取设备配置（打印机 %s）", cfg.IP), "device_cfg": cfg})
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

	// Companion: Cast, VDD, PCMon, Tunnel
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
			a.appendLog(fmt.Sprintf("[固件缓存] 已自动加载并选中 %s（可直接在烧录中心刷写或 OTA）", variantDisplayLabel(variantID)))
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
		openURLInDefaultBrowser(target)
		writeJSON(w, map[string]any{"ok": true, "message": "已在浏览器中打开 Release 页面"})
	})
	mux.HandleFunc("/api/logs/clear", func(w http.ResponseWriter, r *http.Request) {
		a.mu.Lock()
		a.logs = nil
		a.mu.Unlock()
		writeJSON(w, map[string]any{"ok": true})
	})

	srv := &http.Server{Handler: mux}
	go func() { _ = srv.Serve(ln) }()
	return "http://" + ln.Addr().String(), srv, nil
}
