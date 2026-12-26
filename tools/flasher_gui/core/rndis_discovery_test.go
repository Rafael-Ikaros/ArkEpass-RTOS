package core

import (
	"bytes"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"reflect"
	"strings"
	"testing"
	"time"
)

func TestNormalizeAndArkEPassMAC(t *testing.T) {
	cases := []struct {
		raw  string
		want string
		isEP bool
	}{
		{"02-E5-50-00-01-01", "02:e5:50:00:01:01", true},
		{"2:e5:50:b0:1:1", "02:e5:50:b0:01:01", true},
		{"aa:bb:cc:dd:ee:ff", "aa:bb:cc:dd:ee:ff", false},
		{"00:00:00:00:00:00", "", false},
		{"ff-ff-ff-ff-ff-ff", "", false},
		{"01-00-5e-00-00-16", "", false}, // multicast MAC
		{"not-a-mac", "", false},
	}
	for _, tc := range cases {
		if got := normalizeMAC(tc.raw); got != tc.want {
			t.Errorf("normalizeMAC(%q) = %q, want %q", tc.raw, got, tc.want)
		}
		if got := isArkEPassMAC(tc.raw); got != tc.isEP {
			t.Errorf("isArkEPassMAC(%q) = %v, want %v", tc.raw, got, tc.isEP)
		}
	}
}

func TestParseARPTableCrossPlatform(t *testing.T) {
	// 1. Chinese Windows `arp -a`
	winZH := `
接口: 192.168.7.2 --- 0x15
  Internet 地址         物理地址              类型
  192.168.7.1           02-e5-50-00-01-01     动态
  192.168.7.255         ff-ff-ff-ff-ff-ff     静态
  224.0.0.22            01-00-5e-00-00-16     静态

接口: 192.168.31.10 --- 0x8
  192.168.31.142        02-e5-50-b0-01-01     动态
  198.18.0.2            02-e5-50-00-01-99     动态
  169.254.12.34         02-e5-50-00-01-88     动态
`
	gotWin := parseARPTable(winZH)
	if len(gotWin) != 2 {
		t.Fatalf("winZH parsed %d neighbors (%+v), want 2", len(gotWin), gotWin)
	}
	if gotWin[0].IP != "192.168.7.1" || gotWin[0].MAC != "02:e5:50:00:01:01" || gotWin[0].Iface != "192.168.7.2" {
		t.Errorf("unexpected winZH[0]: %+v", gotWin[0])
	}
	if gotWin[1].IP != "192.168.31.142" || gotWin[1].MAC != "02:e5:50:b0:01:01" {
		t.Errorf("unexpected winZH[1]: %+v", gotWin[1])
	}

	// 2. Linux /proc/net/arp
	linuxARP := `IP address       HW type     Flags       HW address            Mask     Device
192.168.7.1      0x1         0x2         02:e5:50:00:01:01     *        usb0
192.168.7.99     0x1         0x0         00:00:00:00:00:00     *        usb0
10.0.0.5         0x1         0x2         aa:bb:cc:11:22:33     *        wlan0
`
	gotLinux := parseARPTable(linuxARP)
	if len(gotLinux) != 2 {
		t.Fatalf("linuxARP parsed %d neighbors (%+v), want 2", len(gotLinux), gotLinux)
	}
	if gotLinux[0].IP != "192.168.7.1" || gotLinux[0].Iface != "usb0" {
		t.Errorf("unexpected linux[0]: %+v", gotLinux[0])
	}

	// 3. macOS `arp -a` (short hex octets)
	macARP := `? (192.168.137.1) at 2:e5:50:0:1:1 on en7 ifscope [ethernet]
? (192.168.137.255) at ff:ff:ff:ff:ff:ff on en7 ifscope [ethernet]
? (192.168.31.50) at (incomplete) on en0 ifscope [ethernet]
`
	gotMac := parseARPTable(macARP)
	if len(gotMac) != 1 || gotMac[0].IP != "192.168.137.1" || gotMac[0].MAC != "02:e5:50:00:01:01" || gotMac[0].Iface != "en7" {
		t.Fatalf("unexpected macARP result: %+v", gotMac)
	}
}

