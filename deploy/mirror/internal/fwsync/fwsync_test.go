package fwsync

import (
	"archive/zip"
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func makeBundleZip(t *testing.T, entries map[string][]byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for name, content := range entries {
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

func TestFirmwareSyncRetainTwoPruneOldAndExtractBundle(t *testing.T) {
	epuBytes := []byte("ARKEPASS-EPU-V152-STANDARD-BINARY-CONTENT")
	sdBytes := []byte("ARKEPASS-SDCARD-IMG-ZIP-V152")
	bundleBytes := makeBundleZip(t, map[string][]byte{
		"firmware/epass-universal.epu":  epuBytes,
		"firmware/epass-sdcard.img.zip": sdBytes,
	})
	apkBytes := []byte("APK-CONTENT-V152")
	toolboxBytes := []byte("TOOLBOX-ZIP-V152")
	v151EpuBytes := []byte("ARKEPASS-EPU-V151")

	epuSHA := storeutil.SHA256Bytes(epuBytes)
	sdSHA := storeutil.SHA256Bytes(sdBytes)
	bundleSHA := storeutil.SHA256Bytes(bundleBytes)
	apkSHA := storeutil.SHA256Bytes(apkBytes)
	toolboxSHA := storeutil.SHA256Bytes(toolboxBytes)
	v151EpuSHA := storeutil.SHA256Bytes(v151EpuBytes)

	upstreamManifest := UpdateManifest{
		Schema:      1,
		PublishedAt: "2026-12-29T10:00:00Z",
		ReleaseURL:  "https://github.com/test/repo/releases/tag/v1.5.2",
		Toolbox: ToolboxUpdateInfo{
			Version: "v1.5.2",
			Asset:   "ArkEPass-Desktop-Win64-v1.5.2.zip",
			URL:     "https://github.com/test/repo/releases/download/v1.5.2/ArkEPass-Desktop-Win64-v1.5.2.zip",
		},
		Android: AndroidUpdateInfo{
			Version:     "v1.5.2",
			VersionCode: 152,
			Asset:       "ArkEPass-Android-v1.5.2.apk",
			URL:         "https://github.com/test/repo/releases/download/v1.5.2/ArkEPass-Android-v1.5.2.apk",
		},
		Firmware: FirmwareUpdateInfo{
			Version: "v1.5.2",
			Notes:   "Release v1.5.2",
			Variants: []FirmwareVariantManifest{
				{
					ID:    "standard",
					Label: "Standard",
					FWTag: "ArkEPass-RTOS-v1.5.2",
					Bundle: &AssetInfo{
						Name: "ArkEPass-RTOS-v1.5.2-firmware.zip",
						URL:  "https://github.com/test/repo/releases/download/v1.5.2/ArkEPass-RTOS-v1.5.2-firmware.zip",
					},
				},
			},
		},
	}
	upstreamManifestBytes, _ := json.Marshal(upstreamManifest)
	sha256Sums := fmt.Sprintf(
		"%s  ArkEPass-RTOS-v1.5.2-firmware.zip\n%s  ArkEPass-Android-v1.5.2.apk\n%s  ArkEPass-Desktop-Win64-v1.5.2.zip\n",
		bundleSHA, apkSHA, toolboxSHA,
	)

	var srvURL string
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/repos/test/repo/releases":
			rels := []map[string]any{
				{"tag_name": "v1.6.0-draft", "draft": true, "prerelease": false},
				{"tag_name": "v1.6.0-rc1", "draft": false, "prerelease": true},
				{"tag_name": "operator-packs-202612", "draft": false, "prerelease": false},
				{"tag_name": "app-packs-202612", "draft": false, "prerelease": false},
				{
					"tag_name":     "v1.5.2",
					"name":         "v1.5.2",
					"html_url":     "https://github.com/test/repo/releases/tag/v1.5.2",
					"published_at": "2026-12-29T10:00:00Z",
					"body":         "Release v1.5.2",
					"assets": []map[string]any{
						{"name": "SHA256SUMS", "size": len(sha256Sums), "browser_download_url": srvURL + "/dl/v1.5.2/SHA256SUMS"},
						{"name": "update-manifest.json", "size": len(upstreamManifestBytes), "browser_download_url": srvURL + "/dl/v1.5.2/update-manifest.json"},
						{"name": "ArkEPass-RTOS-v1.5.2-firmware.zip", "size": len(bundleBytes), "browser_download_url": srvURL + "/dl/v1.5.2/ArkEPass-RTOS-v1.5.2-firmware.zip"},
						{"name": "ArkEPass-Android-v1.5.2.apk", "size": len(apkBytes), "browser_download_url": srvURL + "/dl/v1.5.2/ArkEPass-Android-v1.5.2.apk"},
						{"name": "ArkEPass-Desktop-Win64-v1.5.2.zip", "size": len(toolboxBytes), "browser_download_url": srvURL + "/dl/v1.5.2/ArkEPass-Desktop-Win64-v1.5.2.zip"},
					},
				},
				{
					"tag_name":     "v1.5.1",
					"name":         "v1.5.1",
					"html_url":     "https://github.com/test/repo/releases/tag/v1.5.1",
					"published_at": "2026-12-20T10:00:00Z",
					"body":         "Release v1.5.1",
					"assets": []map[string]any{
						{"name": "epass-universal.epu", "size": len(v151EpuBytes), "browser_download_url": srvURL + "/dl/v1.5.1/epass-universal.epu"},
					},
				},
				{
					"tag_name":     "v1.5.0",
					"name":         "v1.5.0",
					"html_url":     "https://github.com/test/repo/releases/tag/v1.5.0",
					"published_at": "2026-12-10T10:00:00Z",
					"assets":       []map[string]any{},
				},
			}
			_ = json.NewEncoder(w).Encode(rels)
		case "/dl/v1.5.2/SHA256SUMS":
			_, _ = w.Write([]byte(sha256Sums))
		case "/dl/v1.5.2/update-manifest.json":
			_, _ = w.Write(upstreamManifestBytes)
		case "/dl/v1.5.2/ArkEPass-RTOS-v1.5.2-firmware.zip":
			_, _ = w.Write(bundleBytes)
		case "/dl/v1.5.2/ArkEPass-Android-v1.5.2.apk":
			_, _ = w.Write(apkBytes)
		case "/dl/v1.5.2/ArkEPass-Desktop-Win64-v1.5.2.zip":
			_, _ = w.Write(toolboxBytes)
		case "/dl/v1.5.1/epass-universal.epu":
			_, _ = w.Write(v151EpuBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	srvURL = srv.URL

	dataDir := t.TempDir()
	// Pre-create an obsolete version directory to verify pruning.
	oldDir := filepath.Join(dataDir, "firmware", "v1.4.9")
	if err := os.MkdirAll(oldDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(oldDir, "stale.epu"), []byte("old"), 0o644); err != nil {
		t.Fatal(err)
	}

	syncer := New(Options{
		DataDir:        dataDir,
		GitHubRepo:     "test/repo",
		GitHubAPIBase:  srv.URL,
		HubPublicURL:   "https://hub.example.com",
		RetainVersions: 2,
		HTTPClient:     srv.Client(),
	})

	if err := syncer.Sync(context.Background()); err != nil {
		t.Fatalf("Sync failed: %v", err)
	}

	// Verify old v1.4.9 directory was pruned and v1.5.0 was never kept.
	if _, err := os.Stat(oldDir); !os.IsNotExist(err) {
		t.Fatalf("expected v1.4.9 directory to be pruned")
	}
	if _, err := os.Stat(filepath.Join(dataDir, "firmware", "v1.5.0")); !os.IsNotExist(err) {
		t.Fatalf("expected v1.5.0 not to be retained when FW_RETAIN_VERSIONS=2")
	}

	// Verify GET /api/v1/update-manifest.json
	req := httptest.NewRequest(http.MethodGet, "/api/v1/update-manifest.json", nil)
	rec := httptest.NewRecorder()
	syncer.HandleManifest(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("manifest HTTP %d: %s", rec.Code, rec.Body.String())
	}
	var gotManifest UpdateManifest
	if err := json.Unmarshal(rec.Body.Bytes(), &gotManifest); err != nil {
		t.Fatalf("decode manifest: %v", err)
	}
	if gotManifest.Schema != 1 {
		t.Fatalf("expected schema=1, got %d", gotManifest.Schema)
	}
	if gotManifest.Toolbox.URL != "https://hub.example.com/files/firmware/v1.5.2/ArkEPass-Desktop-Win64-v1.5.2.zip" {
		t.Fatalf("unexpected toolbox URL: %s", gotManifest.Toolbox.URL)
	}
	if gotManifest.Android.URL != "https://hub.example.com/files/firmware/v1.5.2/ArkEPass-Android-v1.5.2.apk" || gotManifest.Android.SHA256 != apkSHA {
		t.Fatalf("unexpected android info: %+v", gotManifest.Android)
	}
	if len(gotManifest.Firmware.Variants) != 1 {
		t.Fatalf("expected 1 variant, got %d", len(gotManifest.Firmware.Variants))
	}
	v := gotManifest.Firmware.Variants[0]
	if v.EPU == nil || v.EPU.SHA256 != epuSHA || v.EPU.URL != "https://hub.example.com/files/firmware/v1.5.2/epass-universal.epu" {
		t.Fatalf("expected extracted EPU with valid sha256 and hub URL, got %+v", v.EPU)
	}
	if v.SDCard == nil || v.SDCard.SHA256 != sdSHA || v.SDCard.URL != "https://hub.example.com/files/firmware/v1.5.2/epass-sdcard.img.zip" {
		t.Fatalf("expected extracted SDCard with valid sha256 and hub URL, got %+v", v.SDCard)
	}

	// Verify GET /api/v1/releases.json retains 2 official releases.
	relReq := httptest.NewRequest(http.MethodGet, "/api/v1/releases.json", nil)
	relRec := httptest.NewRecorder()
	syncer.HandleReleases(relRec, relReq)
	if relRec.Code != http.StatusOK {
		t.Fatalf("releases HTTP %d", relRec.Code)
	}
	var gotRel ReleasesIndex
	if err := json.Unmarshal(relRec.Body.Bytes(), &gotRel); err != nil {
		t.Fatalf("decode releases: %v", err)
	}
	if len(gotRel.Releases) != 2 || gotRel.Releases[0].Tag != "v1.5.2" || gotRel.Releases[1].Tag != "v1.5.1" {
		t.Fatalf("unexpected retained releases: %+v", gotRel.Releases)
	}
	if gotRel.Releases[1].Files[0].SHA256 != v151EpuSHA {
		t.Fatalf("unexpected v1.5.1 epu sha256: %+v", gotRel.Releases[1].Files)
	}

	// Verify static firmware download supports ETag, Accept-Ranges, CORS, and Range requests.
	fileReq := httptest.NewRequest(http.MethodGet, "/files/firmware/v1.5.2/epass-universal.epu", nil)
	fileReq.Header.Set("Range", "bytes=0-7")
	fileRec := httptest.NewRecorder()
	syncer.HandleFile(fileRec, fileReq)
	if fileRec.Code != http.StatusPartialContent {
		t.Fatalf("expected 206 Partial Content, got %d", fileRec.Code)
	}
	if fileRec.Body.String() != "ARKEPASS" {
		t.Fatalf("unexpected range body: %q", fileRec.Body.String())
	}
	if fileRec.Header().Get("Access-Control-Allow-Origin") != "*" {
		t.Fatalf("missing CORS header")
	}
	if !strings.Contains(fileRec.Header().Get("ETag"), epuSHA) {
		t.Fatalf("expected ETag containing %s, got %q", epuSHA, fileRec.Header().Get("ETag"))
	}
	if fileRec.Header().Get("Accept-Ranges") != "bytes" {
		t.Fatalf("expected Accept-Ranges: bytes")
	}
}
