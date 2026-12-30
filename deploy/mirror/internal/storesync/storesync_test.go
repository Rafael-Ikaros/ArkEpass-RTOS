package storesync

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"sync"
	"testing"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func TestStoreSyncRewritesAllThreeIndexesToAssetNode(t *testing.T) {
	opPreview := []byte("PNG-OPERATOR-PREVIEW")
	appIcon := []byte("PNG-APP-ICON")
	themePreview := []byte("PNG-THEME-PREVIEW")

	opIdx := map[string]any{
		"schema": 1,
		"kind":   "operators",
		"operators": []map[string]any{
			{
				"id":             "amiya",
				"name":           "Amiya",
				"sha256":         "1111111111111111111111111111111111111111111111111111111111111111",
				"size":           1024,
				"pack_path":      "packs/amiya.zip",
				"download_url":   "https://github.com/test/repo/releases/download/operator-packs-1/amiya.zip",
				"preview_path":   "previews/amiya.png",
				"preview_sha256": storeutil.SHA256Bytes(opPreview),
			},
		},
	}
	appIdx := map[string]any{
		"schema": 1,
		"kind":   "apps",
		"apps": []map[string]any{
			{
				"slug":         "badapple",
				"name":         "Bad Apple",
				"sha256":       "2222222222222222222222222222222222222222222222222222222222222222",
				"size":         2048,
				"epapp_path":   "apps/badapple/badapple.epapp",
				"download_url": "https://github.com/test/repo/releases/download/app-packs-1/badapple.epapp",
				"icon_path":    "apps/badapple/icon.png",
				"icon_sha256":  storeutil.SHA256Bytes(appIcon),
				"data_packs": []map[string]any{
					{
						"id":           "video",
						"name":         "Video Data",
						"rel_path":     "data/video.bin",
						"sha256":       "3333333333333333333333333333333333333333333333333333333333333333",
						"size":         4096,
						"download_url": "https://github.com/test/repo/releases/download/app-packs-1/badapple-video.bin",
					},
				},
			},
		},
	}
	themeIdx := map[string]any{
		"schema": 1,
		"kind":   "themes",
		"themes": []map[string]any{
			{
				"id":           "rhine",
				"name":         "Rhine Lab",
				"pack_path":    "packs/rhine.zip",
				"pack_sha256":  "4444444444444444444444444444444444444444444444444444444444444444",
				"pack_size":    8192,
				"preview_path": "previews/rhine.png",
			},
		},
	}

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			_ = json.NewEncoder(w).Encode(opIdx)
		case "/test/repo/store-operators/previews/amiya.png":
			_, _ = w.Write(opPreview)
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(appIdx)
		case "/test/repo/store-apps/apps/badapple/icon.png":
			_, _ = w.Write(appIcon)
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(themeIdx)
		case "/test/repo/store-themes/previews/rhine.png":
			_, _ = w.Write(themePreview)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	syncer := New(Options{
		DataDir:            t.TempDir(),
		GitHubRepo:         "test/repo",
		GitHubRawBase:      srv.URL,
		HubPublicURL:       "https://hub.example.com",
		AssetNodePublicURL: "https://assets.example.com",
		HTTPClient:         srv.Client(),
	})

	if err := syncer.Sync(context.Background()); err != nil {
		t.Fatalf("storesync failed: %v", err)
	}

	// 1. Operators index
	rec := httptest.NewRecorder()
	syncer.HandleIndex(rec, httptest.NewRequest(http.MethodGet, "/api/v1/store/operators/index.json", nil))
	if rec.Code != http.StatusOK || rec.Header().Get("Access-Control-Allow-Origin") != "*" {
		t.Fatalf("operators index HTTP %d cors=%q", rec.Code, rec.Header().Get("Access-Control-Allow-Origin"))
	}
	var gotOp map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &gotOp)
	op := gotOp["operators"].([]any)[0].(map[string]any)
	wantOpURL := "https://assets.example.com/files/operators/packs/amiya.zip"
	if op["download_url"] != wantOpURL || op["pack_path"] != wantOpURL {
		t.Fatalf("unexpected rewritten operator urls: %+v", op)
	}
	if op["sha256"] != "1111111111111111111111111111111111111111111111111111111111111111" {
		t.Fatalf("sha256 not preserved")
	}
	if op["preview_url"] != "https://hub.example.com/files/store-previews/operators/previews/amiya.png" {
		t.Fatalf("unexpected preview_url: %v", op["preview_url"])
	}

	// 2. Apps index (epapp_path, download_url, data_packs[].download_url)
	rec = httptest.NewRecorder()
	syncer.HandleIndex(rec, httptest.NewRequest(http.MethodGet, "/api/v1/store/apps/index.json", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("apps index HTTP %d", rec.Code)
	}
	var gotApp map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &gotApp)
	app := gotApp["apps"].([]any)[0].(map[string]any)
	wantAppURL := "https://assets.example.com/files/apps/apps/badapple/badapple.epapp"
	if app["download_url"] != wantAppURL || app["epapp_path"] != wantAppURL {
		t.Fatalf("unexpected app urls: %+v", app)
	}
	dp := app["data_packs"].([]any)[0].(map[string]any)
	wantDPURL := "https://assets.example.com/files/apps/data-packs/badapple/video/badapple-video.bin"
	if dp["download_url"] != wantDPURL {
		t.Fatalf("unexpected data_pack download_url: %v", dp["download_url"])
	}
	if dp["sha256"] != "3333333333333333333333333333333333333333333333333333333333333333" {
		t.Fatalf("data_pack sha256 not preserved")
	}

	// 3. Themes index
	rec = httptest.NewRecorder()
	syncer.HandleIndex(rec, httptest.NewRequest(http.MethodGet, "/api/v1/store/themes/index.json", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("themes index HTTP %d", rec.Code)
	}
	var gotTheme map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &gotTheme)
	th := gotTheme["themes"].([]any)[0].(map[string]any)
	wantThemeURL := "https://assets.example.com/files/themes/packs/rhine.zip"
	if th["download_url"] != wantThemeURL || th["pack_path"] != wantThemeURL {
		t.Fatalf("unexpected theme urls: %+v", th)
	}
	if th["pack_sha256"] != "4444444444444444444444444444444444444444444444444444444444444444" {
		t.Fatalf("theme pack_sha256 not preserved")
	}

	// 4. Preview file serving
	pvRec := httptest.NewRecorder()
	syncer.HandlePreview(pvRec, httptest.NewRequest(http.MethodGet, "/files/store-previews/operators/previews/amiya.png", nil))
	if pvRec.Code != http.StatusOK || pvRec.Body.String() != string(opPreview) {
		t.Fatalf("preview serving failed: HTTP %d body=%q", pvRec.Code, pvRec.Body.String())
	}
	if pvRec.Header().Get("Access-Control-Allow-Origin") != "*" {
		t.Fatalf("preview missing CORS header")
	}
}

