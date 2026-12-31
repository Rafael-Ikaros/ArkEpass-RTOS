package main

import (
	"context"
	"encoding/json"
	"log"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/admin"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/config"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/fwsync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storesync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/submissions"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/telemetry"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/webhook"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/websync"
)

func main() {
	cfg := config.LoadHubConfig()
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	if err := os.MkdirAll(cfg.DataDir, 0o755); err != nil {
		log.Fatalf("create data dir %s: %v", cfg.DataDir, err)
	}

	devStore, err := telemetry.OpenStore(filepath.Join(cfg.DataDir, "devices.db"))
	if err != nil {
		log.Fatalf("open telemetry db: %v", err)
	}
	defer devStore.Close()

	subStore, err := submissions.NewStoreWithDB(devStore.DB())
	if err != nil {
		log.Fatalf("init submissions schema: %v", err)
	}

	fw := fwsync.New(fwsync.Options{
		DataDir:              cfg.DataDir,
		GitHubRepo:           cfg.GitHubRepo,
		GitHubToken:          cfg.GitHubToken,
		GitHubAPIBase:        cfg.GitHubAPIBase,
		UpstreamMirrorPrefix: cfg.UpstreamMirrorPrefix,
		HubPublicURL:         cfg.HubPublicURL,
		AssetNodePublicURL:   cfg.AssetNodePublicURL,
		RetainVersions:       cfg.FWRetainVersions,
	})

	stores := storesync.New(storesync.Options{
		DataDir:              cfg.DataDir,
		GitHubRepo:           cfg.GitHubRepo,
		GitHubToken:          cfg.GitHubToken,
		GitHubRawBase:        cfg.GitHubRawBase,
		UpstreamMirrorPrefix: cfg.UpstreamMirrorPrefix,
		HubPublicURL:         cfg.HubPublicURL,
		AssetNodePublicURL:   cfg.AssetNodePublicURL,
		AssetNodeInternalURL: cfg.AssetNodeInternalURL,
		InternalSyncToken:    cfg.InternalSyncToken,
		OperatorsBranch:      cfg.OperatorsBranch,
		AppsBranch:           cfg.AppsBranch,
		ThemesBranch:         cfg.ThemesBranch,
	})

	subSvc := submissions.NewService(subStore, submissions.Options{
		DataDir:                  cfg.DataDir,
		HubPublicURL:             cfg.HubPublicURL,
		AssetNodePublicURL:       cfg.AssetNodePublicURL,
		AssetNodeInternalURL:     cfg.AssetNodeInternalURL,
		InternalSyncToken:        cfg.InternalSyncToken,
		Enabled:                  cfg.SubmissionsEnabled,
		Passcode:                 cfg.SubmissionPasscode,
		TurnstileSiteKey:         cfg.TurnstileSiteKey,
		TurnstileSecretKey:       cfg.TurnstileSecretKey,
		MaxOperatorMB:            cfg.SubmissionMaxOperatorMB,
		MaxThemeMB:               cfg.SubmissionMaxThemeMB,
		RatePerHour:              cfg.SubmissionRatePerHour,
		RateBurst:                cfg.SubmissionRateBurst,
		GitHubRepo:               cfg.GitHubRepo,
		GitHubArchiveToken:       cfg.GitHubArchiveToken,
		GitHubAPIBase:            cfg.GitHubAPIBase,
		OperatorsBranch:          cfg.OperatorsBranch,
		ThemesBranch:             cfg.ThemesBranch,
		GitHubOperatorArchiveTag: cfg.GitHubOperatorArchiveTag,
		OnStoreChanged:           stores.RebuildWithCommunity,
	})
	stores.SetCommunityProvider(subSvc.CommunityEntriesForStore)

	webSync := websync.New(websync.Options{
		DataDir:              cfg.DataDir,
		FallbackDir:          cfg.WebFallbackDir,
		GitHubRepo:           cfg.GitHubRepo,
		GitHubToken:          cfg.GitHubToken,
		GitHubAPIBase:        cfg.GitHubAPIBase,
		GitHubRawBase:        cfg.GitHubRawBase,
		UpstreamMirrorPrefix: cfg.UpstreamMirrorPrefix,
		WebBranch:            cfg.WebBranch,
		WebSubdir:            "web",
	})

	coord := webhook.NewCoordinator(ctx, webhook.CoordinatorOptions{
		WebhookSecret:        cfg.WebhookSecret,
		DebounceWindow:       cfg.WebhookDebounce,
		SyncInterval:         cfg.SyncInterval,
		AssetNodeInternalURL: cfg.AssetNodeInternalURL,
		InternalSyncToken:    cfg.InternalSyncToken,
		Runner: func(runCtx context.Context, reason string) error {
			log.Printf("[hub] starting sync (reason=%s)", reason)
			if reason == "webhook:web" {
				if webErr := webSync.Sync(runCtx); webErr != nil {
					log.Printf("[hub] web sync error: %v", webErr)
					return webErr
				}
				return nil
			}
			fwErr := fw.Sync(runCtx)
			if fwErr != nil {
				log.Printf("[hub] firmware sync error: %v", fwErr)
			}
			stErr := stores.Sync(runCtx)
			if stErr != nil {
				log.Printf("[hub] stores sync error: %v", stErr)
			}
			webErr := webSync.Sync(runCtx)
			if webErr != nil {
				log.Printf("[hub] web sync error: %v", webErr)
			}
			if fwErr != nil {
				return fwErr
			}
			if stErr != nil {
				return stErr
			}
			return webErr
		},
	})
	coord.StartScheduler(ctx)
	if cfg.SyncOnStart {
		coord.TriggerNow("startup")
	}

	mux := http.NewServeMux()

	// Discovery & health
	mux.HandleFunc("/healthz", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Access-Control-Allow-Origin", "*")
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "service": "arkepass-hub"})
	})
	mux.HandleFunc("/api/v1/config.json", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Access-Control-Allow-Origin", "*")
		w.Header().Set("Access-Control-Allow-Methods", "GET, OPTIONS")
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		if r.Method == http.MethodOptions {
			w.WriteHeader(http.StatusNoContent)
			return
		}
		_ = json.NewEncoder(w).Encode(map[string]any{
			"schema":             1,
			"hub_url":            cfg.HubPublicURL,
			"asset_url":          cfg.AssetNodePublicURL,
			"manifest_url":       cfg.HubPublicURL + "/api/v1/update-manifest.json",
			"releases_url":       cfg.HubPublicURL + "/api/v1/releases.json",
			"telemetry_endpoint": cfg.HubPublicURL + "/api/v1/telemetry/device",
			"stores": map[string]string{
				"operators": cfg.HubPublicURL + "/api/v1/store/operators/index.json",
				"apps":      cfg.HubPublicURL + "/api/v1/store/apps/index.json",
				"themes":    cfg.HubPublicURL + "/api/v1/store/themes/index.json",
			},
			"submissions": map[string]any{
				"enabled":            cfg.SubmissionsEnabled,
				"endpoint":           cfg.HubPublicURL + "/api/v1/submissions",
				"kinds":              []string{"operators", "themes"},
				"max_operator_mb":    cfg.SubmissionMaxOperatorMB,
				"max_theme_mb":       cfg.SubmissionMaxThemeMB,
				"require_passcode":   cfg.SubmissionPasscode != "",
				"turnstile_site_key": cfg.TurnstileSiteKey,
			},
		})
	})

	// Firmware routes
	mux.HandleFunc("/api/v1/update-manifest.json", fw.HandleManifest)
	mux.HandleFunc("/api/v1/releases.json", fw.HandleReleases)
	mux.HandleFunc("/files/firmware/", fw.HandleFile)

	// Store index & preview routes
	mux.HandleFunc("/api/v1/store/", stores.HandleIndex)
	mux.HandleFunc("/files/store-previews/", stores.HandlePreview)

	// Community public submission routes
	mux.HandleFunc("/api/v1/submissions", subSvc.HandleSubmissions)
	mux.HandleFunc("/api/v1/submissions/", subSvc.HandleSubmissionByID)

	// Webhook & telemetry
	mux.HandleFunc("/api/v1/webhook/github", coord.HandleWebhook)
	mux.Handle("/api/v1/telemetry/device", telemetry.NewHandler(devStore, cfg.TelemetryRatePerMin, cfg.TelemetryBurst))

	// Admin API & HTML UI
	adminSrv := admin.New(admin.Options{
		AdminToken:           cfg.AdminToken,
		InternalSyncToken:    cfg.InternalSyncToken,
		AssetNodeInternalURL: cfg.AssetNodeInternalURL,
		Store:                devStore,
		FWSync:               fw,
		StoreSync:            stores,
		WebSync:              webSync,
		Submissions:          subSvc,
		Coordinator:          coord,
	})
	adminSrv.Register(mux)

	// Hot-updated WebUSB static console (fallback to /srv/web)
	mux.HandleFunc("/", webSync.HandleWeb)

	srv := &http.Server{
		Addr:              cfg.ListenAddr,
		Handler:           mux,
		ReadHeaderTimeout: 15 * time.Second,
	}

	go func() {
		<-ctx.Done()
		shutdownCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		_ = srv.Shutdown(shutdownCtx)
	}()

	log.Printf("[arkepass-hub] listening on %s (data=%s, hub=%s, asset=%s)",
		cfg.ListenAddr, cfg.DataDir, cfg.HubPublicURL, cfg.AssetNodePublicURL)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("server error: %v", err)
	}
}
