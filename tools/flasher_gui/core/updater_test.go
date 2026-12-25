package core

import (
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

func TestSemVerParsingAndComparison(t *testing.T) {
	cases := []struct {
		raw   string
		canon string
		valid bool
	}{
		{"v1.2.0", "v1.2.0", true},
		{"1.2.3", "v1.2.3", true},
		{"ArkEPass-RTOS-v1.2.0", "v1.2.0", true},
		{"ArkEPass-Lite-v1.2.1", "v1.2.1", true},
		{"v1.1.0-std", "v1.1.0", true},
		{"v1.2.0-dev", "v1.2.0-dev", true},
		{"invalid", "invalid", false},
	}
	for _, tc := range cases {
		sv := ParseSemVer(tc.raw)
		if sv.Valid != tc.valid {
			t.Fatalf("ParseSemVer(%q).Valid = %v, want %v", tc.raw, sv.Valid, tc.valid)
		}
		if sv.Canonical() != tc.canon {
			t.Fatalf("ParseSemVer(%q).Canonical() = %q, want %q", tc.raw, sv.Canonical(), tc.canon)
		}
	}

	if !IsNewerVersion("v1.2.0", "v1.2.1") {
		t.Fatal("expected v1.2.1 > v1.2.0")
	}
	if !IsNewerVersion("v1.2.0-dev", "v1.2.0") {
		t.Fatal("expected release v1.2.0 > prerelease v1.2.0-dev")
	}
	if IsNewerVersion("v1.2.1", "v1.2.0") {
		t.Fatal("did not expect v1.2.0 > v1.2.1")
	}
	if IsNewerVersion("v1.2.0", "ArkEPass-RTOS-v1.2.0") {
		t.Fatal("equal versions must not report update available")
	}
	if !IsNewerVersion("dev", "v1.0.0") {
		t.Fatal("unversioned dev build should recognize formal release as newer")
	}
}

func TestEvaluateDeviceFirmwareUpdate(t *testing.T) {
	manifest := &UpdateManifest{
		Schema: 1,
		Firmware: FirmwareUpdateInfo{
			Version: "v1.2.1",
		},
	}

	otaOld := OTAStatusInfo{
		Available:  true,
		BootedSlot: "B",
		SlotAValid: true,
		SlotATag:   "ArkEPass-Lite-v1.1.0",
		SlotBValid: true,
		SlotBTag:   "ArkEPass-Lite-v1.2.0",
	}
	st := EvaluateDeviceFirmwareUpdate(otaOld, manifest)
	if !st.Connected || !st.UpdateAvailable || st.Status != "update_available" {
		t.Fatalf("expected update_available, got %+v", st)
	}
	if st.Variant != "lite" || st.CurrentVersion != "v1.2.0" {
		t.Fatalf("unexpected variant/version: %+v", st)
	}

	otaCur := OTAStatusInfo{
		Available:  true,
		BootedSlot: "A",
		SlotAValid: true,
		SlotATag:   "ArkEPass-RTOS-v1.2.1",
	}
	st2 := EvaluateDeviceFirmwareUpdate(otaCur, manifest)
	if st2.UpdateAvailable || st2.Status != "up_to_date" || st2.Variant != "standard" {
		t.Fatalf("expected up_to_date standard, got %+v", st2)
	}
}

func TestApplyMirrorURL(t *testing.T) {
	gh := "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases/download/v1.2.1/update-manifest.json"
	got := ApplyMirrorURL(gh, "https://ghfast.top")
	want := "https://ghfast.top/" + gh
	if got != want {
		t.Fatalf("ApplyMirrorURL = %q, want %q", got, want)
	}
	// Idempotent if already prefixed
	if again := ApplyMirrorURL(got, "https://ghfast.top/"); again != want {
		t.Fatalf("ApplyMirrorURL not idempotent: %q", again)
	}
	// Non-GitHub custom URL should remain untouched
	custom := "https://cdn.example.com/arkepass/manifest.json"
	if out := ApplyMirrorURL(custom, "https://ghfast.top/"); out != custom {
		t.Fatalf("non-github URL should not be rewritten: %q", out)
	}
}

func TestFetchUpdateManifestAndFallback(t *testing.T) {
	// 1. Primary manifest.json path
	wantManifest := UpdateManifest{
		Schema:      1,
		PublishedAt: "2026-12-25T00:00:00Z",
		Toolbox: ToolboxUpdateInfo{
			Version: "v1.3.0",
			Asset:   "ArkEPass-Flasher-v1.3.0.exe",
			URL:     "https://github.com/test/repo/releases/download/v1.3.0/ArkEPass-Flasher-v1.3.0.exe",
			Size:    1024,
		},
		Firmware: FirmwareUpdateInfo{
			Version: "v1.3.0",
			Variants: []FirmwareVariantManifest{
				{ID: "standard", Label: "Standard", FWTag: "ArkEPass-RTOS-v1.3.0"},
			},
		},
	}

	srvPrimary := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, "/update-manifest.json") {
			_ = json.NewEncoder(w).Encode(wantManifest)
			return
		}
		http.NotFound(w, r)
	}))
	defer srvPrimary.Close()

	cfg := UpdaterConfig{Repo: "test/repo"}
	m, err := FetchUpdateManifest(srvPrimary.Client(), cfg, srvPrimary.URL, srvPrimary.URL)
	if err != nil {
		t.Fatalf("FetchUpdateManifest primary failed: %v", err)
	}
	if m.Source != "manifest" || m.Toolbox.Version != "v1.3.0" || len(m.Firmware.Variants) != 1 {
		t.Fatalf("unexpected primary manifest: %+v", m)
	}

	// 2. Fallback to GitHub Releases API + SHA256SUMS when update-manifest.json returns 404
	fakeSum := strings.Repeat("a", 64)
	var srvFallback *httptest.Server
	srvFallback = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case strings.HasSuffix(r.URL.Path, "/update-manifest.json"):
			http.NotFound(w, r)
		case strings.HasSuffix(r.URL.Path, "/repos/test/repo/releases/latest"):
			_ = json.NewEncoder(w).Encode(map[string]any{
				"tag_name":     "v1.2.0",
				"html_url":     "https://github.com/test/repo/releases/tag/v1.2.0",
				"published_at": "2026-12-24T00:00:00Z",
				"body":         "Release body\n### SHA-256 校验\nabc",
				"assets": []map[string]any{
					{
						"name":                 "ArkEPass-RTOS-OTA-v1.2.0.epu",
						"size":                 5000,
						"browser_download_url": srvFallback.URL + "/dl/std.epu",
					},
					{
						"name":                 "ArkEPass-RTOS-Lite-SDCard-v1.2.0.img.zip",
						"size":                 8000,
						"browser_download_url": srvFallback.URL + "/dl/lite.img.zip",
					},
					{
						"name":                 "SHA256SUMS",
						"size":                 100,
						"browser_download_url": srvFallback.URL + "/dl/SHA256SUMS",
					},
				},
			})
		case strings.HasSuffix(r.URL.Path, "/dl/SHA256SUMS"):
			_, _ = w.Write([]byte(fakeSum + "  ArkEPass-RTOS-OTA-v1.2.0.epu\n"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer srvFallback.Close()

	m2, err := FetchUpdateManifest(srvFallback.Client(), cfg, srvFallback.URL, srvFallback.URL)
	if err != nil {
		t.Fatalf("FetchUpdateManifest fallback failed: %v", err)
	}
	if m2.Source != "github_api_fallback" || m2.Firmware.Version != "v1.2.0" || len(m2.Firmware.Variants) != 2 {
		t.Fatalf("unexpected fallback manifest: %+v", m2)
	}
	if m2.Firmware.Variants[0].EPU == nil || m2.Firmware.Variants[0].EPU.SHA256 != fakeSum {
		t.Fatalf("expected SHA256SUMS to populate asset hash: %+v", m2.Firmware.Variants[0].EPU)
	}
	if strings.Contains(m2.Firmware.Notes, "SHA-256") {
		t.Fatalf("expected SHA-256 section stripped from notes: %q", m2.Firmware.Notes)
	}
}

func TestDownloadFileVerifiedAndCacheAndSwap(t *testing.T) {
	payload := []byte("arkepass-verified-binary-payload-1234567890")
	sumBytes := sha256.Sum256(payload)
	wantHash := hex.EncodeToString(sumBytes[:])

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(payload)
	}))
	defer srv.Close()

	tmp := t.TempDir()
	dst := filepath.Join(tmp, "dl", "file.bin")

	// Reject wrong SHA-256
	if _, _, err := DownloadFileVerified(srv.Client(), srv.URL, dst, strings.Repeat("0", 64), int64(len(payload)), nil); err == nil {
		t.Fatal("expected SHA-256 mismatch error")
	}
	if _, err := os.Stat(dst); !os.IsNotExist(err) {
		t.Fatal("mismatched file must not remain on disk")
	}

	// Accept valid SHA-256
	n, gotHash, err := DownloadFileVerified(srv.Client(), srv.URL, dst, wantHash, int64(len(payload)), nil)
	if err != nil || n != int64(len(payload)) || gotHash != wantHash {
		t.Fatalf("DownloadFileVerified valid failed: n=%d hash=%s err=%v", n, gotHash, err)
	}

	// Test SwapExecutableFile + CleanupOldExecutable
	curExe := filepath.Join(tmp, "ArkEPass-Flasher.exe")
	if err := os.WriteFile(curExe, []byte("old-binary"), 0755); err != nil {
		t.Fatal(err)
	}
	backup, err := SwapExecutableFile(curExe, dst)
	if err != nil {
		t.Fatalf("SwapExecutableFile failed: %v", err)
	}
	gotNew, _ := os.ReadFile(curExe)
	gotOld, _ := os.ReadFile(backup)
	if string(gotNew) != string(payload) || string(gotOld) != "old-binary" {
		t.Fatalf("unexpected swapped contents: new=%q old=%q", string(gotNew), string(gotOld))
	}
	CleanupOldExecutable(curExe)
	if _, err := os.Stat(backup); !os.IsNotExist(err) {
		t.Fatal("expected backup .old file removed by CleanupOldExecutable")
	}
}