func TestBuildRNDISCandidateIPsPriorityAndFiltering(t *testing.T) {
	ifaces := []netIfaceSnapshot{
		{
			Name:  "Loopback",
			Flags: net.FlagUp | net.FlagLoopback,
			Addrs: []string{"127.0.0.1/8"},
		},
		{
			Name:  "Mihomo TUN",
			Flags: net.FlagUp,
			Addrs: []string{"198.18.0.1/16"},
		},
		{
			Name:  "Ethernet 5 (USB RNDIS)",
			Flags: net.FlagUp,
			MAC:   "02:e5:50:00:01:02",
			Addrs: []string{"192.168.137.2/24"},
		},
		{
			Name:  "Wi-Fi",
			Flags: net.FlagUp,
			MAC:   "a4:5e:60:11:22:33",
			Addrs: []string{"192.168.31.10/24"},
		},
	}
	neighbors := []arpNeighbor{
		{IP: "192.168.31.1", MAC: "c8:3a:35:aa:bb:cc", Iface: "Wi-Fi"},   // router, should NOT be included
		{IP: "192.168.31.142", MAC: "02:e5:50:b0:01:01", Iface: "Wi-Fi"}, // ArkEPass Wi-Fi
		{IP: "192.168.137.9", MAC: "02:e5:50:00:01:01", Iface: "RNDIS"},  // ArkEPass RNDIS
		{IP: "192.168.137.55", MAC: "12:34:56:78:9a:bc", Iface: "RNDIS"}, // Same RNDIS subnet neighbor
		{IP: "192.168.137.2", MAC: "02:e5:50:00:01:02", Iface: "RNDIS"},  // Host own IP, must skip
	}

	got := buildRNDISCandidateIPs(ifaces, neighbors, DefaultDeviceIP)
	want := []string{
		"192.168.137.9",  // Priority 1a: ArkEPass MAC in RNDIS subnet
		"192.168.31.142", // Priority 1b: ArkEPass MAC on LAN/Wi-Fi
		"192.168.137.1",  // Priority 2: derived .1 peer on RNDIS subnet (.2 skipped as local IP)
		"192.168.137.55", // Priority 3: other ARP neighbor in RNDIS subnet
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("buildRNDISCandidateIPs = %v, want %v", got, want)
	}
}

