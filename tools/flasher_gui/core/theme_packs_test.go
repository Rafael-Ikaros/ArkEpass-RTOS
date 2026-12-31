package core

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func createFakeThemePacks(t *testing.T) string {
	t.Helper()
	root := t.TempDir()
	for _, meta := range OfficialThemes() {
		tdir := filepath.Join(root, meta.ID)
		if err := os.MkdirAll(tdir, 0o755); err != nil {
			t.Fatal(err)
		}
		for _, fname := range themePackCoreFiles {
			payload := []byte("mock-" + meta.ID + "-" + fname)
			if fname == "theme.json" {
				payload = []byte(`{"id":"` + meta.ID + `","name":"` + meta.Name + `","easter_egg_name":"` + meta.EasterEgg + `"}`)
			}
			if err := os.WriteFile(filepath.Join(tdir, fname), payload, 0o644); err != nil {
				t.Fatal(err)
			}
		}
		if meta.ID == "prts" {
			if err := os.WriteFile(filepath.Join(tdir, "pr_glitch.jpg"), []byte("mock-prts-glitch"), 0o644); err != nil {
				t.Fatal(err)
			}
		}
	}
	return root
}

func TestOfficialThemesAndLocalInspect(t *testing.T) {
	themes := OfficialThemes()
	if len(themes) != 7 {
		t.Fatalf("expected 7 official themes, got %d", len(themes))
	}
	wantIDs := []string{"rhine", "prts", "endfield", "starrail", "zzz", "genshin", "eva"}
	for i, id := range wantIDs {
		if themes[i].ID != id || int(themes[i].Index) != i {
			t.Fatalf("theme[%d] = %+v, want id=%s index=%d", i, themes[i], id, i)
		}
	}

	root := createFakeThemePacks(t)
	SetThemePacksRootOverride(root)
	defer SetThemePacksRootOverride("")
	SetThemeCacheRootOverride(t.TempDir())
	defer SetThemeCacheRootOverride("")

	gotRoot, list, allReady := InspectLocalThemePacks()
	if gotRoot != root || !allReady || len(list) != 7 {
		t.Fatalf("InspectLocalThemePacks failed: root=%q allReady=%v len=%d", gotRoot, allReady, len(list))
	}
	for _, st := range list {
		if !st.Ready || st.FileCount != len(themePackCoreFiles) || st.TotalBytes <= 0 {
			t.Fatalf("expected theme %s ready, got %+v", st.ID, st)
		}
	}
}

