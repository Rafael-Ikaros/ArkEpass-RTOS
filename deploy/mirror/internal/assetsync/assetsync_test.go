package assetsync

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func TestAssetNodeIncrementalSyncPruneAnd302Fallback(t *testing.T) {
	opV1 := []byte("OPERATOR-AMIYA-PACK-V1")
	opV2 := []byte("OPERATOR-AMIYA-PACK-V2-UPDATED")
	appBytes := []byte("APP-BADAPPLE-EPAPP-BIN")
	themeBytes := []byte("THEME-RHINE-ZIP-CONTENT")

	var useV2 atomic.Bool
	var opDownloads atomic.Int32
	var appDownloads atomic.Int32
	var themeDownloads atomic.Int32

	var srvURL string
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			cur := opV1
			if useV2.Load() {
				cur = opV2
			}
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"operators": []map[string]any{
					{
						"id":           "amiya",
						"pack_path":    "packs/amiya.zip",
						"download_url": srvURL + "/upstream/amiya.zip",
						"sha256":       storeutil.SHA256Bytes(cur),
						"size":         len(cur),
					},
				},
			})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"apps": []map[string]any{
					{
						"slug":         "badapple",
						"epapp_path":   "apps/badapple/badapple.epapp",
						"download_url": srvURL + "/upstream/badapple.epapp",
						"sha256":       storeutil.SHA256Bytes(appBytes),
						"size":         len(appBytes),
					},
				},
			})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"themes": []map[string]any{
					{
						"id":           "rhine",
						"pack_path":    "packs/rhine.zip",
						"download_url": srvURL + "/upstream/rhine.zip",
						"pack_sha256":  storeutil.SHA256Bytes(themeBytes),
						"pack_size":    len(themeBytes),
					},
				},
			})
		case "/upstream/amiya.zip":
			opDownloads.Add(1)
			if useV2.Load() {
				_, _ = w.Write(opV2)
			} else {
				_, _ = w.Write(opV1)
			}
		case "/upstream/badapple.epapp":
			appDownloads.Add(1)
			_, _ = w.Write(appBytes)
		case "/upstream/rhine.zip":
			themeDownloads.Add(1)
			_, _ = w.Write(themeBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	srvURL = srv.URL

	dataDir := t.TempDir()
	// Pre-create an orphan file under operators/ to ensure it gets pruned.
	orphanPath := filepath.Join(dataDir, "files", "operators", "packs", "removed-old.zip")
	if err := os.MkdirAll(filepath.Dir(orphanPath), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(orphanPath, []byte("orphan"), 0o644); err != nil {
		t.Fatal(err)
	}

	internalToken := "internal-secret-999"
	node := New(context.Background(), Options{
		DataDir:           dataDir,
		GitHubRepo:        "test/repo",
		GitHubRawBase:     srv.URL,
		InternalSyncToken: internalToken,
		SyncConcurrency:   4,
		HTTPClient:        srv.Client(),
	})

	// Round 1: downloads all 3 files and prunes 1 orphan.
	rep1, err := node.Sync(context.Background())
	if err != nil {
		t.Fatalf("round 1 sync failed: %v", err)
	}
	if rep1.Downloaded != 3 || rep1.Skipped != 0 || rep1.Pruned != 1 {
		t.Fatalf("unexpected round 1 report: %+v", rep1)
	}
	if _, err := os.Stat(orphanPath); !os.IsNotExist(err) {
		t.Fatalf("expected orphan file to be pruned")
	}

	// Round 2 (no changes): skips all 3 files without re-downloading.
	rep2, err := node.Sync(context.Background())
	if err != nil {
		t.Fatalf("round 2 sync failed: %v", err)
	}
	if rep2.Downloaded != 0 || rep2.Skipped != 3 || rep2.Pruned != 0 {
		t.Fatalf("unexpected round 2 report: %+v", rep2)
	}
	if opDownloads.Load() != 1 || appDownloads.Load() != 1 || themeDownloads.Load() != 1 {
		t.Fatalf("expected 1 download each after round 2, got op=%d app=%d theme=%d",
			opDownloads.Load(), appDownloads.Load(), themeDownloads.Load())
	}

	// Round 3 (operator pack changed): only re-downloads operator pack, skips app & theme.
	useV2.Store(true)
	rep3, err := node.Sync(context.Background())
	if err != nil {
		t.Fatalf("round 3 sync failed: %v", err)
	}
	if rep3.Downloaded != 1 || rep3.Skipped != 2 {
		t.Fatalf("unexpected round 3 report: %+v", rep3)
	}
	if opDownloads.Load() != 2 || appDownloads.Load() != 1 || themeDownloads.Load() != 1 {
		t.Fatalf("expected only operator re-downloaded, got op=%d app=%d theme=%d",
			opDownloads.Load(), appDownloads.Load(), themeDownloads.Load())
	}

	// Serve synced file with Range + immutable Cache-Control + CORS.
	mux := http.NewServeMux()
	node.Register(mux)

	getReq := httptest.NewRequest(http.MethodGet, "/files/operators/packs/amiya.zip", nil)
	getReq.Header.Set("Range", "bytes=0-7")
	getRec := httptest.NewRecorder()
	mux.ServeHTTP(getRec, getReq)
	if getRec.Code != http.StatusPartialContent || getRec.Body.String() != "OPERATOR" {
		t.Fatalf("unexpected ranged file response: HTTP %d body=%q", getRec.Code, getRec.Body.String())
	}
	if getRec.Header().Get("Cache-Control") != "public, max-age=31536000, immutable" {
		t.Fatalf("unexpected Cache-Control: %q", getRec.Header().Get("Cache-Control"))
	}
	if getRec.Header().Get("Access-Control-Allow-Origin") != "*" {
		t.Fatalf("missing CORS header")
	}

	// Unsynced valid catalog file returns 302 Found redirect to upstream (zero 404).
	if err := node.SetCatalogEntry(storeutil.StoreThemes, "packs/pending-theme.zip", "https://github.com/test/repo/releases/download/t/pending.zip"); err != nil {
		t.Fatal(err)
	}
	fbRec := httptest.NewRecorder()
	mux.ServeHTTP(fbRec, httptest.NewRequest(http.MethodGet, "/files/themes/packs/pending-theme.zip", nil))
	if fbRec.Code != http.StatusFound {
		t.Fatalf("expected 302 Found fallback for unsynced valid file, got %d", fbRec.Code)
	}
	if loc := fbRec.Header().Get("Location"); loc != "https://github.com/test/repo/releases/download/t/pending.zip" {
		t.Fatalf("unexpected 302 Location: %q", loc)
	}

	// Unknown file returns 404.
	missRec := httptest.NewRecorder()
	mux.ServeHTTP(missRec, httptest.NewRequest(http.MethodGet, "/files/themes/packs/does-not-exist.zip", nil))
	if missRec.Code != http.StatusNotFound {
		t.Fatalf("expected 404 for unknown file, got %d", missRec.Code)
	}

	// /internal/sync & /internal/status require valid Bearer token.
	unauthSync := httptest.NewRecorder()
	mux.ServeHTTP(unauthSync, httptest.NewRequest(http.MethodPost, "/internal/sync", nil))
	if unauthSync.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauth /internal/sync, got %d", unauthSync.Code)
	}

	statusReq := httptest.NewRequest(http.MethodGet, "/internal/status", nil)
	statusReq.Header.Set("Authorization", "Bearer "+internalToken)
	statusRec := httptest.NewRecorder()
	mux.ServeHTTP(statusRec, statusReq)
	if statusRec.Code != http.StatusOK {
		t.Fatalf("expected 200 for authorized /internal/status, got %d", statusRec.Code)
	}
	var st Status
	if err := json.Unmarshal(statusRec.Body.Bytes(), &st); err != nil {
		t.Fatalf("decode status: %v", err)
	}
	if st.FileCount != 3 || st.TotalBytes != int64(len(opV2)+len(appBytes)+len(themeBytes)) {
		t.Fatalf("unexpected status metrics: %+v", st)
	}
}

