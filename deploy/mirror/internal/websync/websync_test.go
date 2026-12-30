package websync

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"
)

func TestWebSyncIncrementalUpdateDeleteAndFallbackRetention(t *testing.T) {
	var mu sync.RWMutex
	treeFiles := map[string]struct {
		sha  string
		body []byte
	}{
		"web/index.html":             {sha: "sha-idx-v1", body: []byte("<html>v1</html>")},
		"web/app.js":                 {sha: "sha-app-v1", body: []byte("console.log('v1');")},
		"web/style.css":              {sha: "sha-css-v1", body: []byte("body{color:red}")},
		"web/assets/qq_group_qr.jpg": {sha: "sha-qr-v1", body: []byte("JPEG-QR-BYTES")},
		"web/legacy.js":              {sha: "sha-old-v1", body: []byte("legacy()")},
	}
	var failAPI atomic.Bool
	downloads := make(map[string]int)
	var dlMu sync.Mutex

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/repos/test/repo/git/trees/main" {
			if failAPI.Load() {
				http.Error(w, "rate limit exceeded", http.StatusForbidden)
				return
			}
			mu.RLock()
			var entries []gitTreeEntry
			entries = append(entries, gitTreeEntry{Path: "README.md", Type: "blob", SHA: "sha-readme"})
			entries = append(entries, gitTreeEntry{Path: "web", Type: "tree", SHA: "sha-web-dir"})
			for p, meta := range treeFiles {
				entries = append(entries, gitTreeEntry{Path: p, Type: "blob", SHA: meta.sha})
			}
			mu.RUnlock()
			_ = json.NewEncoder(w).Encode(gitTreeResponse{SHA: "tree-1", Tree: entries})
			return
		}
		const rawPrefix = "/test/repo/main/"
		if len(r.URL.Path) > len(rawPrefix) && r.URL.Path[:len(rawPrefix)] == rawPrefix {
			rel := r.URL.Path[len(rawPrefix):]
			mu.RLock()
			meta, ok := treeFiles[rel]
			mu.RUnlock()
			if !ok {
				http.NotFound(w, r)
				return
			}
			dlMu.Lock()
			downloads[rel]++
			dlMu.Unlock()
			_, _ = w.Write(meta.body)
			return
		}
		http.NotFound(w, r)
	}))
	defer srv.Close()

	fallbackDir := t.TempDir()
	if err := os.WriteFile(filepath.Join(fallbackDir, "index.html"), []byte("<html>fallback</html>"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(fallbackDir, "app.js"), []byte("console.log('fallback');"), 0o644); err != nil {
		t.Fatal(err)
	}

	dataDir := t.TempDir()
	syncer := New(Options{
		DataDir:       dataDir,
		FallbackDir:   fallbackDir,
		GitHubRepo:    "test/repo",
		GitHubAPIBase: srv.URL,
		GitHubRawBase: srv.URL,
		WebBranch:     "main",
		WebSubdir:     "web",
		HTTPClient:    srv.Client(),
	})

	// Before first sync: serves from FallbackDir with proper headers.
	if st := syncer.Status(); st.Source != "fallback" {
		t.Fatalf("expected initial source=fallback, got %+v", st)
	}
	fbRec := httptest.NewRecorder()
	syncer.HandleWeb(fbRec, httptest.NewRequest(http.MethodGet, "/", nil))
	if fbRec.Code != http.StatusOK || fbRec.Body.String() != "<html>fallback</html>" {
		t.Fatalf("expected fallback index.html, got HTTP %d body=%q", fbRec.Code, fbRec.Body.String())
	}
	if fbRec.Header().Get("Cache-Control") != "no-cache" {
		t.Fatalf("expected no-cache for index.html, got %q", fbRec.Header().Get("Cache-Control"))
	}
	if fbRec.Header().Get("X-Content-Type-Options") != "nosniff" ||
		fbRec.Header().Get("Referrer-Policy") != "strict-origin-when-cross-origin" {
		t.Fatalf("missing security headers: %+v", fbRec.Header())
	}

	// 1. Initial sync downloads all 5 web files.
	if err := syncer.Sync(context.Background()); err != nil {
		t.Fatalf("first sync failed: %v", err)
	}
	st1 := syncer.Status()
	if st1.Source != "synced" || st1.FileCount != 5 || st1.LastError != "" || st1.Branch != "main" {
		t.Fatalf("unexpected status after first sync: %+v", st1)
	}
	dlMu.Lock()
	if downloads["web/index.html"] != 1 || downloads["web/app.js"] != 1 || downloads["web/assets/qq_group_qr.jpg"] != 1 {
		t.Fatalf("unexpected first-sync download counts: %+v", downloads)
	}
	dlMu.Unlock()

	// Verify served files & cache headers (HTML/JS/CSS -> no-cache, assets -> max-age=3600).
	recIdx := httptest.NewRecorder()
	syncer.HandleWeb(recIdx, httptest.NewRequest(http.MethodGet, "/", nil))
	if recIdx.Code != http.StatusOK || recIdx.Body.String() != "<html>v1</html>" || recIdx.Header().Get("Cache-Control") != "no-cache" {
		t.Fatalf("unexpected synced index response: HTTP %d cc=%q body=%q", recIdx.Code, recIdx.Header().Get("Cache-Control"), recIdx.Body.String())
	}
	recJS := httptest.NewRecorder()
	syncer.HandleWeb(recJS, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if recJS.Code != http.StatusOK || recJS.Body.String() != "console.log('v1');" || recJS.Header().Get("Cache-Control") != "no-cache" {
		t.Fatalf("unexpected synced app.js response: HTTP %d cc=%q", recJS.Code, recJS.Header().Get("Cache-Control"))
	}
	recQR := httptest.NewRecorder()
	syncer.HandleWeb(recQR, httptest.NewRequest(http.MethodGet, "/assets/qq_group_qr.jpg", nil))
	if recQR.Code != http.StatusOK || recQR.Body.String() != "JPEG-QR-BYTES" || recQR.Header().Get("Cache-Control") != "public, max-age=3600" {
		t.Fatalf("unexpected synced asset response: HTTP %d cc=%q body=%q", recQR.Code, recQR.Header().Get("Cache-Control"), recQR.Body.String())
	}
	// Path traversal blocked.
	recTrav := httptest.NewRecorder()
	syncer.HandleWeb(recTrav, httptest.NewRequest(http.MethodGet, "/../.manifest.json", nil))
	if recTrav.Code != http.StatusNotFound {
		t.Fatalf("expected 404 for path traversal, got %d", recTrav.Code)
	}

	// 2. Second sync with no changes -> zero downloads!
	if err := syncer.Sync(context.Background()); err != nil {
		t.Fatalf("second sync failed: %v", err)
	}
	dlMu.Lock()
	for p, cnt := range downloads {
		if cnt != 1 {
			t.Fatalf("expected zero re-downloads on unchanged sync, %s downloaded %d times", p, cnt)
		}
	}
	dlMu.Unlock()

	// 3. Single file update (app.js) + remove legacy.js -> only app.js downloaded, legacy.js deleted.
	mu.Lock()
	treeFiles["web/app.js"] = struct {
		sha  string
		body []byte
	}{sha: "sha-app-v2", body: []byte("console.log('v2');")}
	delete(treeFiles, "web/legacy.js")
	mu.Unlock()

	if err := syncer.Sync(context.Background()); err != nil {
		t.Fatalf("third sync failed: %v", err)
	}
	st3 := syncer.Status()
	if st3.FileCount != 4 || st3.Source != "synced" {
		t.Fatalf("expected 4 files after deletion, got %+v", st3)
	}
	dlMu.Lock()
	if downloads["web/app.js"] != 2 || downloads["web/index.html"] != 1 || downloads["web/style.css"] != 1 {
		t.Fatalf("expected only app.js re-downloaded, got %+v", downloads)
	}
	dlMu.Unlock()

	recJS2 := httptest.NewRecorder()
	syncer.HandleWeb(recJS2, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if recJS2.Code != http.StatusOK || recJS2.Body.String() != "console.log('v2');" {
		t.Fatalf("expected updated app.js v2, got HTTP %d body=%q", recJS2.Code, recJS2.Body.String())
	}
	recOld := httptest.NewRecorder()
	syncer.HandleWeb(recOld, httptest.NewRequest(http.MethodGet, "/legacy.js", nil))
	if recOld.Code != http.StatusNotFound {
		t.Fatalf("expected removed legacy.js to return 404, got %d", recOld.Code)
	}

	// 4. API failure keeps existing synced site online untouched!
	failAPI.Store(true)
	if err := syncer.Sync(context.Background()); err == nil {
		t.Fatalf("expected error when GitHub API fails")
	}
	stErr := syncer.Status()
	if stErr.Source != "synced" || stErr.LastError == "" {
		t.Fatalf("expected source=synced with recorded lastError on API failure, got %+v", stErr)
	}
	recStillLive := httptest.NewRecorder()
	syncer.HandleWeb(recStillLive, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if recStillLive.Code != http.StatusOK || recStillLive.Body.String() != "console.log('v2');" {
		t.Fatalf("expected existing synced site preserved on API outage, got HTTP %d body=%q", recStillLive.Code, recStillLive.Body.String())
	}
}
