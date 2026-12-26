//go:build !windows

package core

import (
	"context"
	"fmt"
	"os"
	"os/signal"
	"runtime"
	"strings"
	"syscall"
	"time"
)

// RunDesktop runs the local WebUI server on non-Windows desktop hosts (Linux/macOS).
func RunDesktop() {
	initTab := ""
	noBrowser := false
	for _, arg := range os.Args[1:] {
		switch {
		case strings.HasPrefix(arg, "--tab="):
			initTab = strings.TrimPrefix(arg, "--tab=")
		case arg == "--no-browser" || arg == "--headless":
			noBrowser = true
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
	fmt.Println("WEBUI_URL=" + targetURL)
	fmt.Printf("ArkEPass RTOS 工具箱 (%s) 已启动，请在浏览器打开: %s\n", DisplayAppVersion(), targetURL)
	if runtime.GOOS == "linux" {
		fmt.Println("提示：如遇到 USB 权限不足，请运行随附的 `sudo ./install-udev.sh` 安装 udev 规则后重插设备。")
	}
	if !noBrowser && runtime.GOOS != "android" && runtime.GOOS != "ios" {
		go func(u string) {
			time.Sleep(250 * time.Millisecond)
			openURLInDefaultBrowser(u)
		}(targetURL)
	}

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)
	<-sigCh
	_ = srv.Shutdown(context.Background())
}