func TestLocalAndCacheFirmwarePrecedence(t *testing.T) {
	tmp := t.TempDir()
	baseDir := filepath.Join(tmp, "toolkit")
	cacheDir := filepath.Join(tmp, "cache")
	if err := os.MkdirAll(filepath.Join(baseDir, "Firmware", "standard"), 0755); err != nil {
		t.Fatal(err)
	}

	bl := buildSyntheticEPFW(socF1C200S, "BL", []byte("bl-payload"))
	spl := []byte("spl-payload")

	// Offline toolkit has Standard v1.2.0
	fwOld := buildSyntheticEPFW(socF1C200S, "ArkEPass-RTOS-v1.2.0", []byte("old-fw"))
	epuOld := buildSyntheticEPU("ArkEPass-RTOS-v1.2.0", bl, spl, fwOld)
	if err := os.WriteFile(filepath.Join(baseDir, "Firmware", "standard", "epass-universal.epu"), epuOld, 0644); err != nil {
		t.Fatal(err)
	}

	// Cache has newer Standard v1.2.1 and Lite v1.2.1
	fwNew := buildSyntheticEPFW(socF1C200S, "ArkEPass-RTOS-v1.2.1", []byte("new-fw"))
	epuNew := buildSyntheticEPU("ArkEPass-RTOS-v1.2.1", bl, spl, fwNew)
	stdCachePath := CachedFirmwareFilePath(cacheDir, "v1.2.1", "standard", "epu")
	if err := os.MkdirAll(filepath.Dir(stdCachePath), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(stdCachePath, epuNew, 0644); err != nil {
		t.Fatal(err)
	}

	fwLite := buildSyntheticEPFW(socF1C200S, "ArkEPass-Lite-v1.2.1", []byte("lite-fw"))
	epuLite := buildSyntheticEPU("ArkEPass-Lite-v1.2.1", bl, spl, fwLite)
	liteCachePath := CachedFirmwareFilePath(cacheDir, "v1.2.1", "lite", "epu")
	if err := os.MkdirAll(filepath.Dir(liteCachePath), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(liteCachePath, epuLite, 0644); err != nil {
		t.Fatal(err)
	}

	variants := LoadLocalFirmwareVariants(baseDir, cacheDir)
	if len(variants) != 2 {
		t.Fatalf("expected 2 discovered variants, got %d", len(variants))
	}
	if variants[0].ID != "standard" || variants[0].Source != "cache" || variants[0].Version != "v1.2.1" {
		t.Fatalf("expected cached v1.2.1 to win over offline v1.2.0: %+v", variants[0])
	}
	if variants[1].ID != "lite" || variants[1].Source != "cache" || variants[1].Version != "v1.2.1" {
		t.Fatalf("expected cached lite v1.2.1: %+v", variants[1])
	}

	// Clear old cache keeping v1.2.1 -> should keep both
	if _, err := ClearFirmwareCache(cacheDir, "v1.2.1"); err != nil {
		t.Fatal(err)
	}
	entries, _ := ListCachedFirmwares(cacheDir)
	if len(entries) != 2 {
		t.Fatalf("expected 2 entries kept, got %d", len(entries))
	}

	// Clear all cache -> offline v1.2.0 should take over cleanly
	if _, err := ClearFirmwareCache(cacheDir, ""); err != nil {
		t.Fatal(err)
	}
	variantsAfter := LoadLocalFirmwareVariants(baseDir, cacheDir)
	if len(variantsAfter) != 1 || variantsAfter[0].Source != "offline" || variantsAfter[0].Version != "v1.2.0" {
		t.Fatalf("expected offline v1.2.0 fallback after cache clear, got %+v", variantsAfter)
	}
}
