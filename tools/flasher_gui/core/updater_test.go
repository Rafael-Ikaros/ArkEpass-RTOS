package core

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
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

func TestStreamlined4AssetManifestFallbackAndUnpackAndAndroidAPK(t *testing.T) {
	// 1. Build synthetic Desktop Win64 ZIP, Firmware Bundle ZIP, and Android APK
	var deskBuf bytes.Buffer
	dzw := zip.NewWriter(&deskBuf)
	wExe, _ := dzw.Create("ArkEPass-Flasher.exe")
	_, _ = wExe.Write([]byte("new-desktop-flasher-v1.4.0"))
	wXfel, _ := dzw.Create("xfel.exe")
	_, _ = wXfel.Write([]byte("xfel-bin"))
	_ = dzw.Close()
	deskBytes := deskBuf.Bytes()
	deskSum := sha256.Sum256(deskBytes)
	deskHash := hex.EncodeToString(deskSum[:])

	var fwBuf bytes.Buffer
	fzw := zip.NewWriter(&fwBuf)
	wEpu, _ := fzw.Create("epass-universal.epu")
	_, _ = wEpu.Write([]byte("synthetic-epu-v1.4.0"))
	wImg, _ := fzw.Create("epass-sdcard.img")
	_, _ = wImg.Write([]byte("synthetic-sdcard-img-v1.4.0"))
	_ = fzw.Close()
	fwBytes := fwBuf.Bytes()
	fwSum := sha256.Sum256(fwBytes)
	fwHash := hex.EncodeToString(fwSum[:])

	apkBytes := []byte("PK\x03\x04synthetic-android-apk-v1.4.0")
	apkSum := sha256.Sum256(apkBytes)
	apkHash := hex.EncodeToString(apkSum[:])

	var apkHits int32
	var srv *httptest.Server
	srv = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case strings.HasSuffix(r.URL.Path, "/update-manifest.json"):
			http.NotFound(w, r)
		case strings.HasSuffix(r.URL.Path, "/repos/test/repo/releases/latest"):
			_ = json.NewEncoder(w).Encode(map[string]any{
				"tag_name":     "v1.4.0",
				"html_url":     "https://github.com/test/repo/releases/tag/v1.4.0",
				"published_at": "2026-12-25T12:00:00Z",
				"body":         "Streamlined 4-asset release",
				"assets": []map[string]any{
					{
						"name":                 "ArkEPass-Desktop-Win64-v1.4.0.zip",
						"size":                 len(deskBytes),
						"browser_download_url": srv.URL + "/dl/desktop.zip",
					},
					{
						"name":                 "ArkEPass-Android-v1.4.0.apk",
						"size":                 len(apkBytes),
						"browser_download_url": srv.URL + "/dl/android.apk",
					},
					{
						"name":                 "ArkEPass-RTOS-Firmware-Standard-v1.4.0.zip",
						"size":                 len(fwBytes),
						"browser_download_url": srv.URL + "/dl/fw-std.zip",
					},
					{
						"name":                 "ArkEPass-RTOS-Firmware-Lite-v1.4.0.zip",
						"size":                 len(fwBytes),
						"browser_download_url": srv.URL + "/dl/fw-lite.zip",
					},
					{
						"name":                 "SHA256SUMS",
						"size":                 256,
						"browser_download_url": srv.URL + "/dl/SHA256SUMS",
					},
				},
			})
		case strings.HasSuffix(r.URL.Path, "/dl/SHA256SUMS"):
			_, _ = w.Write([]byte(
				deskHash + "  ArkEPass-Desktop-Win64-v1.4.0.zip\n" +
					apkHash + "  ArkEPass-Android-v1.4.0.apk\n" +
					fwHash + "  ArkEPass-RTOS-Firmware-Standard-v1.4.0.zip\n" +
					fwHash + "  ArkEPass-RTOS-Firmware-Lite-v1.4.0.zip\n",
			))
		case strings.HasSuffix(r.URL.Path, "/dl/desktop.zip"):
			_, _ = w.Write(deskBytes)
		case strings.HasSuffix(r.URL.Path, "/dl/android.apk"):
			atomic.AddInt32(&apkHits, 1)
			_, _ = w.Write(apkBytes)
		case strings.HasSuffix(r.URL.Path, "/dl/fw-std.zip"), strings.HasSuffix(r.URL.Path, "/dl/fw-lite.zip"):
			_, _ = w.Write(fwBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	tmp := t.TempDir()
	mgr := NewUpdateManager(filepath.Join(tmp, "cfg.json"), filepath.Join(tmp, "fw_cache"), filepath.Join(tmp, "updates"))
	mgr.overrideGitHubBase = srv.URL
	mgr.overrideAPIBase = srv.URL
	mgr.httpClient = srv.Client()
	_ = mgr.UpdateConfig(UpdaterConfig{Repo: "test/repo"})

	m, err := mgr.CheckNow(nil)
	if err != nil {
		t.Fatalf("CheckNow failed: %v", err)
	}
	if m.Toolbox.Asset != "ArkEPass-Desktop-Win64-v1.4.0.zip" || m.Toolbox.SHA256 != deskHash {
		t.Fatalf("unexpected toolbox asset: %+v", m.Toolbox)
	}
	if m.Android.Asset != "ArkEPass-Android-v1.4.0.apk" || m.Android.SHA256 != apkHash || m.Android.Version != "v1.4.0" {
		t.Fatalf("unexpected android asset: %+v", m.Android)
	}
	if len(m.Firmware.Variants) != 2 || m.Firmware.Variants[0].Bundle == nil || m.Firmware.Variants[1].Bundle == nil {
		t.Fatalf("expected 2 firmware variants with bundle assets: %+v", m.Firmware.Variants)
	}

	snap := mgr.Snapshot("v1.3.0", OTAStatusInfo{}, "")
	if !snap.ToolboxUpdateAvail || !snap.AndroidUpdateAvail {
		t.Fatalf("expected both toolbox and android updates available: tb=%v and=%v", snap.ToolboxUpdateAvail, snap.AndroidUpdateAvail)
	}

	// 2. Test firmware bundle download: epu-only mode (mobile) should only cache .epu
	epuDone := make(chan string, 1)
	if err := mgr.DownloadFirmwareAsync("standard", "epu", func(variantID, part, filePath string) {
		epuDone <- filePath
	}, nil); err != nil {
		t.Fatalf("DownloadFirmwareAsync(epu) failed: %v", err)
	}
	select {
	case p := <-epuDone:
		raw, _ := os.ReadFile(p)
		if string(raw) != "synthetic-epu-v1.4.0" {
			t.Fatalf("unexpected extracted epu: %q", string(raw))
		}
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for epu bundle unpack")
	}
	sdNotYet := CachedFirmwareFilePath(mgr.CacheRoot(), "v1.4.0", "standard", "sdcard")
	if _, err := os.Stat(sdNotYet); !os.IsNotExist(err) {
		t.Fatal("epu-only download must not unpack SD card image")
	}

	// 3. Test firmware bundle download: both mode (desktop) should unpack .epu + zero-recompress .img.zip
	bothDone := make(chan struct{}, 1)
	if err := mgr.DownloadFirmwareAsync("standard", "both", func(variantID, part, filePath string) {
		bothDone <- struct{}{}
	}, nil); err != nil {
		t.Fatalf("DownloadFirmwareAsync(both) failed: %v", err)
	}
	select {
	case <-bothDone:
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for full bundle unpack")
	}
	zr, err := zip.OpenReader(sdNotYet)
	if err != nil {
		t.Fatalf("expected cached SD .img.zip readable: %v", err)
	}
	if len(zr.File) != 1 || zr.File[0].Name != "epass-sdcard.img" {
		_ = zr.Close()
		t.Fatalf("unexpected entries in cached SD zip: %+v", zr.File)
	}
	rc, _ := zr.File[0].Open()
	imgData, _ := io.ReadAll(rc)
	_ = rc.Close()
	_ = zr.Close()
	if string(imgData) != "synthetic-sdcard-img-v1.4.0" {
		t.Fatalf("unexpected SD img payload: %q", string(imgData))
	}

	// 4. Test Desktop ZIP self-update extraction + companion xfel.exe seeding
	appDir := filepath.Join(tmp, "desktop_app")
	_ = os.MkdirAll(appDir, 0755)
	curExe := filepath.Join(appDir, "ArkEPass-Flasher.exe")
	_ = os.WriteFile(curExe, []byte("old-flasher-v1.3.0"), 0755)
	swapDone := make(chan string, 1)
	if err := mgr.DownloadToolboxUpdateAsync(curExe, func(exePath, newVer string) {
		swapDone <- newVer
	}, nil); err != nil {
		t.Fatalf("DownloadToolboxUpdateAsync(zip) failed: %v", err)
	}
	select {
	case v := <-swapDone:
		if v != "v1.4.0" {
			t.Fatalf("unexpected swapped version: %q", v)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for desktop zip self-update")
	}
	gotExe, _ := os.ReadFile(curExe)
	if string(gotExe) != "new-desktop-flasher-v1.4.0" {
		t.Fatalf("expected swapped exe from zip, got %q", string(gotExe))
	}
	gotXfel, _ := os.ReadFile(filepath.Join(appDir, "xfel.exe"))
	if string(gotXfel) != "xfel-bin" {
		t.Fatalf("expected missing xfel.exe seeded from desktop zip, got %q", string(gotXfel))
	}

	// 5. Test Android APK download, SHA-256 verification, and instant cache reuse on second tap
	apkReady := make(chan string, 2)
	if err := mgr.DownloadAndroidAPKAsync(func(apkPath, newVer string) error {
		apkReady <- apkPath
		return nil
	}, nil); err != nil {
		t.Fatalf("DownloadAndroidAPKAsync first call failed: %v", err)
	}
	select {
	case p := <-apkReady:
		raw, _ := os.ReadFile(p)
		if string(raw) != string(apkBytes) {
			t.Fatalf("unexpected APK content: %q", string(raw))
		}
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for Android APK download")
	}
	// Wait briefly for goroutine defer to clear downloading flag
	time.Sleep(50 * time.Millisecond)
	if err := mgr.DownloadAndroidAPKAsync(func(apkPath, newVer string) error {
		apkReady <- apkPath
		return nil
	}, nil); err != nil {
		t.Fatalf("DownloadAndroidAPKAsync second call failed: %v", err)
	}
	select {
	case <-apkReady:
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for cached Android APK callback")
	}
	if got := atomic.LoadInt32(&apkHits); got != 1 {
		t.Fatalf("expected Android APK HTTP download count = 1 (second tap hits verified cache), got %d", got)
	}
}

func TestDownloadAndroidAPKWithOptionsAndCacheSnapshot(t *testing.T) {
	apkV1 := []byte("PK\x03\x04android-apk-v1.3.1-initial-build")
	sumV1 := sha256.Sum256(apkV1)
	hashV1 := hex.EncodeToString(sumV1[:])

	apkV2 := []byte("PK\x03\x04android-apk-v1.3.1-republished-hotfix")
	sumV2 := sha256.Sum256(apkV2)
	hashV2 := hex.EncodeToString(sumV2[:])

	var (
		hits        int32
		serveV2     atomic.Bool
		lastReqPath atomic.Value
	)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		lastReqPath.Store(r.URL.Path)
		atomic.AddInt32(&hits, 1)
		if serveV2.Load() {
			_, _ = w.Write(apkV2)
		} else {
			_, _ = w.Write(apkV1)
		}
	}))
	defer srv.Close()

	// Verify ApplyMirrorURL rewrites GitHub APK download URLs cleanly
	rawGH := "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases/download/v1.3.1/ArkEPass-Android-v1.3.1.apk"
	if got := ApplyMirrorURL(rawGH, "https://ghfast.top"); got != "https://ghfast.top/"+rawGH {
		t.Fatalf("ApplyMirrorURL mismatch for APK: %q", got)
	}

	tmp := t.TempDir()
	mgr := NewUpdateManager(filepath.Join(tmp, "cfg.json"), filepath.Join(tmp, "fw_cache"), filepath.Join(tmp, "updates"))
	_ = mgr.UpdateConfig(UpdaterConfig{
		Repo:         "Rafael-Ikaros/ArkEpass-RTOS",
		MirrorPrefix: srv.URL + "/mirror/",
	})

	// Seed manifest with a GitHub URL so ApplyMirrorURL routes it to srv.URL/mirror/https://github.com/...
	mgr.mu.Lock()
	mgr.manifest = &UpdateManifest{
		Schema: 1,
		Android: AndroidUpdateInfo{
			Version: "v1.3.1",
			Asset:   "ArkEPass-Android-v1.3.1.apk",
			URL:     rawGH,
			Size:    int64(len(apkV1)),
			SHA256:  hashV1,
		},
	}
	mgr.mu.Unlock()

	// 1. Before downloading, Snapshot reports AndroidCached == false
	snap0 := mgr.Snapshot("v1.3.1", OTAStatusInfo{}, "")
	if snap0.AndroidCached || snap0.AndroidCachedSize != 0 {
		t.Fatalf("expected AndroidCached=false before download, got cached=%v size=%d", snap0.AndroidCached, snap0.AndroidCachedSize)
	}

	waitReady := func(ch chan string) string {
		t.Helper()
		select {
		case p := <-ch:
			return p
		case <-time.After(5 * time.Second):
			t.Fatal("timed out waiting for DownloadAndroidAPKWithOptionsAsync")
			return ""
		}
	}

	// 2. First download (force=false) routes through mirror prefix, verifies SHA-256, and updates Snapshot cache
	readyCh := make(chan string, 1)
	if err := mgr.DownloadAndroidAPKWithOptionsAsync(false, func(apkPath, newVer string) error {
		readyCh <- apkPath
		return nil
	}, nil); err != nil {
		t.Fatalf("first DownloadAndroidAPKWithOptionsAsync failed: %v", err)
	}
	apkPath := waitReady(readyCh)
	time.Sleep(40 * time.Millisecond)

	if p, _ := lastReqPath.Load().(string); !strings.HasPrefix(p, "/mirror/https:/github.com/") && !strings.HasPrefix(p, "/mirror/https://github.com/") {
		t.Fatalf("expected mirrored GitHub request path, got %q", p)
	}
	if got := atomic.LoadInt32(&hits); got != 1 {
		t.Fatalf("expected 1 HTTP hit after first download, got %d", got)
	}
	snap1 := mgr.Snapshot("v1.3.1", OTAStatusInfo{}, "")
	if !snap1.AndroidCached || snap1.AndroidCachedSize != int64(len(apkV1)) {
		t.Fatalf("expected AndroidCached=true size=%d, got cached=%v size=%d", len(apkV1), snap1.AndroidCached, snap1.AndroidCachedSize)
	}

	// 3. Second call with force=false reuses verified cache (0 extra HTTP hits)
	if err := mgr.DownloadAndroidAPKWithOptionsAsync(false, func(apkPath, newVer string) error {
		readyCh <- apkPath
		return nil
	}, nil); err != nil {
		t.Fatalf("cached DownloadAndroidAPKWithOptionsAsync failed: %v", err)
	}
	_ = waitReady(readyCh)
	time.Sleep(40 * time.Millisecond)
	if got := atomic.LoadInt32(&hits); got != 1 {
		t.Fatalf("expected cache hit with still 1 HTTP hit, got %d", got)
	}

	// 4. Force re-download (force=true) bypasses cache even when same filename exists
	serveV2.Store(true)
	mgr.mu.Lock()
	mgr.manifest.Android.Size = int64(len(apkV2))
	mgr.manifest.Android.SHA256 = hashV2
	mgr.mu.Unlock()
	if err := mgr.DownloadAndroidAPKWithOptionsAsync(true, func(apkPath, newVer string) error {
		readyCh <- apkPath
		return nil
	}, nil); err != nil {
		t.Fatalf("forced DownloadAndroidAPKWithOptionsAsync failed: %v", err)
	}
	apkPath2 := waitReady(readyCh)
	time.Sleep(40 * time.Millisecond)

	if got := atomic.LoadInt32(&hits); got != 2 {
		t.Fatalf("expected 2 HTTP hits after force=true re-download, got %d", got)
	}
	raw2, err := os.ReadFile(apkPath2)
	if err != nil || string(raw2) != string(apkV2) {
		t.Fatalf("expected forced download to replace APK with v2 payload, got %q err=%v", string(raw2), err)
	}
	snap2 := mgr.Snapshot("v1.3.1", OTAStatusInfo{}, "")
	if !snap2.AndroidCached || snap2.AndroidCachedSize != int64(len(apkV2)) {
		t.Fatalf("expected Snapshot updated to v2 cached size=%d, got cached=%v size=%d", len(apkV2), snap2.AndroidCached, snap2.AndroidCachedSize)
	}

	// 5. Corrupting cached APK on disk must invalidate Snapshot().AndroidCached
	_ = os.WriteFile(apkPath, []byte("corrupted-apk-data"), 0644)
	snapBad := mgr.Snapshot("v1.3.1", OTAStatusInfo{}, "")
	if snapBad.AndroidCached || snapBad.AndroidCachedSize != 0 {
		t.Fatalf("expected corrupted APK cache invalidated in Snapshot, got cached=%v size=%d", snapBad.AndroidCached, snapBad.AndroidCachedSize)
	}
}