func TestArkEPassProbeResponseValidation(t *testing.T) {
	// Fake router returning HTTP 200 HTML login page must be rejected
	routerSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		_, _ = w.Write([]byte("<!DOCTYPE html><html><title>Router Login</title></html>"))
	}))
	defer routerSrv.Close()
	if model, ok := probeDeviceBaseURL(routerSrv.URL, "RNDIS", time.Second); ok {
		t.Fatalf("router HTML page falsely matched as ArkEPass: %q", model)
	}

	// Fake server returning 302 redirect to /login must be rejected
	redirectSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, "/login", http.StatusFound)
	}))
	defer redirectSrv.Close()
	if model, ok := probeDeviceBaseURL(redirectSrv.URL, "RNDIS", time.Second); ok {
		t.Fatalf("redirect response falsely matched as ArkEPass: %q", model)
	}

	// Fake generic JSON server must be rejected
	genericSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_, _ = w.Write([]byte(`{"status":"ok","version":"1.0"}`))
	}))
	defer genericSrv.Close()
	if model, ok := probeDeviceBaseURL(genericSrv.URL, "RNDIS", time.Second); ok {
		t.Fatalf("generic JSON server falsely matched as ArkEPass: %q", model)
	}

	// Genuine ArkEPass /api/info + /api/cmd?c=syscfg server must pass
	epSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.RequestURI() {
		case "/api/info":
			w.Header().Set("Content-Type", "application/json; charset=utf-8")
			_, _ = w.Write([]byte(`{"device":"ArkEPass FreeRTOS","ip":"192.168.7.1","uptime_ms":12345,"boot_app":"none","op_count":3,"bat_mv":4120}`))
		case "/api/cmd?c=syscfg":
			w.Header().Set("Content-Type", "text/plain")
			_, _ = w.Write([]byte("board=v0.6 soc=F1C200s"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer epSrv.Close()
	model, ok := probeDeviceBaseURL(epSrv.URL, "RNDIS", time.Second)
	if !ok || !strings.Contains(model, "F1C200s") {
		t.Fatalf("real ArkEPass response failed probe: ok=%v model=%q", ok, model)
	}
}

func TestAutoDiscoverFallbackAndDiscoverHTTPAPI(t *testing.T) {
	// Real httptest server backing the discovered IP
	epSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/info" {
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"device":"ArkEPass FreeRTOS","uptime_ms":500,"boot_app":"none"}`))
			return
		}
		if r.URL.RequestURI() == "/api/cmd?c=syscfg" {
			_, _ = w.Write([]byte("soc=F1C200s"))
			return
		}
		http.NotFound(w, r)
	}))
	defer epSrv.Close()

	app := newAppState()
	app.discoverCandidatesFn = func(excludeIP string) []string {
		return []string{"192.168.137.1", "192.168.137.9"}
	}
	app.deviceProbeFn = func(ip string, timeout time.Duration) (string, bool) {
		if ip == "192.168.137.9" {
			return probeDeviceBaseURL(epSrv.URL, "RNDIS", timeout)
		}
		return "", false
	}

	// Default targetIP (192.168.7.1) fails -> should auto-discover 192.168.137.9
	online, ip, model, discovered := app.probeDeviceSync(false, true)
	if !online || !discovered || ip != "192.168.137.9" {
		t.Fatalf("auto-discovery failed: online=%v discovered=%v ip=%q model=%q", online, discovered, ip, model)
	}
	if got := app.getTargetIP(); got != "192.168.137.9" {
		t.Fatalf("targetIP after auto-discovery = %q, want 192.168.137.9", got)
	}

	// Verify /api/device/discover endpoint works end-to-end
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Manually set an unreachable Wi-Fi IP; first background probe must NOT immediately override it
	if _, err := app.setTargetIP("192.168.31.200"); err != nil {
		t.Fatalf("setTargetIP failed: %v", err)
	}
	online, _, _, discovered = app.probeDeviceSync(false, true)
	if online || discovered || app.getTargetIP() != "192.168.31.200" {
		t.Fatalf("manual Wi-Fi IP overridden too early: online=%v discovered=%v target=%q", online, discovered, app.getTargetIP())
	}

	// Calling POST /api/device/discover should immediately discover and switch to 192.168.137.9
	resp, err := http.Post(baseURL+"/api/device/discover", "application/json", nil)
	if err != nil {
		t.Fatalf("POST /api/device/discover failed: %v", err)
	}
	var res map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&res)
	resp.Body.Close()
	if res["ok"] != true || res["discovered"] != true || res["ip"] != "192.168.137.9" {
		t.Fatalf("unexpected /api/device/discover response: %+v", res)
	}
}

func TestWebUIDiscoverButtonEmbedded(t *testing.T) {
	data, err := webuiFS.ReadFile("webui/index.html")
	if err != nil {
		t.Fatalf("webuiFS.ReadFile(webui/index.html) failed: %v", err)
	}
	html := string(data)
	for _, needle := range []string{
		`id="btn-ov-discover"`,
		`id="btn-wifi-discover"`,
		`id="btn-comp-discover"`,
		`async function discoverDevice(btn)`,
		`/api/device/discover`,
		`function renderMarkdownSafe(md)`,
		`function formatDeviceModelDisplay(model, screen, display)`,
		`面向 ArkEPass 电子通行证与拓展屏设备的跨平台工具`,
		`input:not([type="checkbox"]):not([type="radio"])`,
		`body.is-mobile .page-hdr{flex-direction:row;flex-wrap:wrap`,
		`body.is-mobile .mob-span-2{grid-column:1 / -1}`,
		`body.is-mobile #ops-faction-seg{flex-wrap:nowrap;overflow-x:auto`,
		`id="nav-item-device"`,
		`id="nav-item-content"`,
		`id="nav-item-firmware"`,
		`id="desk-subnav-device"`,
		`id="desk-subnav-content"`,
		`id="desk-subnav-firmware"`,
		`id="desk-subnav-tools"`,
		`驱动工具与更新`,
		`id="topbar-epm-select"`,
		`id="ov-epm-select"`,
		`/api/device/select`,
		`let epmSwitching = false`,
		`resetDeviceBoundViewsAfterSwitch`,
		`id="page-files"`,
		`id="mob-seg-files"`,
		`/api/files/list`,
		`/api/files/upload`,
		`/api/mtp/open-explorer`,
		`id="wifi-manual-ip"`,
		`USB OTG FEL 极速线刷`,
		`id="bambu-bridge-fold"`,
		`function isLegacy32MDevice(s)`,
		`仅使用云端模式（跨网段/异地看打印状态，无实时监控画面）`,
		`支持登录拓竹账号与拓竹副屏直连绑定`,
		`id="page-themes"`,
		`id="page-bootanim"`,
		`function goDesktopGroup(group)`,
		`function renderThemesGrid()`,
		`function renderBootAnimGrid()`,
		`async function previewBootSplashStyle(style)`,
		`href="/favicon.ico"`,
		`src="/logo.png"`,
	} {
		if !strings.Contains(html, needle) {
			t.Errorf("embedded webui/index.html missing expected marker %q", needle)
		}
	}
}

func TestWebUIIconAssetsServed(t *testing.T) {
	app := newAppState()
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	resp, err := http.Get(baseURL + "/logo.png")
	if err != nil {
		t.Fatalf("GET /logo.png failed: %v", err)
	}
	body, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || resp.Header.Get("Content-Type") != "image/png" {
		t.Fatalf("GET /logo.png status=%d ct=%q", resp.StatusCode, resp.Header.Get("Content-Type"))
	}
	if !bytes.HasPrefix(body, []byte{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'}) {
		t.Fatalf("/logo.png does not have PNG header (%d bytes)", len(body))
	}

	resp, err = http.Get(baseURL + "/favicon.ico")
	if err != nil {
		t.Fatalf("GET /favicon.ico failed: %v", err)
	}
	body, _ = io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || resp.Header.Get("Content-Type") != "image/x-icon" {
		t.Fatalf("GET /favicon.ico status=%d ct=%q", resp.StatusCode, resp.Header.Get("Content-Type"))
	}
	if !bytes.HasPrefix(body, []byte{0x00, 0x00, 0x01, 0x00}) {
		t.Fatalf("/favicon.ico does not have ICO header (%d bytes)", len(body))
	}
}

func TestParseRemoteDeviceMetaAndDefaultPreconfig(t *testing.T) {
	app := newAppState()
	if !app.singlePreconfig {
		t.Fatalf("expected singlePreconfig default to be true")
	}

	m1, k1, a1, s1, d1 := parseRemoteDeviceMeta(
		"ArkEPass RTOS (F1C200s 64 MiB / ARM926EJ-S)\n  CPU=600 MHz",
		"SysCfg seq=5 rev=v0.6 screen=laowu swap_br=1 cpu=600MHz",
	)
	if m1 != "ArkEPass F1C200s v0.6" || k1 != "ArkEPass RTOS (FreeRTOS)" || a1 != "ARM926EJ-S" || s1 != "360x640" || d1 != "360x640 (laowu)" {
		t.Fatalf("unexpected F1C200s meta: model=%q kernel=%q arch=%q screen=%q display=%q", m1, k1, a1, s1, d1)
	}

	m2, k2, a2, s2, d2 := parseRemoteDeviceMeta(
		"ArkEPass RTOS (F1C200s 64 MiB / ARM926EJ-S)",
		"SysCfg seq=2 rev=b0.1 screen=lcd10 swap_br=1",
	)
	if m2 != "ArkEPass B0.1 (10\" 800×1280)" || k2 != "ArkEPass RTOS (FreeRTOS)" || a2 != "ARM926EJ-S" || s2 != "800x1280" || d2 != "800x1280 (lcd10)" {
		t.Fatalf("unexpected B0.1 meta: model=%q kernel=%q arch=%q screen=%q display=%q", m2, k2, a2, s2, d2)
	}
}
