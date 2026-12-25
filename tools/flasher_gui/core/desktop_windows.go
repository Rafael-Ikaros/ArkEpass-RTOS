//go:build windows

package core

import (
	"fmt"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/jchv/go-webview2"
)

var (
	modUser32Main            = syscall.NewLazyDLL("user32.dll")
	procSetProcessDpiAware   = modUser32Main.NewProc("SetProcessDPIAware")
	procGetDpiForWindow      = modUser32Main.NewProc("GetDpiForWindow")
	procGetDpiForSystem      = modUser32Main.NewProc("GetDpiForSystem")
	procSystemParametersInfo = modUser32Main.NewProc("SystemParametersInfoW")
	procSetWindowPos         = modUser32Main.NewProc("SetWindowPos")
	modDwmapi                = syscall.NewLazyDLL("dwmapi.dll")
	procDwmSetWindowAttr     = modDwmapi.NewProc("DwmSetWindowAttribute")
)

const (
	spiGetWorkArea = 0x0030
	swpNoZOrder    = 0x0004
	swpNoActivate  = 0x0010
)

func getWindowDPI(hwnd unsafe.Pointer) int {
	if hwnd != nil && procGetDpiForWindow.Find() == nil {
		if d, _, _ := procGetDpiForWindow.Call(uintptr(hwnd)); d >= 72 && d <= 480 {
			return int(d)
		}
	}
	if procGetDpiForSystem.Find() == nil {
		if d, _, _ := procGetDpiForSystem.Call(); d >= 72 && d <= 480 {
			return int(d)
		}
	}
	return 96
}

func computeInitialWindowRect(hwnd unsafe.Pointer, logicalW, logicalH int) (x, y, w, h int) {
	dpi := getWindowDPI(hwnd)
	physW := (logicalW * dpi) / 96
	physH := (logicalH * dpi) / 96

	var wa rect
	r, _, _ := procSystemParametersInfo.Call(spiGetWorkArea, 0, uintptr(unsafe.Pointer(&wa)), 0)
	if r != 0 && wa.Right > wa.Left && wa.Bottom > wa.Top {
		workW := int(wa.Right - wa.Left)
		workH := int(wa.Bottom - wa.Top)
		maxW := (workW * 94) / 100
		maxH := (workH * 92) / 100
		if physW > maxW {
			physW = maxW
		}
		if physH > maxH {
			physH = maxH
		}
		x = int(wa.Left) + (workW-physW)/2
		y = int(wa.Top) + (workH-physH)/2
		return x, y, physW, physH
	}
	return 80, 60, physW, physH
}

func enableDarkTitleBar(hwnd unsafe.Pointer) {
	if hwnd == nil {
		return
	}
	var dark int32 = 1
	// DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win11 / Win10 20H1+), fallback 19
	r, _, _ := procDwmSetWindowAttr.Call(uintptr(hwnd), 20, uintptr(unsafe.Pointer(&dark)), 4)
	if r != 0 {
		_, _, _ = procDwmSetWindowAttr.Call(uintptr(hwnd), 19, uintptr(unsafe.Pointer(&dark)), 4)
	}
}

func RunDesktop() {
	runtime.LockOSThread()
	_, _, _ = procSetProcessDpiAware.Call()
	if exe, err := os.Executable(); err == nil {
		CleanupOldExecutable(exe)
	}

	initTab := ""
	serveOnly := false
	bambuBridgeArg := ""
	for _, arg := range os.Args[1:] {
		if strings.HasPrefix(arg, "--tab=") {
			initTab = strings.TrimPrefix(arg, "--tab=")
		} else if arg == "--serve-only" {
			serveOnly = true
		} else if strings.HasPrefix(arg, "--bambu-bridge=") {
			bambuBridgeArg = strings.TrimPrefix(arg, "--bambu-bridge=")
		}
	}

	app := newAppState()
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		fmt.Fprintf(os.Stderr, "HTTP server start failed: %v\n", err)
		os.Exit(1)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	stopCh := make(chan struct{})
	defer close(stopCh)
	app.startBackgroundMonitors(stopCh)

	if bambuBridgeArg != "" {
		bHost := bambuBridgeArg
		bPort := 6000
		if h, p, err := net.SplitHostPort(bambuBridgeArg); err == nil {
			bHost = h
			if pn, perr := strconv.Atoi(p); perr == nil && pn > 0 && pn <= 65535 {
				bPort = pn
			}
		}
		if err := app.bambuBridge.Start(bHost, bPort, false, app.appendLog); err != nil {
			fmt.Fprintf(os.Stderr, "Bambu LAN bridge start failed: %v\n", err)
		} else {
			snap := app.bambuBridge.Snapshot("")
			fmt.Printf("BAMBU_BRIDGE=tls://%s:%d -> %s\n", snap.HostIP, snap.ListenPort, snap.PrinterIP)
		}
	}

	targetURL := baseURL + "/"
	if initTab != "" {
		targetURL += "?tab=" + initTab
	}

	if serveOnly {
		fmt.Println("WEBUI_URL=" + targetURL)
		select {}
	}

	dataDir := filepath.Join(os.TempDir(), "ArkEPassToolbox_WebView2")
	w := webview2.NewWithOptions(webview2.WebViewOptions{
		Debug:     false,
		AutoFocus: true,
		DataPath:  dataDir,
		WindowOptions: webview2.WindowOptions{
			Title:  "ArkEPass 统一桌面工具箱 · " + DisplayAppVersion(),
			Width:  1240,
			Height: 820,
			IconId: 2,
			Center: true,
		},
	})
	if w == nil {
		// Graceful fallback if Edge WebView2 Runtime is not installed on an older Windows PC
		app.appendLog("[界面] 未检测到 Edge WebView2 运行时，已自动在默认浏览器中打开工具箱。")
		openURLInDefaultBrowser(targetURL)
		for {
			time.Sleep(time.Hour)
		}
	}
	defer w.Destroy()

	app.onQuit = func() {
		w.Dispatch(func() {
			w.Terminate()
		})
	}

	enableDarkTitleBar(w.Window())
	wx, wy, ww, wh := computeInitialWindowRect(w.Window(), 1320, 860)
	w.SetSize(ww, wh, webview2.HintNone)
	if hwnd := w.Window(); hwnd != nil {
		_, _, _ = procSetWindowPos.Call(uintptr(hwnd), 0, uintptr(wx), uintptr(wy), uintptr(ww), uintptr(wh), swpNoZOrder|swpNoActivate)
	}
	w.Navigate(targetURL)
	w.Run()
}
