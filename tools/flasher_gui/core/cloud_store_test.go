package core

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func sha256HexBytes(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

func makeZipBytes(t *testing.T, files map[string][]byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for name, content := range files {
		w, err := zw.Create(name)
		if err != nil {
			t.Fatalf("zip create %s: %v", name, err)
		}
		if _, err := w.Write(content); err != nil {
			t.Fatalf("zip write %s: %v", name, err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatalf("zip close: %v", err)
	}
	return buf.Bytes()
}

func TestResolveStoreAssetURLWithMirror(t *testing.T) {
	u1 := ResolveStoreAssetURL("Owner/Repo", "store-apps", "apps/demo/app.epapp", "", "https://ghfast.top/", "")
	want1 := "https://ghfast.top/https://raw.githubusercontent.com/Owner/Repo/store-apps/apps/demo/app.epapp"
	if u1 != want1 {
		t.Fatalf("got %q, want %q", u1, want1)
	}

	u2 := ResolveStoreAssetURL("Owner/Repo", "store-operators", "operators/op1/pack.zip",
		"https://github.com/Owner/Repo/releases/download/operator-packs/op1.zip", "https://gh-proxy.com", "")
	want2 := "https://gh-proxy.com/https://github.com/Owner/Repo/releases/download/operator-packs/op1.zip"
	if u2 != want2 {
		t.Fatalf("got %q, want %q", u2, want2)
	}
}

func TestInspectAndExtractOperatorPackZip(t *testing.T) {
	tmp := t.TempDir()

	// 1. Single top-level folder should be stripped cleanly and epconfig.json must be strictly LAST
	z1 := filepath.Join(tmp, "wrapped.zip")
	data1 := makeZipBytes(t, map[string][]byte{
		"lappland/epconfig.json": []byte(`{"uuid":"lappland","name":"Lappland"}`),
		"lappland/icon.png":      []byte("PNG"),
		"lappland/intro.mp4":     []byte("INTRO_MP4"),
		"lappland/loop.mp4":      []byte("FAKE_MP4_DATA"),
		"__MACOSX/._loop.mp4":    []byte("noise"),
	})
	if err := os.WriteFile(z1, data1, 0644); err != nil {
		t.Fatal(err)
	}
	entries, err := ExtractOperatorPackFiles(z1)
	if err != nil {
		t.Fatalf("ExtractOperatorPackFiles(wrapped) failed: %v", err)
	}
	if len(entries) != 4 {
		t.Fatalf("expected 4 entries, got %d", len(entries))
	}
	if entries[0].RelPath != "icon.png" || entries[1].RelPath != "intro.mp4" || entries[2].RelPath != "loop.mp4" || entries[3].RelPath != "epconfig.json" {
		t.Fatalf("expected media first and epconfig.json strictly last, got: %q, %q, %q, %q",
			entries[0].RelPath, entries[1].RelPath, entries[2].RelPath, entries[3].RelPath)
	}

	// 2. Reject missing epconfig.json
	z2 := filepath.Join(tmp, "no_cfg.zip")
	data2 := makeZipBytes(t, map[string][]byte{
		"loop.mp4": []byte("FAKE_MP4"),
	})
	_ = os.WriteFile(z2, data2, 0644)
	if _, err := InspectOperatorPackZip(z2); err == nil {
		t.Fatal("expected error when epconfig.json is missing")
	}

	// 3. Reject zip-slip traversal
	z3 := filepath.Join(tmp, "evil.zip")
	data3 := makeZipBytes(t, map[string][]byte{
		"epconfig.json": []byte(`{}`),
		"../escape.bin": []byte("boom"),
	})
	_ = os.WriteFile(z3, data3, 0644)
	if _, err := InspectOperatorPackZip(z3); err == nil {
		t.Fatal("expected error on zip-slip path traversal")
	}
}

func TestCloudStoreFetchAndDownloadEndToEnd(t *testing.T) {
	epappBin := []byte("EPAPP_BINARY_CONTENT_TEST_999")
	iconPNG := []byte("\x89PNG\r\n\x1a\nICON")
	manJSON := []byte(`{"slug":"demo_clock","name":"桌面时钟","version":"1.3.0","author":"Alice","desc":"翻页时钟"}`)

	opZip := makeZipBytes(t, map[string][]byte{
		"epconfig.json": []byte(`{"name":"Amiya"}`),
		"video.mp4":     []byte("MP4STREAM"),
	})
	opPreview := []byte("\x89PNG\r\n\x1a\nPREVIEW")

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/Owner/Repo/store-apps/index.json":
			idx := CloudAppIndex{
				Schema: 1,
				Kind:   "apps",
				Branch: "store-apps",
				Repo:   "Owner/Repo",
				Total:  1,
				Apps: []CloudAppItem{
					{
						Slug:           "demo_clock",
						Name:           "桌面时钟",
						Version:        "1.3.0",
						Author:         "Alice",
						Size:           len(epappBin),
						SHA256:         sha256HexBytes(epappBin),
						ManifestPath:   "apps/demo_clock/manifest.json",
						ManifestSHA256: sha256HexBytes(manJSON),
						IconPath:       "apps/demo_clock/icon.png",
						IconSHA256:     sha256HexBytes(iconPNG),
						EpappPath:      "apps/demo_clock/app.epapp",
					},
				},
			}
			_ = json.NewEncoder(w).Encode(idx)
		case "/Owner/Repo/store-apps/apps/demo_clock/app.epapp":
			_, _ = w.Write(epappBin)
		case "/Owner/Repo/store-apps/apps/demo_clock/manifest.json":
			_, _ = w.Write(manJSON)
		case "/Owner/Repo/store-apps/apps/demo_clock/icon.png":
			_, _ = w.Write(iconPNG)
		case "/Owner/Repo/store-operators/index.json":
			idx := CloudOperatorIndex{
				Schema: 1,
				Kind:   "operators",
				Branch: "store-operators",
				Repo:   "Owner/Repo",
				Total:  1,
				Operators: []CloudOperatorItem{
					{
						ID:            "amiya_01",
						Name:          "阿米娅",
						Faction:       "罗德岛",
						Version:       "1.0.0",
						Size:          int64(len(opZip)),
						SHA256:        sha256HexBytes(opZip),
						PackPath:      "operators/amiya_01/pack.zip",
						PreviewPath:   "operators/amiya_01/preview.png",
						PreviewSHA256: sha256HexBytes(opPreview),
					},
				},
			}
			_ = json.NewEncoder(w).Encode(idx)
		case "/Owner/Repo/store-operators/operators/amiya_01/pack.zip":
			_, _ = w.Write(opZip)
		case "/Owner/Repo/store-operators/operators/amiya_01/preview.png":
			_, _ = w.Write(opPreview)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	cfg := UpdaterConfig{
		Repo:            "Owner/Repo",
		AppsBranch:      "store-apps",
		OperatorsBranch: "store-operators",
	}

	// 1. Fetch store-apps index & download app
	appIdx, found, err := FetchCloudAppIndex(srv.Client(), cfg, srv.URL)
	if err != nil || !found || appIdx.Total != 1 {
		t.Fatalf("FetchCloudAppIndex failed: found=%v err=%v idx=%+v", found, err, appIdx)
	}
	appsCache := filepath.Join(t.TempDir(), "apps")
	dir, err := DownloadCloudAppToCache(srv.Client(), cfg, appIdx.Apps[0], appsCache, srv.URL, nil)
	if err != nil {
		t.Fatalf("DownloadCloudAppToCache failed: %v", err)
	}
	gotBin, err := os.ReadFile(filepath.Join(dir, "app.epapp"))
	if err != nil || !bytes.Equal(gotBin, epappBin) {
		t.Fatalf("cached app.epapp mismatch: err=%v", err)
	}

	// 2. Fetch store-operators index & download operator pack
	opIdx, found, err := FetchCloudOperatorIndex(srv.Client(), cfg, srv.URL)
	if err != nil || !found || opIdx.Total != 1 {
		t.Fatalf("FetchCloudOperatorIndex failed: found=%v err=%v idx=%+v", found, err, opIdx)
	}
	opsCache := filepath.Join(t.TempDir(), "ops")
	zipDst, err := DownloadCloudOperatorToCache(srv.Client(), cfg, opIdx.Operators[0], opsCache, srv.URL, nil)
	if err != nil {
		t.Fatalf("DownloadCloudOperatorToCache failed: %v", err)
	}
	if !strings.HasSuffix(zipDst, "pack.zip") {
		t.Fatalf("unexpected zip path: %s", zipDst)
	}

	// 3. Verify 404 branch-not-created returns found=false, err=nil
	missingCfg := cfg
	missingCfg.OperatorsBranch = "nonexistent-branch"
	_, found404, err404 := FetchCloudOperatorIndex(srv.Client(), missingCfg, srv.URL)
	if err404 != nil || found404 {
		t.Fatalf("expected graceful 404 (found=false, err=nil), got found=%v err=%v", found404, err404)
	}

	// 4. Verify SHA-256 mismatch is rejected
	badItem := appIdx.Apps[0]
	badItem.SHA256 = strings.Repeat("0", 64)
	if _, err := DownloadCloudAppToCache(srv.Client(), cfg, badItem, appsCache, srv.URL, nil); err == nil {
		t.Fatal("expected SHA-256 mismatch error")
	}
}

func TestCloudAppDataPackDownloadVerifyAndSelection(t *testing.T) {
	basePackBin := []byte("LPK1_BASE_PACK_BINARY_PAYLOAD_12345")
	optPackBin := []byte("LPK1_OUTFIT_01_BINARY_PAYLOAD_67890")
	baseSha := sha256HexBytes(basePackBin)
	optSha := sha256HexBytes(optPackBin)

	// 1. Verify mirror URL resolution for Release download URLs
	mirrored := ResolveStoreAssetURL(
		"Owner/Repo",
		"store-apps",
		"",
		"https://github.com/Owner/Repo/releases/download/app-packs-lilith/lilith_base.lpack",
		"https://ghfast.top/",
		"",
	)
	wantMirrored := "https://ghfast.top/https://github.com/Owner/Repo/releases/download/app-packs-lilith/lilith_base.lpack"
	if mirrored != wantMirrored {
		t.Fatalf("mirror URL got %q, want %q", mirrored, wantMirrored)
	}

	// 2. Verify CachedAppDataPackPath rejects traversal & absolute paths
	cacheRoot := filepath.Join(t.TempDir(), "apps_cache")
	if p := CachedAppDataPackPath(cacheRoot, "lilith_pet", "../escape.lpack"); p != "" {
		t.Fatalf("expected empty path on traversal, got %q", p)
	}
	if p := CachedAppDataPackPath(cacheRoot, "lilith_pet", "/abs/file.lpack"); p != "" {
		t.Fatalf("expected empty path on absolute rel_path, got %q", p)
	}
	if p := CachedAppDataPackPath(cacheRoot, "lilith_pet", "outfits/01_blackcat_sun.lpack"); !strings.HasSuffix(filepath.ToSlash(p), "/lilith_pet/data_packs/outfits/01_blackcat_sun.lpack") {
		t.Fatalf("unexpected cached pack path: %q", p)
	}

	// 3. Spin up test HTTP server serving index with data_packs + release pack files
	var srv *httptest.Server
	srv = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/Owner/Repo/store-apps/index.json":
			idx := CloudAppIndex{
				Schema: 1,
				Kind:   "apps",
				Branch: "store-apps",
				Repo:   "Owner/Repo",
				Total:  1,
				Apps: []CloudAppItem{
					{
						Slug:        "lilith_pet",
						Name:        "莉莉丝桌宠",
						Version:     "1.4.0",
						Size:        1024,
						StorageHint: "默认含基础核心包；13套主题服装推荐存 SD 卡",
						DataPacks: []CloudAppDataPack{
							{
								ID:                 "base",
								Name:               "基础核心包（必装）",
								RelPath:            "lilith_base.lpack",
								Required:           true,
								DefaultSelected:    true,
								RecommendedStorage: "auto",
								Size:               int64(len(basePackBin)),
								SHA256:             baseSha,
								DownloadURL:        srv.URL + "/releases/lilith_base.lpack",
							},
							{
								ID:                 "outfit_01",
								Name:               "黑猫墨镜（选装）",
								RelPath:            "outfits/01_blackcat_sun.lpack",
								Required:           false,
								DefaultSelected:    false,
								RecommendedStorage: "sd",
								Size:               int64(len(optPackBin)),
								SHA256:             optSha,
								DownloadURL:        srv.URL + "/releases/01_blackcat_sun.lpack",
							},
						},
					},
				},
			}
			_ = json.NewEncoder(w).Encode(idx)
		case "/releases/lilith_base.lpack":
			_, _ = w.Write(basePackBin)
		case "/releases/01_blackcat_sun.lpack":
			_, _ = w.Write(optPackBin)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	cfg := UpdaterConfig{Repo: "Owner/Repo", AppsBranch: "store-apps"}
	idx, found, err := FetchCloudAppIndex(srv.Client(), cfg, srv.URL)
	if err != nil || !found || len(idx.Apps) != 1 || len(idx.Apps[0].DataPacks) != 2 {
		t.Fatalf("FetchCloudAppIndex data_packs parse failed: found=%v err=%v idx=%+v", found, err, idx)
	}
	if idx.Apps[0].StorageHint == "" {
		t.Fatal("expected non-empty StorageHint")
	}

	// 4. Download & verify SHA-256 for required & optional pack
	gotBasePath, err := DownloadCloudAppDataPack(srv.Client(), cfg, "lilith_pet", idx.Apps[0].DataPacks[0], cacheRoot, srv.URL, nil)
	if err != nil {
		t.Fatalf("DownloadCloudAppDataPack(base) failed: %v", err)
	}
	gotBytes, err := os.ReadFile(gotBasePath)
	if err != nil || !bytes.Equal(gotBytes, basePackBin) {
		t.Fatalf("downloaded base pack mismatch: err=%v", err)
	}

	// Reject bad SHA-256
	badPack := idx.Apps[0].DataPacks[1]
	badPack.SHA256 = strings.Repeat("f", 64)
	if _, err := DownloadCloudAppDataPack(srv.Client(), cfg, "lilith_pet", badPack, cacheRoot, srv.URL, nil); err == nil {
		t.Fatal("expected SHA-256 mismatch error for data pack")
	}

	// 5. Verify AppStoreService default selection & required pack cannot be unchecked
	svc := NewAppStoreService()
	svc.SetCloudAppDownloader(cacheRoot, nil)
	svc.MergeCloudApps(idx)
	cat, _, _, _, _ := svc.Snapshot()
	var lilith *AppCatalogEntry
	for i := range cat {
		if cat[i].Manifest.Slug == "lilith_pet" {
			lilith = &cat[i]
			break
		}
	}
	if lilith == nil || len(lilith.DataPacks) != 2 {
		t.Fatalf("expected lilith_pet with 2 data packs in catalog, got %+v", lilith)
	}
	if !lilith.DataPacks[0].Selected || !lilith.DataPacks[0].Cached {
		t.Fatalf("expected base pack selected=true cached=true, got %+v", lilith.DataPacks[0])
	}
	if lilith.DataPacks[1].Selected {
		t.Fatalf("expected optional pack default selected=false, got %+v", lilith.DataPacks[1])
	}

	// Required pack cannot be unchecked
	if ok := svc.ToggleAppDataPack("lilith_pet", "base", false); ok {
		t.Fatal("expected ToggleAppDataPack(base, false) to return false")
	}
	cat, _, _, _, _ = svc.Snapshot()
	for _, e := range cat {
		if e.Manifest.Slug == "lilith_pet" && !e.DataPacks[0].Selected {
			t.Fatal("required base pack must remain selected")
		}
	}

	// Optional pack can be toggled on and bulk-cleared while keeping required pack selected
	if ok := svc.ToggleAppDataPack("lilith_pet", "outfit_01", true); !ok {
		t.Fatal("expected ToggleAppDataPack(outfit_01, true) to succeed")
	}
	if ok := svc.SetAllOptionalAppDataPacks("lilith_pet", false); !ok {
		t.Fatal("expected SetAllOptionalAppDataPacks(false) to succeed")
	}
	cat, _, _, _, _ = svc.Snapshot()
	for _, e := range cat {
		if e.Manifest.Slug == "lilith_pet" {
			if !e.DataPacks[0].Selected || e.DataPacks[1].Selected {
				t.Fatalf("unexpected pack states after bulk clear: base=%v opt=%v", e.DataPacks[0].Selected, e.DataPacks[1].Selected)
			}
		}
	}
}

func TestCloudStoreOperatorsPaginationAndSnapshotLite(t *testing.T) {
	ops := make([]CloudOperatorItem, 0, 60)
	for i := 1; i <= 50; i++ {
		fac := "罗德岛"
		if i%2 == 0 {
			fac = "企鹅物流"
		}
		ops = append(ops, CloudOperatorItem{
			ID:          fmt.Sprintf("op_%03d", i),
			Name:        fmt.Sprintf("干员%03d", i),
			CodeName:    fmt.Sprintf("OP-%03d", i),
			Faction:     fac,
			Author:      "Tester",
			Desc:        "测试干员素材",
			PreviewPath: fmt.Sprintf("operators/op_%03d/preview.png", i),
			Tags:        []string{"arknights"},
		})
	}
	for i := 1; i <= 6; i++ {
		ops = append(ops, CloudOperatorItem{
			ID:      fmt.Sprintf("theme_%02d", i),
			Name:    fmt.Sprintf("暗色主题 %d", i),
			Faction: "主题",
			Tags:    []string{"theme", "skin"},
		})
	}
	for i := 1; i <= 4; i++ {
		ops = append(ops, CloudOperatorItem{
			ID:      fmt.Sprintf("boot_%02d", i),
			Name:    fmt.Sprintf("开机动画 %d", i),
			Faction: "开机动画",
			Tags:    []string{"bootanim", "splash"},
		})
	}

	mgr := NewCloudStoreManager(nil, filepath.Join(t.TempDir(), "apps"), filepath.Join(t.TempDir(), "ops"))
	mgr.mu.Lock()
	mgr.opsBranchReady = true
	mgr.opsIndex = &CloudOperatorIndex{
		Schema:    1,
		Kind:      "operators",
		Branch:    "store-operators",
		Repo:      "Owner/Repo",
		Total:     len(ops),
		Operators: ops,
	}
	mgr.rebuildOpsMetaLocked()
	mgr.opsRev++
	mgr.mu.Unlock()

	instFlash := map[string]bool{"op_001": true}
	instSD := map[string]bool{"op_002": true}

	// 1. SnapshotLite must omit Operators slice while preserving summary counters & rev
	lite := mgr.SnapshotLite(instFlash, instSD)
	if len(lite.Operators) != 0 {
		t.Fatalf("SnapshotLite should omit Operators, got %d items", len(lite.Operators))
	}
	if lite.OpsTotal != 60 || lite.ThemeTotal != 6 || lite.BootAnimTotal != 4 {
		t.Fatalf("unexpected totals: ops=%d theme=%d boot=%d", lite.OpsTotal, lite.ThemeTotal, lite.BootAnimTotal)
	}
	if lite.OperatorsRev != 1 || lite.InstalledOpsSig == "" || len(lite.Factions) != 4 {
		t.Fatalf("unexpected lite metadata: rev=%d sig=%q factions=%v", lite.OperatorsRev, lite.InstalledOpsSig, lite.Factions)
	}
	liteJSON, err := json.Marshal(lite)
	if err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(liteJSON), `"operators"`) {
		t.Fatalf("SnapshotLite JSON should omit operators key: %s", string(liteJSON))
	}

	// 2. Default page size (24), slicing & install state propagation
	p1 := mgr.QueryOperatorsPage(instFlash, instSD, "all", "", "", 1, 0)
	if p1.Total != 60 || p1.Page != 1 || p1.PageSize != 24 || p1.TotalPages != 3 || len(p1.Items) != 24 {
		t.Fatalf("unexpected page 1: total=%d page=%d size=%d pages=%d items=%d", p1.Total, p1.Page, p1.PageSize, p1.TotalPages, len(p1.Items))
	}
	if !p1.Items[0].InstalledFlash || p1.Items[0].InstalledSD || !p1.Items[1].InstalledSD {
		t.Fatalf("unexpected install flags on page 1 items: %+v / %+v", p1.Items[0], p1.Items[1])
	}

	// 3. Page clamping (page <= 0 -> 1, page > totalPages -> totalPages) & pageSize clamping
	pLast := mgr.QueryOperatorsPage(nil, nil, "all", "", "", 999, 24)
	if pLast.Page != 3 || len(pLast.Items) != 12 {
		t.Fatalf("expected clamped last page 3 with 12 items, got page=%d len=%d", pLast.Page, len(pLast.Items))
	}
	pSmall := mgr.QueryOperatorsPage(nil, nil, "all", "", "", -5, 2)
	if pSmall.Page != 1 || pSmall.PageSize != 6 || len(pSmall.Items) != 6 {
		t.Fatalf("expected clamped page=1 pageSize=6, got page=%d size=%d len=%d", pSmall.Page, pSmall.PageSize, len(pSmall.Items))
	}

	// 4. Filter by kind ("theme" & "bootanim"), faction, and case-insensitive query
	pTheme := mgr.QueryOperatorsPage(nil, nil, "theme", "", "", 1, 24)
	if pTheme.Total != 6 || len(pTheme.Items) != 6 {
		t.Fatalf("expected 6 themes, got total=%d len=%d", pTheme.Total, len(pTheme.Items))
	}
	pBoot := mgr.QueryOperatorsPage(nil, nil, "bootanim", "", "", 1, 24)
	if pBoot.Total != 4 || len(pBoot.Items) != 4 {
		t.Fatalf("expected 4 bootanims, got total=%d len=%d", pBoot.Total, len(pBoot.Items))
	}
	pFac := mgr.QueryOperatorsPage(nil, nil, "all", "企鹅物流", "", 1, 50)
	if pFac.Total != 25 || len(pFac.Items) != 25 {
		t.Fatalf("expected 25 faction items, got total=%d len=%d", pFac.Total, len(pFac.Items))
	}
	pQuery := mgr.QueryOperatorsPage(nil, nil, "all", "", "op-042", 1, 24)
	if pQuery.Total != 1 || pQuery.Items[0].ID != "op_042" {
		t.Fatalf("expected op_042 for case-insensitive query, got %+v", pQuery.Items)
	}

	// 5. BumpOpsRev increments Rev
	rev2 := mgr.BumpOpsRev()
	pRev := mgr.QueryOperatorsPage(nil, nil, "all", "", "", 1, 24)
	if rev2 != 2 || pRev.Rev != 2 {
		t.Fatalf("expected rev=2 after BumpOpsRev, got rev2=%d pRev=%d", rev2, pRev.Rev)
	}
}

func TestOperatorPreviewConcurrencyLimitAndCache(t *testing.T) {
	pngBytes := []byte("\x89PNG\r\n\x1a\nPREVIEW_DATA")
	var inFlight int32
	var maxInFlight int32
	var hits int32

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		cur := atomic.AddInt32(&inFlight, 1)
		for {
			prev := atomic.LoadInt32(&maxInFlight)
			if cur <= prev || atomic.CompareAndSwapInt32(&maxInFlight, prev, cur) {
				break
			}
		}
		atomic.AddInt32(&hits, 1)
		time.Sleep(25 * time.Millisecond)
		atomic.AddInt32(&inFlight, -1)
		_, _ = w.Write(pngBytes)
	}))
	defer srv.Close()

	ops := make([]CloudOperatorItem, 0, 18)
	for i := 0; i < 18; i++ {
		id := fmt.Sprintf("op_%02d", i)
		ops = append(ops, CloudOperatorItem{
			ID:          id,
			Name:        id,
			PreviewPath: fmt.Sprintf("operators/%s/preview.png", id),
		})
	}

	mgr := NewCloudStoreManager(func() UpdaterConfig {
		return UpdaterConfig{Repo: "Owner/Repo", OperatorsBranch: "store-operators"}
	}, filepath.Join(t.TempDir(), "apps"), filepath.Join(t.TempDir(), "ops"))
	mgr.mu.Lock()
	mgr.overrideRawBase = srv.URL
	mgr.previewClient = srv.Client()
	mgr.opsIndex = &CloudOperatorIndex{Schema: 1, Kind: "operators", Operators: ops}
	mgr.mu.Unlock()

	// 1. Fire 18 distinct preview requests concurrently; upstream concurrency must stay <= 6
	var wg sync.WaitGroup
	for i := 0; i < 18; i++ {
		id := fmt.Sprintf("op_%02d", i)
		wg.Add(1)
		go func(opID string) {
			defer wg.Done()
			data, mime, err := mgr.GetOrFetchOperatorPreview(opID)
			if err != nil || mime != "image/png" || !bytes.Equal(data, pngBytes) {
				t.Errorf("GetOrFetchOperatorPreview(%s) failed: mime=%q err=%v", opID, mime, err)
			}
		}(id)
	}
	wg.Wait()

	if gotMax := atomic.LoadInt32(&maxInFlight); gotMax > maxPreviewFetchConcurrency {
		t.Fatalf("upstream preview concurrency %d exceeded cap %d", gotMax, maxPreviewFetchConcurrency)
	}
	if gotHits := atomic.LoadInt32(&hits); gotHits != 18 {
		t.Fatalf("expected 18 upstream hits, got %d", gotHits)
	}

	// 2. Subsequent requests must hit local disk cache with zero upstream HTTP requests
	for i := 0; i < 18; i++ {
		id := fmt.Sprintf("op_%02d", i)
		data, mime, err := mgr.GetOrFetchOperatorPreview(id)
		if err != nil || mime != "image/png" || !bytes.Equal(data, pngBytes) {
			t.Fatalf("cached GetOrFetchOperatorPreview(%s) failed: mime=%q err=%v", id, mime, err)
		}
	}
	if gotHits := atomic.LoadInt32(&hits); gotHits != 18 {
		t.Fatalf("expected disk cache hits without new upstream calls, got total hits=%d", gotHits)
	}

	// 3. Single-flight deduplication for identical uncached opID
	extraID := "op_singleflight"
	mgr.mu.Lock()
	mgr.opsIndex.Operators = append(mgr.opsIndex.Operators, CloudOperatorItem{
		ID:          extraID,
		Name:        extraID,
		PreviewPath: "operators/op_singleflight/preview.png",
	})
	mgr.mu.Unlock()

	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			data, _, err := mgr.GetOrFetchOperatorPreview(extraID)
			if err != nil || !bytes.Equal(data, pngBytes) {
				t.Errorf("singleflight preview failed: err=%v", err)
			}
		}()
	}
	wg.Wait()
	if gotHits := atomic.LoadInt32(&hits); gotHits != 19 {
		t.Fatalf("expected exactly 1 upstream fetch for 8 concurrent single-flight requests, got total hits=%d", gotHits)
	}
}