func TestAssetNodeColdStart302FallbackAndLiveProgress(t *testing.T) {
	op1Bytes := []byte("OP1-PACK-FAST")
	op2Bytes := []byte("OP2-PACK-SLOW")

	op2Started := make(chan struct{})
	releaseOp2 := make(chan struct{})
	var op2Once sync.Once

	var srvURL string
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"operators": []map[string]any{
					{
						"id":           "op1",
						"pack_path":    "packs/op1.zip",
						"download_url": srvURL + "/upstream/op1.zip",
						"sha256":       storeutil.SHA256Bytes(op1Bytes),
						"size":         len(op1Bytes),
					},
					{
						"id":           "op2",
						"pack_path":    "packs/op2.zip",
						"download_url": srvURL + "/upstream/op2.zip",
						"sha256":       storeutil.SHA256Bytes(op2Bytes),
						"size":         len(op2Bytes),
					},
				},
			})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "apps": []any{}})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "themes": []any{}})
		case "/upstream/op1.zip":
			_, _ = w.Write(op1Bytes)
		case "/upstream/op2.zip":
			op2Once.Do(func() { close(op2Started) })
			<-releaseOp2
			_, _ = w.Write(op2Bytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	srvURL = srv.URL

	node := New(context.Background(), Options{
		DataDir:              t.TempDir(),
		GitHubRepo:           "test/repo",
		GitHubRawBase:        "https://raw.githubusercontent.com",
		UpstreamMirrorPrefix: "https://ghfast.top/",
		InternalSyncToken:    "tok",
		SyncConcurrency:      1,
		HTTPClient:           srv.Client(),
	})
	mux := http.NewServeMux()
	node.Register(mux)

	// 1. Cold start (len(catalog) == 0): valid whitelisted store + CleanRelPath redirects 302 to mirrored raw URL.
	coldRec := httptest.NewRecorder()
	mux.ServeHTTP(coldRec, httptest.NewRequest(http.MethodGet, "/files/operators/packs/lappland.zip", nil))
	if coldRec.Code != http.StatusFound {
		t.Fatalf("expected 302 during cold start before catalog loads, got %d", coldRec.Code)
	}
	wantColdLoc := "https://ghfast.top/https://raw.githubusercontent.com/test/repo/store-operators/packs/lappland.zip"
	if loc := coldRec.Header().Get("Location"); loc != wantColdLoc {
		t.Fatalf("unexpected cold-start 302 Location: got %q want %q", loc, wantColdLoc)
	}
	// Invalid storeKind still returns 404 even during cold start.
	badRec := httptest.NewRecorder()
	mux.ServeHTTP(badRec, httptest.NewRequest(http.MethodGet, "/files/invalid/packs/lappland.zip", nil))
	if badRec.Code != http.StatusNotFound {
		t.Fatalf("expected 404 for unknown storeKind during cold start, got %d", badRec.Code)
	}

	// 2. Live progress & catalog-based 302 while sync is actively running.
	node.opts.GitHubRawBase = srv.URL
	node.opts.UpstreamMirrorPrefix = ""
	node.TriggerAsync()

	select {
	case <-op2Started:
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for op2 download to start")
	}

	// Give op1 download counter update a brief moment if needed, then verify live status.
	stMid := node.Status()
	if !stMid.Running {
		close(releaseOp2)
		t.Fatalf("expected Running=true while op2 download is in flight")
	}
	if stMid.LastReport.Indexed != 2 || stMid.LastReport.Downloaded < 1 || stMid.FileCount < 1 {
		close(releaseOp2)
		t.Fatalf("expected live progress indexed=2 downloaded>=1 file_count>=1, got %+v", stMid)
	}

	// Unsynced op2 must return 302 to its catalog upstream URL; unknown file must return 404 (catalog non-empty).
	op2Rec := httptest.NewRecorder()
	mux.ServeHTTP(op2Rec, httptest.NewRequest(http.MethodGet, "/files/operators/packs/op2.zip", nil))
	if op2Rec.Code != http.StatusFound || op2Rec.Header().Get("Location") != srvURL+"/upstream/op2.zip" {
		close(releaseOp2)
		t.Fatalf("expected 302 for unsynced indexed op2, got HTTP %d loc=%q", op2Rec.Code, op2Rec.Header().Get("Location"))
	}
	unknownRec := httptest.NewRecorder()
	mux.ServeHTTP(unknownRec, httptest.NewRequest(http.MethodGet, "/files/operators/packs/nonexistent.zip", nil))
	if unknownRec.Code != http.StatusNotFound {
		close(releaseOp2)
		t.Fatalf("expected 404 for unknown file once catalog is populated, got %d", unknownRec.Code)
	}

	close(releaseOp2)
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		if !node.Status().Running {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	stDone := node.Status()
	if stDone.Running || stDone.FileCount != 2 || stDone.LastReport.Downloaded != 2 {
		t.Fatalf("unexpected final status after sync: %+v", stDone)
	}
}

func TestAssetNodeReleaseOffloadSyncServeFallbackAndPrune(t *testing.T) {
	studioV152 := []byte("STUDIO-SETUP-V152-PAYLOAD")
	hugeZipV152 := bytes.Repeat([]byte("Z"), 128) // >= 64 byte test threshold
	smallEpuV152 := []byte("SMALL-EPU")
	studioV151 := []byte("STUDIO-PORTABLE-V151-PAYLOAD")
	studioV150 := []byte("STUDIO-OLD-V150-SHOULD-NOT-SYNC")

	sumsV152 := fmt.Sprintf(
		"%s  ArkEPass-Studio-Win64-v1.5.2-Setup.exe\n%s  ArkEPass-Huge-v1.5.2.zip\n%s  epass-universal.epu\n",
		storeutil.SHA256Bytes(studioV152), storeutil.SHA256Bytes(hugeZipV152), storeutil.SHA256Bytes(smallEpuV152),
	)
	sumsV151 := fmt.Sprintf("%s  ArkEPass-Studio-Win64-v1.5.1-Portable.zip\n", storeutil.SHA256Bytes(studioV151))

	var dlCount atomic.Int32
	var transcodeCalls atomic.Int32
	var srvURL string
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "operators": []any{}})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "apps": []any{}})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "themes": []any{}})
		case "/repos/test/repo/releases":
			rels := []map[string]any{
				{"tag_name": "v1.6.0-draft", "draft": true, "prerelease": false},
				{"tag_name": "v1.6.0-rc1", "draft": false, "prerelease": true},
				{"tag_name": "operator-packs-community", "draft": false, "prerelease": false},
				{"tag_name": "app-packs-lilith", "draft": false, "prerelease": false},
				{"tag_name": "theme-packs-extra", "draft": false, "prerelease": false},
				{
					"tag_name": "v1.5.2",
					"assets": []map[string]any{
						{"name": "SHA256SUMS", "size": len(sumsV152), "browser_download_url": srvURL + "/dl/v1.5.2/SHA256SUMS"},
						{"name": "ArkEPass-Studio-Win64-v1.5.2-Setup.exe", "size": len(studioV152), "browser_download_url": srvURL + "/dl/v1.5.2/ArkEPass-Studio-Win64-v1.5.2-Setup.exe"},
						{"name": "ArkEPass-Huge-v1.5.2.zip", "size": len(hugeZipV152), "browser_download_url": srvURL + "/dl/v1.5.2/ArkEPass-Huge-v1.5.2.zip"},
						{"name": "epass-universal.epu", "size": len(smallEpuV152), "browser_download_url": srvURL + "/dl/v1.5.2/epass-universal.epu"},
					},
				},
				{
					"tag_name": "v1.5.1",
					"assets": []map[string]any{
						{"name": "SHA256SUMS", "size": len(sumsV151), "browser_download_url": srvURL + "/dl/v1.5.1/SHA256SUMS"},
						{"name": "ArkEPass-Studio-Win64-v1.5.1-Portable.zip", "size": len(studioV151), "browser_download_url": srvURL + "/dl/v1.5.1/ArkEPass-Studio-Win64-v1.5.1-Portable.zip"},
					},
				},
				{
					"tag_name": "v1.5.0",
					"assets": []map[string]any{
						{"name": "ArkEPass-Studio-Win64-v1.5.0-Setup.exe", "size": len(studioV150), "browser_download_url": srvURL + "/dl/v1.5.0/ArkEPass-Studio-Win64-v1.5.0-Setup.exe"},
					},
				},
			}
			_ = json.NewEncoder(w).Encode(rels)
		case "/dl/v1.5.2/SHA256SUMS":
			_, _ = w.Write([]byte(sumsV152))
		case "/dl/v1.5.1/SHA256SUMS":
			_, _ = w.Write([]byte(sumsV151))
		case "/dl/v1.5.2/ArkEPass-Studio-Win64-v1.5.2-Setup.exe":
			dlCount.Add(1)
			_, _ = w.Write(studioV152)
		case "/dl/v1.5.2/ArkEPass-Huge-v1.5.2.zip":
			dlCount.Add(1)
			_, _ = w.Write(hugeZipV152)
		case "/dl/v1.5.1/ArkEPass-Studio-Win64-v1.5.1-Portable.zip":
			dlCount.Add(1)
			_, _ = w.Write(studioV151)
		case "/dl/v1.5.2/epass-universal.epu", "/dl/v1.5.0/ArkEPass-Studio-Win64-v1.5.0-Setup.exe":
			t.Errorf("Server B should not download small or out-of-window asset %s", r.URL.Path)
			http.Error(w, "unexpected download", http.StatusInternalServerError)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	srvURL = srv.URL

	dataDir := t.TempDir()
	// Pre-create an expired release asset under files/releases/v1.4.9/ to verify pruning.
	expiredFile := filepath.Join(dataDir, "files", "releases", "v1.4.9", "ArkEPass-Studio-Win64-v1.4.9-Setup.exe")
	if err := os.MkdirAll(filepath.Dir(expiredFile), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(expiredFile, []byte("EXPIRED-STUDIO"), 0o644); err != nil {
		t.Fatal(err)
	}

	node := New(context.Background(), Options{
		DataDir:                  dataDir,
		GitHubRepo:               "test/repo",
		GitHubAPIBase:            srv.URL,
		GitHubRawBase:            srv.URL,
		RetainReleaseVersions:    2,
		LargeAssetThresholdBytes: 64,
		AutoTranscodeHEVC:        true,
		TranscodeZipFn: func(ctx context.Context, zipPath string) (bool, int64, string, []string, error) {
			transcodeCalls.Add(1)
			return false, 0, "", nil, nil
		},
		SyncConcurrency: 2,
		HTTPClient:      srv.Client(),
	})

	rep1, err := node.Sync(context.Background())
	if err != nil {
		t.Fatalf("release sync round 1 failed: %v", err)
	}
	if rep1.Indexed != 3 || rep1.Downloaded != 3 || rep1.Pruned != 1 {
		t.Fatalf("unexpected round 1 report: %+v", rep1)
	}
	if transcodeCalls.Load() != 0 {
		t.Fatalf("releases assets must NEVER be transcoded, got %d calls", transcodeCalls.Load())
	}
	if _, err := os.Stat(expiredFile); !os.IsNotExist(err) {
		t.Fatalf("expected expired v1.4.9 release file to be pruned")
	}
	if _, err := os.Stat(filepath.Dir(expiredFile)); !os.IsNotExist(err) {
		t.Fatalf("expected empty expired v1.4.9 directory to be cleaned up")
	}

	// Round 2 must be completely idempotent (3 skipped, 0 downloaded).
	rep2, err := node.Sync(context.Background())
	if err != nil {
		t.Fatalf("release sync round 2 failed: %v", err)
	}
	if rep2.Downloaded != 0 || rep2.Skipped != 3 || dlCount.Load() != 3 {
		t.Fatalf("expected idempotent round 2, got rep=%+v dlCount=%d", rep2, dlCount.Load())
	}

	mux := http.NewServeMux()
	node.Register(mux)

	// Synced large release asset served 200 OK with Range, CORS, and immutable Cache-Control.
	getRec := httptest.NewRecorder()
	mux.ServeHTTP(getRec, httptest.NewRequest(http.MethodGet, "/files/releases/v1.5.2/ArkEPass-Studio-Win64-v1.5.2-Setup.exe", nil))
	if getRec.Code != http.StatusOK || getRec.Body.String() != string(studioV152) {
		t.Fatalf("expected 200 OK for synced release asset, got HTTP %d body=%q", getRec.Code, getRec.Body.String())
	}
	if getRec.Header().Get("Accept-Ranges") != "bytes" ||
		getRec.Header().Get("Access-Control-Allow-Origin") != "*" ||
		getRec.Header().Get("Cache-Control") != "public, max-age=31536000, immutable" {
		t.Fatalf("unexpected headers on /files/releases response: %+v", getRec.Header())
	}

	// Unsynced indexed release asset falls back 302 Found to upstream GitHub URL.
	wantUpstream := "https://github.com/test/repo/releases/download/v1.5.3/ArkEPass-Studio-Win64-v1.5.3-Setup.exe"
	if err := node.SetCatalogEntry(storeutil.StoreReleases, "v1.5.3/ArkEPass-Studio-Win64-v1.5.3-Setup.exe", wantUpstream); err != nil {
		t.Fatal(err)
	}
	fbRec := httptest.NewRecorder()
	mux.ServeHTTP(fbRec, httptest.NewRequest(http.MethodGet, "/files/releases/v1.5.3/ArkEPass-Studio-Win64-v1.5.3-Setup.exe", nil))
	if fbRec.Code != http.StatusFound || fbRec.Header().Get("Location") != wantUpstream {
		t.Fatalf("expected 302 upstream fallback for unsynced release asset, got HTTP %d loc=%q", fbRec.Code, fbRec.Header().Get("Location"))
	}
}