func TestThemePacksInstallApplyAndFileEnrichAPI(t *testing.T) {
	root := createFakeThemePacks(t)
	SetThemePacksRootOverride(root)
	defer SetThemePacksRootOverride("")
	SetThemeCacheRootOverride(t.TempDir())
	defer SetThemeCacheRootOverride("")

	fakeDev := newMockEPMDevice()
	// Pre-populate operator, app, and dispimg files on virtual device
	fakeDev.dirs["assets"] = []string{"lappland"}
	fakeDev.dirs["apps"] = []string{"bambu_panel"}
	fakeDev.files["assets/lappland/epconfig.json"] = []byte(`{"name":"荒芜拉普兰德","description":"叙拉古孤狼"}`)
	fakeDev.files["assets/lappland/intro.jpg"] = []byte("\xFF\xD8\xFF\xE0mock-jpeg-data")
	fakeDev.files["apps/bambu_panel/manifest.json"] = []byte(`{"name":"拓竹副屏","desc":"实时监控打印机","version":"1.4.1"}`)
	fakeDev.files["apps/bambu_panel/icon.png"] = []byte("\x89PNG\r\n\x1a\nmock-png")
	fakeDev.files["dispimg/cover.jpg"] = []byte("\xFF\xD8\xFF\xE0cover-jpeg")
	fakeDev.cmdHandlers["ui theme"] = "UI theme: 1 (prts: 明日方舟 · PRTS) [0..5]\n"

	SetEPMTransportOpener(func() (EPMTransport, error) {
		return fakeDev, nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	defer app.shutdown()
	_, _ = app.appStore.Probe()

	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	// 1. GET /api/themes/list
	resp, err := http.Get(baseURL + "/api/themes/list")
	if err != nil {
		t.Fatalf("GET /api/themes/list failed: %v", err)
	}
	var listRes struct {
		OK            bool              `json:"ok"`
		PacksReady    bool              `json:"packs_ready"`
		DeviceTheme   int               `json:"device_theme"`
		DeviceThemeID string            `json:"device_theme_id"`
		FlashThemeID  string            `json:"flash_theme_id"`
		Themes        []ThemePackStatus `json:"themes"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&listRes); err != nil {
		t.Fatalf("decode /api/themes/list failed: %v", err)
	}
	_ = resp.Body.Close()
	if !listRes.OK || !listRes.PacksReady || listRes.DeviceTheme != 1 || listRes.DeviceThemeID != "prts" || listRes.FlashThemeID != "prts" || len(listRes.Themes) != 7 {
		t.Fatalf("unexpected /api/themes/list response: %+v", listRes)
	}

	// 2. POST /api/themes/install (single theme + apply)
	instResp, err := http.Post(baseURL+"/api/themes/install", "application/json",
		bytes.NewBufferString(`{"theme_id":"rhine","apply":true}`))
	if err != nil {
		t.Fatalf("POST /api/themes/install failed: %v", err)
	}
	var instRes struct {
		OK             bool     `json:"ok"`
		Installed      []string `json:"installed"`
		AppliedTheme   int      `json:"applied_theme"`
		AppliedThemeID string   `json:"applied_theme_id"`
	}
	if err := json.NewDecoder(instResp.Body).Decode(&instRes); err != nil {
		t.Fatalf("decode /api/themes/install failed: %v", err)
	}
	_ = instResp.Body.Close()
	if !instRes.OK || len(instRes.Installed) != 1 || instRes.Installed[0] != "rhine" || instRes.AppliedTheme != 0 || instRes.AppliedThemeID != "rhine" {
		t.Fatalf("unexpected /api/themes/install result: %+v", instRes)
	}
	if _, ok := fakeDev.files["themes/rhine/boot_logo.png"]; !ok {
		t.Fatalf("expected themes/rhine/boot_logo.png uploaded to device")
	}
	if _, ok := fakeDev.files["themes/rhine/quick_intro.mp4"]; !ok {
		t.Fatalf("expected themes/rhine/quick_intro.mp4 uploaded to device")
	}

	// 3. POST /api/themes/apply
	apResp, err := http.Post(baseURL+"/api/themes/apply", "application/json",
		bytes.NewBufferString(`{"theme":2}`))
	if err != nil {
		t.Fatalf("POST /api/themes/apply failed: %v", err)
	}
	var apRes struct {
		OK    bool   `json:"ok"`
		Theme uint8  `json:"theme"`
		ID    string `json:"id"`
	}
	if err := json.NewDecoder(apResp.Body).Decode(&apRes); err != nil {
		t.Fatalf("decode /api/themes/apply failed: %v", err)
	}
	_ = apResp.Body.Close()
	if !apRes.OK || apRes.Theme != 2 || apRes.ID != "endfield" {
		t.Fatalf("unexpected /api/themes/apply result: %+v", apRes)
	}

	// 4. GET /api/files/list?path=1:/assets (operator enrichment + thumb_url)
	fResp, err := http.Get(baseURL + "/api/files/list?path=1:/assets")
	if err != nil {
		t.Fatalf("GET /api/files/list?path=1:/assets failed: %v", err)
	}
	var fmRes struct {
		OK      bool           `json:"ok"`
		Entries []EPMFileEntry `json:"entries"`
	}
	if err := json.NewDecoder(fResp.Body).Decode(&fmRes); err != nil {
		t.Fatalf("decode /api/files/list failed: %v", err)
	}
	_ = fResp.Body.Close()
	if !fmRes.OK || len(fmRes.Entries) != 1 {
		t.Fatalf("expected 1 operator entry, got %+v", fmRes)
	}
	op := fmRes.Entries[0]
	if op.DisplayName != "荒芜拉普兰德" || op.Kind != "operator" || !strings.Contains(op.ThumbURL, "/api/files/thumb?path=") {
		t.Fatalf("unexpected enriched operator entry: %+v", op)
	}

	// 5. GET /api/files/thumb (valid image + cache hit + path traversal rejection)
	thResp, err := http.Get(baseURL + op.ThumbURL)
	if err != nil {
		t.Fatalf("GET thumb failed: %v", err)
	}
	ct := thResp.Header.Get("Content-Type")
	cc := thResp.Header.Get("Cache-Control")
	_ = thResp.Body.Close()
	if thResp.StatusCode != http.StatusOK || ct != "image/jpeg" || !strings.Contains(cc, "max-age=300") {
		t.Fatalf("unexpected thumb response: status=%d ct=%q cc=%q", thResp.StatusCode, ct, cc)
	}

	badResp, err := http.Get(baseURL + "/api/files/thumb?path=1:/../etc/passwd")
	if err != nil {
		t.Fatalf("GET bad thumb failed: %v", err)
	}
	_ = badResp.Body.Close()
	if badResp.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for path traversal, got %d", badResp.StatusCode)
	}

	// Ensure httptest unused import is not an issue by checking direct handler test
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/api/files/thumb?path=1:/dispimg/cover.jpg", nil)
	app.handleFileThumb(rec, req)
	if rec.Code != http.StatusOK || rec.Header().Get("Content-Type") != "image/jpeg" {
		t.Fatalf("direct handleFileThumb failed: code=%d ct=%q", rec.Code, rec.Header().Get("Content-Type"))
	}
}

func makeTestZip(t *testing.T, entries map[string][]byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for name, data := range entries {
		w, err := zw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(data); err != nil {
			t.Fatal(err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestImportThemeZipAndOnlineEnsure(t *testing.T) {
	cacheBase := t.TempDir()
	SetThemeCacheRootOverride(cacheBase)
	defer SetThemeCacheRootOverride("")

	// Point repo override to an empty temp dir so local repo misses
	SetThemePacksRootOverride(t.TempDir())
	defer SetThemePacksRootOverride("")

	// 1. Valid custom zip with single top-level directory strip
	validZip := makeTestZip(t, map[string][]byte{
		"my_pack_dir/theme.json":    []byte(`{"id":"my_custom_01","name":"自定义赛博风","accent":"#00FFAA","is_dark":true}`),
		"my_pack_dir/epconfig.json": []byte(`{"version":1}`),
		"my_pack_dir/boot_logo.png": []byte{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A},
	})
	meta, files, err := ImportThemeZip(validZip, "fallback_name.zip")
	if err != nil {
		t.Fatalf("ImportThemeZip valid failed: %v", err)
	}
	if meta.ID != "my_custom_01" || meta.Name != "自定义赛博风" || len(files) != 3 {
		t.Fatalf("unexpected imported meta/files: %+v count=%d", meta, len(files))
	}

	dir, loadedFiles, err := EnsureThemePackLocal("my_custom_01", nil)
	if err != nil || dir == "" || len(loadedFiles) != 3 {
		t.Fatalf("EnsureThemePackLocal(custom) failed: dir=%q len=%d err=%v", dir, len(loadedFiles), err)
	}

	_, list, _ := InspectLocalThemePacks()
	foundCustom := false
	for _, st := range list {
		if st.ID == "my_custom_01" && st.IsCustom && st.Ready {
			foundCustom = true
		}
	}
	if !foundCustom {
		t.Fatalf("expected my_custom_01 in InspectLocalThemePacks, got %+v", list)
	}

	// 2. Reject zip-slip traversal
	slipZip := makeTestZip(t, map[string][]byte{
		"../evil.json": []byte(`{"id":"evil"}`),
	})
	if _, _, err := ImportThemeZip(slipZip, "evil.zip"); err == nil {
		t.Fatalf("expected zip-slip rejection")
	}

	// 3. Reject missing metadata (neither theme.json nor epconfig.json)
	noMetaZip := makeTestZip(t, map[string][]byte{
		"intro.jpg": []byte("jpeg-bytes"),
	})
	if _, _, err := ImportThemeZip(noMetaZip, "nometa.zip"); err == nil {
		t.Fatalf("expected missing metadata rejection")
	}

	// 4. Online on-demand download of official theme via mocked HTTP server
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".json") {
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"id":"rhine","name":"莱茵生命"}`))
			return
		}
		if strings.Contains(r.URL.Path, "/assets/theme_packs/rhine/") {
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte("mock-remote-asset-bytes"))
			return
		}
		http.NotFound(w, r)
	}))
	defer ts.Close()
	SetThemeDownloadTestHooks(ts.Client(), ts.URL)
	defer SetThemeDownloadTestHooks(nil, "")

	dlDir, dlFiles, err := EnsureThemePackLocal("rhine", nil)
	if err != nil {
		t.Fatalf("EnsureThemePackLocal(rhine online) failed: %v", err)
	}
	if len(dlFiles) != len(themePackCoreFiles) || !strings.Contains(dlDir, "rhine") {
		t.Fatalf("unexpected online download result: dir=%q files=%d", dlDir, len(dlFiles))
	}
	if err := DeleteCustomTheme("my_custom_01"); err != nil {
		t.Fatalf("DeleteCustomTheme failed: %v", err)
	}
}

