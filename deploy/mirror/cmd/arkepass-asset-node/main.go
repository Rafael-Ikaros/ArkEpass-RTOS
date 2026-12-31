package main

import (
	"context"
	"log"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/assetsync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/config"
)

func main() {
	cfg := config.LoadAssetConfig()
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	if err := os.MkdirAll(cfg.DataDir, 0o755); err != nil {
		log.Fatalf("create data dir %s: %v", cfg.DataDir, err)
	}

	node := assetsync.New(ctx, assetsync.Options{
		DataDir:               cfg.DataDir,
		GitHubRepo:            cfg.GitHubRepo,
		GitHubToken:           cfg.GitHubToken,
		GitHubAPIBase:         cfg.GitHubAPIBase,
		GitHubRawBase:         cfg.GitHubRawBase,
		UpstreamMirrorPrefix:  cfg.UpstreamMirrorPrefix,
		InternalSyncToken:     cfg.InternalSyncToken,
		RetainReleaseVersions: cfg.FWRetainVersions,
		SyncConcurrency:       cfg.SyncConcurrency,
		SyncInterval:         cfg.SyncInterval,
		AutoTranscodeHEVC:    cfg.AutoTranscodeHEVC,
		TranscodeConcurrency: cfg.TranscodeConcurrency,
		FFmpegPath:           cfg.FFmpegPath,
		FFprobePath:          cfg.FFprobePath,
		OperatorsBranch:      cfg.OperatorsBranch,
		AppsBranch:           cfg.AppsBranch,
		ThemesBranch:         cfg.ThemesBranch,
	})
	node.StartScheduler(ctx)
	if cfg.SyncOnStart {
		node.TriggerAsync()
	}

	mux := http.NewServeMux()
	node.Register(mux)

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

	log.Printf("[arkepass-asset-node] listening on %s (data=%s, concurrency=%d, auto_transcode_hevc=%v, transcode_concurrency=%d)",
		cfg.ListenAddr, cfg.DataDir, cfg.SyncConcurrency, cfg.AutoTranscodeHEVC, cfg.TranscodeConcurrency)
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("server error: %v", err)
	}
}
