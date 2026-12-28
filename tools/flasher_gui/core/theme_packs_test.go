package core

import (
	"bytes"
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
	if len(themes) != 6 {
		t.Fatalf("expected 6 official themes, got %d", len(themes))
	}
	wantIDs := []string{"rhine", "prts", "endfield", "starrail", "zzz", "genshin"}
	for i, id := range wantIDs {
		if themes[i].ID != id || int(themes[i].Index) != i {
			t.Fatalf("theme[%d] = %+v, want id=%s index=%d", i, themes[i], id, i)
		}
	}

	root := createFakeThemePacks(t)
	SetThemePacksRootOverride(root)
	defer SetThemePacksRootOverride("")

	gotRoot, list, allReady := InspectLocalThemePacks()
	if gotRoot != root || !allReady || len(list) != 6 {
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
		OK          bool              `json:"ok"`
		PacksReady  bool              `json:"packs_ready"`
		DeviceTheme int               `json:"device_theme"`
		Themes      []ThemePackStatus `json:"themes"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&listRes); err != nil {
		t.Fatalf("decode /api/themes/list failed: %v", err)
	}
	_ = resp.Body.Close()
	if !listRes.OK || !listRes.PacksReady || listRes.DeviceTheme != 1 || len(listRes.Themes) != 6 {
		t.Fatalf("unexpected /api/themes/list response: %+v", listRes)
	}

	// 2. POST /api/themes/install (single theme + apply)
	instResp, err := http.Post(baseURL+"/api/themes/install", "application/json",
		bytes.NewBufferString(`{"theme_id":"rhine","apply":true}`))
	if err != nil {
		t.Fatalf("POST /api/themes/install failed: %v", err)
	}
	var instRes struct {
		OK           bool     `json:"ok"`
		Installed    []string `json:"installed"`
		AppliedTheme int      `json:"applied_theme"`
	}
	if err := json.NewDecoder(instResp.Body).Decode(&instRes); err != nil {
		t.Fatalf("decode /api/themes/install failed: %v", err)
	}
	_ = instResp.Body.Close()
	if !instRes.OK || len(instRes.Installed) != 1 || instRes.Installed[0] != "rhine" || instRes.AppliedTheme != 0 {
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