func TestUpdateSnapshotSameOrNewerLocalAndMobileFilter(t *testing.T) {
	tmp := t.TempDir()
	mgr := NewUpdateManager(filepath.Join(tmp, "cfg.json"), filepath.Join(tmp, "fw"), filepath.Join(tmp, "upd"))
	mgr.mu.Lock()
	mgr.manifest = &UpdateManifest{
		Schema: 1,
		Toolbox: ToolboxUpdateInfo{
			Version: "v1.4.1",
			Asset:   "ArkEPass-Flasher-v1.4.1.zip",
		},
		Android: AndroidUpdateInfo{
			Version: "v1.4.1",
			Asset:   "ArkEPass-Android-v1.4.1.apk",
		},
		Firmware: FirmwareUpdateInfo{
			Version: "v1.4.1",
			Variants: []FirmwareVariantManifest{
				{ID: "standard", Label: "Standard", FWTag: "ArkEPass-RTOS-v1.4.1"},
				{ID: "lite", Label: "Lite", FWTag: "ArkEPass-Lite-v1.4.1"},
			},
		},
	}
	mgr.mu.Unlock()

	// Equal local version must never report update available
	snapEq := mgr.Snapshot("v1.4.1", OTAStatusInfo{}, "")
	if snapEq.ToolboxUpdateAvail || snapEq.AndroidUpdateAvail {
		t.Fatalf("equal version must not report app update available: tb=%v and=%v", snapEq.ToolboxUpdateAvail, snapEq.AndroidUpdateAvail)
	}
	if len(snapEq.FirmwareVariants) != 2 {
		t.Fatalf("desktop snapshot should retain both standard and lite variants, got %d", len(snapEq.FirmwareVariants))
	}

	// Higher local version must never report update available
	snapHigher := mgr.Snapshot("v1.4.2", OTAStatusInfo{}, "")
	if snapHigher.ToolboxUpdateAvail || snapHigher.AndroidUpdateAvail {
		t.Fatalf("higher local version must not report app update available: tb=%v and=%v", snapHigher.ToolboxUpdateAvail, snapHigher.AndroidUpdateAvail)
	}

	// Mobile mode must filter out Lite variant and keep only Standard
	snapMob := mgr.SnapshotWithOptions("v1.4.1", OTAStatusInfo{}, "", true)
	if len(snapMob.FirmwareVariants) != 1 || snapMob.FirmwareVariants[0].ID != "standard" {
		t.Fatalf("mobile snapshot must keep only standard variant, got %+v", snapMob.FirmwareVariants)
	}
}