func TestStoreSyncTwoPhasePublishesAllIndexesBeforeSlowPreviews(t *testing.T) {
	previewStarted := make(chan struct{}, 1)
	releasePreview := make(chan struct{})
	var previewOnce sync.Once

	opPreview := []byte("SLOW-OPERATOR-PREVIEW")
	appIcon := []byte("APP-ICON")
	themePreview := []byte("THEME-PREVIEW")

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"operators": []map[string]any{
					{"id": "amiya", "pack_path": "packs/amiya.zip", "preview_path": "previews/amiya.png"},
				},
			})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"apps": []map[string]any{
					{"slug": "clock", "epapp_path": "apps/clock/clock.epapp", "icon_path": "apps/clock/icon.png"},
				},
			})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"themes": []map[string]any{
					{"id": "rhine", "pack_path": "packs/rhine.zip", "preview_path": "previews/rhine.png"},
				},
			})
		case "/test/repo/store-operators/previews/amiya.png":
			previewOnce.Do(func() { close(previewStarted) })
			<-releasePreview
			_, _ = w.Write(opPreview)
		case "/test/repo/store-apps/apps/clock/icon.png":
			_, _ = w.Write(appIcon)
		case "/test/repo/store-themes/previews/rhine.png":
			_, _ = w.Write(themePreview)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	syncer := New(Options{
		DataDir:            t.TempDir(),
		GitHubRepo:         "test/repo",
		GitHubRawBase:      srv.URL,
		HubPublicURL:       "https://hub.example.com",
		AssetNodePublicURL: "https://assets.example.com",
		HTTPClient:         srv.Client(),
	})

	done := make(chan error, 1)
	go func() {
		done <- syncer.Sync(context.Background())
	}()

	select {
	case <-previewStarted:
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for preview download phase")
	}

	// While operator preview is blocked, all 3 store indexes must already be 200 OK and visible in Status().
	for _, kind := range []string{storeutil.StoreOperators, storeutil.StoreApps, storeutil.StoreThemes} {
		rec := httptest.NewRecorder()
		syncer.HandleIndex(rec, httptest.NewRequest(http.MethodGet, "/api/v1/store/"+kind+"/index.json", nil))
		if rec.Code != http.StatusOK {
			close(releasePreview)
			t.Fatalf("expected %s index to be 200 OK before previews finish, got %d", kind, rec.Code)
		}
	}
	stMid := syncer.Status()
	if len(stMid.Stores) != 3 {
		close(releasePreview)
		t.Fatalf("expected all 3 stores populated in Status() during preview phase, got %+v", stMid.Stores)
	}

	close(releasePreview)
	if err := <-done; err != nil {
		t.Fatalf("Sync failed: %v", err)
	}
	stDone := syncer.Status()
	if stDone.Stores[storeutil.StoreOperators].Previews != 1 ||
		stDone.Stores[storeutil.StoreApps].Previews != 1 ||
		stDone.Stores[storeutil.StoreThemes].Previews != 1 {
		t.Fatalf("expected all 3 previews cached after Sync, got %+v", stDone.Stores)
	}
}
