package main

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

	// 1. Single top-level folder should be stripped cleanly
	z1 := filepath.Join(tmp, "wrapped.zip")
	data1 := makeZipBytes(t, map[string][]byte{
		"lappland/epconfig.json": []byte(`{"uuid":"lappland","name":"Lappland"}`),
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
	if len(entries) != 2 {
		t.Fatalf("expected 2 entries, got %d", len(entries))
	}
	if entries[0].RelPath != "epconfig.json" || entries[1].RelPath != "loop.mp4" {
		t.Fatalf("unexpected stripped paths: %q, %q", entries[0].RelPath, entries[1].RelPath)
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