func TestOfficialHubPresetPriorityAndGitHubFallback(t *testing.T) {
	// 1. Builtin presets must put official_hub first, exclude deprecated ghfast.top, and DefaultUpdaterConfig must default to it.
	presets := BuiltinMirrorPresets()
	if len(presets) < 3 || presets[0].ID != "official_hub" || presets[0].Prefix != DefaultOfficialHubURL {
		t.Fatalf("expected official_hub first in BuiltinMirrorPresets, got %+v", presets)
	}
	for _, p := range presets {
		if strings.Contains(strings.ToLower(p.Prefix), "ghfast.top") || strings.EqualFold(p.ID, "ghfast") {
			t.Fatalf("deprecated ghfast.top must not appear in BuiltinMirrorPresets: %+v", p)
		}
	}
	defCfg := DefaultUpdaterConfig()
	if defCfg.MirrorPrefix != DefaultOfficialHubURL {
		t.Fatalf("expected DefaultUpdaterConfig().MirrorPrefix=%q, got %q", DefaultOfficialHubURL, defCfg.MirrorPrefix)
	}
	if !IsHubMirror(DefaultOfficialHubURL) || IsHubMirror("https://ghfast.top/") || IsHubMirror("https://gh-proxy.com/") {
		t.Fatalf("IsHubMirror classification mismatch")
	}
	// ApplyMirrorURL must not prepend Hub URL or rewrite non-GitHub Server B direct URLs.
	ghURL := "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases/download/v1.5.0/a.epu"
	if got := ApplyMirrorURL(ghURL, DefaultOfficialHubURL); got != ghURL {
		t.Fatalf("ApplyMirrorURL should not prefix hub URL: got %q", got)
	}
	assetURL := "https://assets.example.com/files/operators/packs/amiya.zip"
	if got := ApplyMirrorURL(assetURL, "https://ghfast.top/"); got != assetURL {
		t.Fatalf("ApplyMirrorURL must leave Server B URL untouched: got %q", got)
	}

	// 2. Hub reachable: FetchUpdateManifest prefers Hub /api/v1/update-manifest.json over GitHub.
	var hubHits, ghHits atomic.Int32
	hubSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/v1/update-manifest.json" {
			hubHits.Add(1)
			_ = json.NewEncoder(w).Encode(UpdateManifest{
				Schema: 1,
				Toolbox: ToolboxUpdateInfo{
					Version: "v1.5.9-hub",
					Asset:   "ArkEPass-Desktop-Win64-v1.5.9.zip",
					URL:     "https://hub.example.com/files/firmware/v1.5.9/ArkEPass-Desktop-Win64-v1.5.9.zip",
				},
				Firmware: FirmwareUpdateInfo{Version: "v1.5.9-hub"},
			})
			return
		}
		http.NotFound(w, r)
	}))
	defer hubSrv.Close()

	ghSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, "/releases/latest/download/update-manifest.json") {
			ghHits.Add(1)
			_ = json.NewEncoder(w).Encode(UpdateManifest{
				Schema:   1,
				Toolbox:  ToolboxUpdateInfo{Version: "v1.5.8-gh"},
				Firmware: FirmwareUpdateInfo{Version: "v1.5.8-gh"},
			})
			return
		}
		http.NotFound(w, r)
	}))
	defer ghSrv.Close()

	cfg := UpdaterConfig{Repo: "Owner/Repo", MirrorPrefix: hubSrv.URL}
	m, err := FetchUpdateManifest(hubSrv.Client(), cfg, ghSrv.URL, ghSrv.URL)
	if err != nil {
		t.Fatalf("FetchUpdateManifest(hub) failed: %v", err)
	}
	if m.Firmware.Version != "v1.5.9-hub" || hubHits.Load() != 1 || ghHits.Load() != 0 {
		t.Fatalf("expected Hub manifest without GitHub call, got ver=%q hubHits=%d ghHits=%d",
			m.Firmware.Version, hubHits.Load(), ghHits.Load())
	}

	// 3. Hub unreachable (HTTP 503): seamlessly falls back to GitHub with zero error.
	deadHub := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "unavailable", http.StatusServiceUnavailable)
	}))
	defer deadHub.Close()

	cfgFallback := UpdaterConfig{Repo: "Owner/Repo", MirrorPrefix: deadHub.URL}
	m2, err := FetchUpdateManifest(ghSrv.Client(), cfgFallback, ghSrv.URL, ghSrv.URL)
	if err != nil {
		t.Fatalf("FetchUpdateManifest fallback failed: %v", err)
	}
	if m2.Firmware.Version != "v1.5.8-gh" || ghHits.Load() != 1 {
		t.Fatalf("expected fallback to GitHub manifest, got ver=%q ghHits=%d", m2.Firmware.Version, ghHits.Load())
	}
}

