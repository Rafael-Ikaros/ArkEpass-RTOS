//go:build windows

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/jchv/go-webview2"
)

var (
	modUser32Main           = syscall.NewLazyDLL("user32.dll")
	procSetProcessDpiAware  = modUser32Main.NewProc("SetProcessDPIAware")
	modDwmapi               = syscall.NewLazyDLL("dwmapi.dll")
	procDwmSetWindowAttr    = modDwmapi.NewProc("DwmSetWindowAttribute")
)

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

func main() {
	runtime.LockOSThread()
	_, _, _ = procSetProcessDpiAware.Call()

	initTab := ""
	serveOnly := false
	for _, arg := range os.Args[1:] {
		if strings.HasPrefix(arg, "--tab=") {
			initTab = strings.TrimPrefix(arg, "--tab=")
		} else if arg == "--serve-only" {
			serveOnly = true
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
			Title:  "ArkEPass 统一桌面工具箱 · v1.1.0",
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
	w.SetSize(1240, 820, webview2.HintNone)
	w.Navigate(targetURL)
	w.Run()
}