func TestCloudStoreHubPriorityAndFallback(t *testing.T) {
	var hubAppHits, hubOpHits, ghAppHits, ghOpHits atomic.Int32

	hubSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/v1/store/apps/index.json":
			hubAppHits.Add(1)
			_ = json.NewEncoder(w).Encode(CloudAppIndex{
				Schema: 1,
				Apps: []CloudAppItem{
					{
						Slug:        "hub_app",
						Name:        "Hub App",
						DownloadURL: "https://assets.example.com/files/apps/apps/hub_app/hub_app.epapp",
					},
				},
			})
		case "/api/v1/store/operators/index.json":
			hubOpHits.Add(1)
			_ = json.NewEncoder(w).Encode(CloudOperatorIndex{
				Schema: 1,
				Operators: []CloudOperatorItem{
					{
						ID:          "hub_amiya",
						Name:        "Hub Amiya",
						DownloadURL: "https://assets.example.com/files/operators/packs/amiya.zip",
					},
				},
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer hubSrv.Close()

	ghSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/Owner/Repo/store-apps/index.json":
			ghAppHits.Add(1)
			_ = json.NewEncoder(w).Encode(CloudAppIndex{
				Schema: 1,
				Apps:   []CloudAppItem{{Slug: "gh_app", Name: "GH App"}},
			})
		case "/Owner/Repo/store-operators/index.json":
			ghOpHits.Add(1)
			_ = json.NewEncoder(w).Encode(CloudOperatorIndex{
				Schema:    1,
				Operators: []CloudOperatorItem{{ID: "gh_op", Name: "GH Op"}},
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ghSrv.Close()

	// 1. Hub reachable -> both apps and operators served from Hub without hitting GitHub.
	cfgHub := UpdaterConfig{Repo: "Owner/Repo", MirrorPrefix: hubSrv.URL}
	appIdx, ok, err := FetchCloudAppIndex(hubSrv.Client(), cfgHub, ghSrv.URL)
	if err != nil || !ok || len(appIdx.Apps) != 1 || appIdx.Apps[0].Slug != "hub_app" {
		t.Fatalf("FetchCloudAppIndex(hub) unexpected: ok=%v err=%v idx=%+v", ok, err, appIdx)
	}
	opIdx, ok, err := FetchCloudOperatorIndex(hubSrv.Client(), cfgHub, ghSrv.URL)
	if err != nil || !ok || len(opIdx.Operators) != 1 || opIdx.Operators[0].ID != "hub_amiya" {
		t.Fatalf("FetchCloudOperatorIndex(hub) unexpected: ok=%v err=%v idx=%+v", ok, err, opIdx)
	}
	if hubAppHits.Load() != 1 || hubOpHits.Load() != 1 || ghAppHits.Load() != 0 || ghOpHits.Load() != 0 {
		t.Fatalf("unexpected hit counts: hubApp=%d hubOp=%d ghApp=%d ghOp=%d",
			hubAppHits.Load(), hubOpHits.Load(), ghAppHits.Load(), ghOpHits.Load())
	}

	// 2. Hub returns 502 -> seamlessly falls back to GitHub raw.
	deadHub := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "bad gateway", http.StatusBadGateway)
	}))
	defer deadHub.Close()

	cfgFB := UpdaterConfig{Repo: "Owner/Repo", MirrorPrefix: deadHub.URL}
	appFB, ok, err := FetchCloudAppIndex(ghSrv.Client(), cfgFB, ghSrv.URL)
	if err != nil || !ok || len(appFB.Apps) != 1 || appFB.Apps[0].Slug != "gh_app" {
		t.Fatalf("FetchCloudAppIndex fallback failed: ok=%v err=%v idx=%+v", ok, err, appFB)
	}
	opFB, ok, err := FetchCloudOperatorIndex(ghSrv.Client(), cfgFB, ghSrv.URL)
	if err != nil || !ok || len(opFB.Operators) != 1 || opFB.Operators[0].ID != "gh_op" {
		t.Fatalf("FetchCloudOperatorIndex fallback failed: ok=%v err=%v idx=%+v", ok, err, opFB)
	}
}
