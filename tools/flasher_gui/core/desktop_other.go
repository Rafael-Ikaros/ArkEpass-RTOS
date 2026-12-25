//go:build !windows

package core

import (
	"context"
	"fmt"
	"os"
	"os/signal"
	"strings"
	"syscall"
)

// RunDesktop runs the headless local WebUI server on non-Windows desktop hosts (Linux/macOS).
func RunDesktop() {
	initTab := ""
	for _, arg := range os.Args[1:] {
		if strings.HasPrefix(arg, "--tab=") {
			initTab = strings.TrimPrefix(arg, "--tab=")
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

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)
	<-sigCh
	_ = srv.Shutdown(context.Background())
}