func TestLoadUpdaterConfigMigratesLegacyGhfastToOfficialHub(t *testing.T) {
	cfgPath := filepath.Join(t.TempDir(), "updater_config.json")
	legacyJSON := `{"repo":"Rafael-Ikaros/ArkEpass-RTOS","mirror_prefix":"https://ghfast.top/","auto_check":true}`
	if err := os.WriteFile(cfgPath, []byte(legacyJSON), 0o644); err != nil {
		t.Fatalf("write legacy config: %v", err)
	}
	got := LoadUpdaterConfig(cfgPath)
	if got.MirrorPrefix != DefaultOfficialHubURL {
		t.Fatalf("expected legacy ghfast.top migrated to %q, got %q", DefaultOfficialHubURL, got.MirrorPrefix)
	}

	// Non-ghfast persisted configs (e.g. direct "" or gh-proxy.com) must remain intact.
	directPath := filepath.Join(t.TempDir(), "updater_config_direct.json")
	if err := os.WriteFile(directPath, []byte(`{"repo":"Rafael-Ikaros/ArkEpass-RTOS","mirror_prefix":""}`), 0o644); err != nil {
		t.Fatalf("write direct config: %v", err)
	}
	gotDirect := LoadUpdaterConfig(directPath)
	if gotDirect.MirrorPrefix != "" {
		t.Fatalf("expected direct mirror_prefix preserved, got %q", gotDirect.MirrorPrefix)
	}
}
