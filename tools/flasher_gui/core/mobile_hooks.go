package core

import (
	"context"
	"strings"
	"time"
)

// SetBuildInfo applies build-time version metadata injected into package main.
func SetBuildInfo(version, commit, buildDate string) {
	if v := strings.TrimSpace(version); v != "" {
		AppVersion = v
	}
	if c := strings.TrimSpace(commit); c != "" {
		AppCommit = c
	}
	if d := strings.TrimSpace(buildDate); d != "" {
		AppBuildDate = d
	}
}

// StartMobileServer launches the local loopback WebUI server configured for a mobile host shell
// (Android/iOS via gomobile). It returns the ready-to-load WebView URL, a channel closed when
// shutdown finishes, and the live AppState handle.
func StartMobileServer(ctx context.Context, opts AppStateOptions) (string, <-chan struct{}, *AppState, error) {
	opts.MobileMode = true
	app := newAppStateWithOptions(opts)
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		app.shutdown()
		return "", nil, nil, err
	}

	stopCh := make(chan struct{})
	app.startBackgroundMonitors(stopCh)

	done := make(chan struct{})
	go func() {
		defer close(done)
		<-ctx.Done()
		close(stopCh)
		shutCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		_ = srv.Shutdown(shutCtx)
		app.shutdown()
	}()

	return baseURL + "/?mobile=1", done, app, nil
}

// TriggerProbe immediately re-probes EPM (and any active platform interfaces).
// Intended to be called by the mobile host shell on USB attach/permission/detach events.
func (a *AppState) TriggerProbe() {
	if a == nil {
		return
	}
	a.probeEpmAsync(true)
	a.probeAllPlatform(false)
}