func TestStoreThemesIndexAndPackZipDownload(t *testing.T) {
	cacheBase := t.TempDir()
	SetThemeCacheRootOverride(cacheBase)
	defer SetThemeCacheRootOverride("")

	SetThemePacksRootOverride(t.TempDir())
	defer SetThemePacksRootOverride("")

	// Build a valid community theme pack.zip ("community_cyber") with single top-level dir
	cyberZip := makeTestZip(t, map[string][]byte{
		"community_cyber/theme.json":    []byte(`{"id":"community_cyber","name":"赛博霓虹 · Cyber","accent":"#00FFCC","is_dark":true}`),
		"community_cyber/epconfig.json": []byte(`{"version":1,"name":"Cyber"}`),
		"community_cyber/boot_logo.png": []byte{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A},
	})
	sum := sha256.Sum256(cyberZip)
	cyberSHA := hex.EncodeToString(sum[:])

	badZip := makeTestZip(t, map[string][]byte{
		"bad_sha/theme.json": []byte(`{"id":"bad_sha","name":"Bad SHA"}`),
	})

	indexJSON, err := json.Marshal(CloudThemeIndex{
		Schema: 1,
		Kind:   "themes",
		Branch: "store-themes",
		Repo:   DefaultGitHubRepo,
		Total:  2,
		Themes: []CloudThemeItem{
			{
				ID:               "community_cyber",
				Name:             "赛博霓虹 · Cyber",
				Author:           "Dr.Test",
				Version:          "1.2.0",
				Description:      "社区赛博主题测试包",
				IsDark:           true,
				Accent:           "#00FFCC",
				EasterEggName:    "霓虹彩蛋",
				LaunchDurationMS: 9600,
				PreviewPath:      "themes/community_cyber/preview.png",
				PackPath:         "themes/community_cyber/pack.zip",
				PackSize:         int64(len(cyberZip)),
				PackSHA256:       cyberSHA,
				UncompressedSize: 128,
				FileCount:        3,
			},
			{
				ID:         "bad_sha",
				Name:       "Bad SHA Theme",
				PackPath:   "themes/bad_sha/pack.zip",
				PackSize:   int64(len(badZip)),
				PackSHA256: strings.Repeat("0", 64),
			},
		},
	})
	if err != nil {
		t.Fatal(err)
	}

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case strings.HasSuffix(r.URL.Path, "/store-themes/index.json"):
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write(indexJSON)
		case strings.HasSuffix(r.URL.Path, "/store-themes/themes/community_cyber/pack.zip"):
			_, _ = w.Write(cyberZip)
		case strings.HasSuffix(r.URL.Path, "/store-themes/themes/bad_sha/pack.zip"):
			_, _ = w.Write(badZip)
		default:
			http.NotFound(w, r)
		}
	}))
	defer ts.Close()

	SetThemeDownloadTestHooks(ts.Client(), ts.URL)
	defer SetThemeDownloadTestHooks(nil, "")

	// 1. Refresh store-themes index via HTTP API route & inspect list
	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	defer app.shutdown()
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	refResp, err := http.Post(baseURL+"/api/themes/refresh", "application/json", bytes.NewBufferString(`{}`))
	if err != nil {
		t.Fatalf("POST /api/themes/refresh failed: %v", err)
	}
	var refBody struct {
		OK     bool              `json:"ok"`
		Total  int               `json:"total"`
		Themes []ThemePackStatus `json:"themes"`
	}
	if err := json.NewDecoder(refResp.Body).Decode(&refBody); err != nil {
		t.Fatalf("decode /api/themes/refresh failed: %v", err)
	}
	_ = refResp.Body.Close()
	if !refBody.OK || refBody.Total != 2 {
		t.Fatalf("unexpected /api/themes/refresh response: %+v", refBody)
	}
	foundCyber := false
	for _, st := range refBody.Themes {
		if st.ID == "community_cyber" && st.IsStoreTheme && st.Author == "Dr.Test" && st.Version == "1.2.0" && !st.Ready && st.Downloadable {
			foundCyber = true
		}
	}
	if !foundCyber {
		t.Fatalf("expected community_cyber store theme in refresh response, got %+v", refBody.Themes)
	}

	// 2. Download & unpack community_cyber pack.zip with SHA-256 verification
	dir, files, err := EnsureThemePackLocal("community_cyber", nil)
	if err != nil {
		t.Fatalf("EnsureThemePackLocal(community_cyber) failed: %v", err)
	}
	if !strings.Contains(dir, "theme_packs") || len(files) != 3 {
		t.Fatalf("unexpected community_cyber cache dir/files: dir=%q len=%d", dir, len(files))
	}

	// Verify InspectLocalThemePacks now marks community_cyber as ready & cached
	_, listAfter, _ := InspectLocalThemePacks()
	cyberReady := false
	for _, st := range listAfter {
		if st.ID == "community_cyber" && st.IsStoreTheme && st.Ready && st.Cached && st.FileCount == 3 {
			cyberReady = true
		}
	}
	if !cyberReady {
		t.Fatalf("expected community_cyber ready after download, got %+v", listAfter)
	}

	// 3. Verify TPK1 packaging works seamlessly on downloaded community theme
	if tpk, err := BuildThemePackTPK1("community_cyber", files); err != nil || len(tpk) == 0 {
		t.Fatalf("BuildThemePackTPK1(community_cyber) failed: %v", err)
	}

	// 4. Verify SHA-256 mismatch is rejected
	if _, _, err := EnsureThemePackLocal("bad_sha", nil); err == nil || !strings.Contains(err.Error(), "SHA-256") {
		t.Fatalf("expected SHA-256 mismatch error for bad_sha, got: %v", err)
	}
}
