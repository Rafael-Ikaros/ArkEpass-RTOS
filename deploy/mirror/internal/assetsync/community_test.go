package assetsync

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func TestCommunityPublishTranscodeOrphanProtectionAndDelete(t *testing.T) {
	upstreamOp := []byte("UPSTREAM-OFFICIAL-AMIYA-ZIP")
	communityRaw := []byte("COMMUNITY-HEVC-OPERATOR-ZIP-RAW")
	communityTranscoded := []byte("COMMUNITY-H264-TRANSCODED-ZIP")
	communityTheme := []byte("COMMUNITY-THEME-PACK-ZIP")

	var srvURL string
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			// Upstream index intentionally does NOT contain community/lappland_user.zip.
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"operators": []map[string]any{
					{
						"id":           "amiya",
						"pack_path":    "packs/amiya.zip",
						"download_url": srvURL + "/upstream/amiya.zip",
						"sha256":       storeutil.SHA256Bytes(upstreamOp),
						"size":         len(upstreamOp),
					},
				},
			})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "apps": []any{}})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "themes": []any{}})
		case "/upstream/amiya.zip":
			_, _ = w.Write(upstreamOp)
		default:
			http.NotFound(w, r)
		}
	}))
	defer upstreamSrv.Close()
	srvURL = upstreamSrv.URL

	var transcodeCalls atomic.Int32
	mockTranscode := func(ctx context.Context, zipPath string) (bool, int64, string, []string, error) {
		transcodeCalls.Add(1)
		switch filepath.Base(zipPath) {
		case "lappland_user.zip":
			if err := storeutil.AtomicWriteFile(zipPath, communityTranscoded, 0o644); err != nil {
				return false, 0, "", nil, err
			}
			return true, int64(len(communityTranscoded)), storeutil.SHA256Bytes(communityTranscoded), []string{"hevc"}, nil
		case "broken_user.zip":
			return false, 0, "", []string{"hevc"}, errors.New("simulated ffmpeg error")
		default:
			sz, sha, err := storeutil.SHA256File(zipPath)
			return false, sz, sha, []string{"h264"}, err
		}
	}

	dataDir := t.TempDir()
	token := "community-internal-secret"
	node := New(context.Background(), Options{
		DataDir:              dataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        upstreamSrv.URL,
		InternalSyncToken:    token,
		SyncConcurrency:      2,
		AutoTranscodeHEVC:    true,
		TranscodeConcurrency: 1,
		TranscodeZipFn:       mockTranscode,
		HTTPClient:           upstreamSrv.Client(),
	})

	mux := http.NewServeMux()
	node.Register(mux)

	// 1. Unauthorized requests to publish & delete must return 401.
	for _, tc := range []struct {
		method string
		url    string
	}{
		{http.MethodPost, "/internal/community/publish?store=operators&rel_path=community/lappland_user.zip"},
		{http.MethodDelete, "/internal/community/asset?store=operators&rel_path=community/lappland_user.zip"},
	} {
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(tc.method, tc.url, bytes.NewReader(communityRaw)))
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("%s %s without token: want 401, got %d", tc.method, tc.url, rec.Code)
		}
	}

	// 2. Invalid store or non-community/ or non-.zip rel_path must return 400.
	badCases := []struct {
		method string
		url    string
	}{
		{http.MethodPost, "/internal/community/publish?store=apps&rel_path=community/foo.zip"},
		{http.MethodPost, "/internal/community/publish?store=operators&rel_path=packs/amiya.zip"},
		{http.MethodPost, "/internal/community/publish?store=operators&rel_path=../evil.zip"},
		{http.MethodPost, "/internal/community/publish?store=operators&rel_path=community/foo.bin"},
		{http.MethodDelete, "/internal/community/asset?store=apps&rel_path=community/foo.zip"},
		{http.MethodDelete, "/internal/community/asset?store=operators&rel_path=packs/amiya.zip"},
	}
	for _, tc := range badCases {
		req := httptest.NewRequest(tc.method, tc.url, bytes.NewReader(communityRaw))
		req.Header.Set("Authorization", "Bearer "+token)
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		if rec.Code != http.StatusBadRequest {
			t.Fatalf("%s %s: want 400, got %d (%s)", tc.method, tc.url, rec.Code, rec.Body.String())
		}
	}

	// 3. Publish community operator zip -> triggers TranscodeZipFn, returns new size/sha256, serves 200 OK.
	pubReq := httptest.NewRequest(
		http.MethodPost,
		"/internal/community/publish?store=operators&rel_path=community/lappland_user.zip",
		bytes.NewReader(communityRaw),
	)
	pubReq.Header.Set("Authorization", "Bearer "+token)
	pubRec := httptest.NewRecorder()
	mux.ServeHTTP(pubRec, pubReq)
	if pubRec.Code != http.StatusOK {
		t.Fatalf("publish operator failed: HTTP %d body=%s", pubRec.Code, pubRec.Body.String())
	}
	var pubResp struct {
		OK           bool     `json:"ok"`
		Store        string   `json:"store"`
		RelPath      string   `json:"rel_path"`
		ServedSize   int64    `json:"served_size"`
		ServedSHA256 string   `json:"served_sha256"`
		Transcoded   bool     `json:"transcoded"`
		Codecs       []string `json:"codecs"`
	}
	if err := json.Unmarshal(pubRec.Body.Bytes(), &pubResp); err != nil {
		t.Fatalf("decode publish resp: %v", err)
	}
	wantSHA := storeutil.SHA256Bytes(communityTranscoded)
	if !pubResp.OK || pubResp.Store != "operators" || pubResp.RelPath != "community/lappland_user.zip" ||
		!pubResp.Transcoded || pubResp.ServedSize != int64(len(communityTranscoded)) || pubResp.ServedSHA256 != wantSHA {
		t.Fatalf("unexpected publish resp: %+v", pubResp)
	}
	if transcodeCalls.Load() != 1 {
		t.Fatalf("expected 1 transcode call, got %d", transcodeCalls.Load())
	}

	// Publish a community theme zip (themes should NOT trigger operator transcode).
	thReq := httptest.NewRequest(
		http.MethodPost,
		"/internal/community/publish?store=themes&rel_path=community/user_rhine/pack.zip",
		bytes.NewReader(communityTheme),
	)
	thReq.Header.Set("Authorization", "Bearer "+token)
	thRec := httptest.NewRecorder()
	mux.ServeHTTP(thRec, thReq)
	if thRec.Code != http.StatusOK {
		t.Fatalf("publish theme failed: HTTP %d body=%s", thRec.Code, thRec.Body.String())
	}
	if transcodeCalls.Load() != 1 {
		t.Fatalf("publishing theme should not invoke transcode, got %d", transcodeCalls.Load())
	}

	// Publish a broken operator zip -> transcode fails, original file is preserved and transcode_error returned.
	brkReq := httptest.NewRequest(
		http.MethodPost,
		"/internal/community/publish?store=operators&rel_path=community/broken_user.zip",
		bytes.NewReader(communityRaw),
	)
	brkReq.Header.Set("Authorization", "Bearer "+token)
	brkRec := httptest.NewRecorder()
	mux.ServeHTTP(brkRec, brkReq)
	if brkRec.Code != http.StatusOK {
		t.Fatalf("publish broken operator want 200 with preserved file, got %d: %s", brkRec.Code, brkRec.Body.String())
	}
	var brkResp map[string]any
	_ = json.Unmarshal(brkRec.Body.Bytes(), &brkResp)
	if brkResp["transcode_error"] == "" || brkResp["served_sha256"] != storeutil.SHA256Bytes(communityRaw) {
		t.Fatalf("expected transcode_error & preserved original sha256, got %+v", brkResp)
	}

	// GET /files/operators/community/lappland_user.zip returns 200 OK with transcoded bytes.
	getRec := httptest.NewRecorder()
	mux.ServeHTTP(getRec, httptest.NewRequest(http.MethodGet, "/files/operators/community/lappland_user.zip", nil))
	if getRec.Code != http.StatusOK || !bytes.Equal(getRec.Body.Bytes(), communityTranscoded) {
		t.Fatalf("GET community operator failed: HTTP %d body=%q", getRec.Code, getRec.Body.String())
	}

	// Verify /internal/asset-overrides.json & Status().TranscodedCount include transcoded community operator.
	ovReq := httptest.NewRequest(http.MethodGet, "/internal/asset-overrides.json", nil)
	ovReq.Header.Set("Authorization", "Bearer "+token)
	ovRec := httptest.NewRecorder()
	mux.ServeHTTP(ovRec, ovReq)
	if ovRec.Code != http.StatusOK {
		t.Fatalf("overrides endpoint HTTP %d", ovRec.Code)
	}
	var ovResp storeutil.AssetOverridesResponse
	if err := json.Unmarshal(ovRec.Body.Bytes(), &ovResp); err != nil {
		t.Fatalf("decode overrides: %v", err)
	}
	if ov, ok := ovResp.Overrides["operators/community/lappland_user.zip"]; !ok || !ov.Transcoded || ov.ServedSHA256 != wantSHA {
		t.Fatalf("community transcoded operator missing from overrides: %+v", ovResp.Overrides)
	}
	if st := node.Status(); st.TranscodedCount != 1 {
		t.Fatalf("expected Status.TranscodedCount=1, got %d", st.TranscodedCount)
	}

	// 4. CRITICAL REGRESSION: Create an unrelated orphan file + restart Node from disk + run full upstream Sync().
	//    The unrelated orphan MUST be pruned, while community assets in community_manifest.json MUST survive!
	orphanPath := filepath.Join(dataDir, "files", "operators", "packs", "stale_orphan.zip")
	if err := os.MkdirAll(filepath.Dir(orphanPath), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(orphanPath, []byte("orphan"), 0o644); err != nil {
		t.Fatal(err)
	}

	reloadedNode := New(context.Background(), Options{
		DataDir:              dataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        upstreamSrv.URL,
		InternalSyncToken:    token,
		SyncConcurrency:      2,
		AutoTranscodeHEVC:    true,
		TranscodeConcurrency: 1,
		TranscodeZipFn:       mockTranscode,
		HTTPClient:           upstreamSrv.Client(),
	})
	rep, err := reloadedNode.Sync(context.Background())
	if err != nil {
		t.Fatalf("reloadedNode.Sync failed: %v", err)
	}
	if rep.Pruned != 1 {
		t.Fatalf("expected exactly 1 unrelated orphan pruned (community assets protected), got %+v", rep)
	}
	if _, err := os.Stat(orphanPath); !os.IsNotExist(err) {
		t.Fatalf("expected unrelated orphan file to be deleted")
	}

	reloadedMux := http.NewServeMux()
	reloadedNode.Register(reloadedMux)

	// Community operator & community theme must still be served with 200 OK after upstream Sync()!
	for _, tc := range []struct {
		url  string
		want []byte
	}{
		{"/files/operators/community/lappland_user.zip", communityTranscoded},
		{"/files/themes/community/user_rhine/pack.zip", communityTheme},
		{"/files/operators/community/broken_user.zip", communityRaw},
	} {
		rec := httptest.NewRecorder()
		reloadedMux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, tc.url, nil))
		if rec.Code != http.StatusOK || !bytes.Equal(rec.Body.Bytes(), tc.want) {
			t.Fatalf("community asset %s not preserved after Sync: HTTP %d", tc.url, rec.Code)
		}
	}
	if st := reloadedNode.Status(); st.TranscodedCount != 1 {
		t.Fatalf("expected community transcoded override preserved after Sync, got TranscodedCount=%d", st.TranscodedCount)
	}

	// 5. DELETE /internal/community/asset removes file & manifest entries, and GET returns 404.
	delReq := httptest.NewRequest(
		http.MethodDelete,
		"/internal/community/asset?store=operators&rel_path=community/lappland_user.zip",
		nil,
	)
	delReq.Header.Set("Authorization", "Bearer "+token)
	delRec := httptest.NewRecorder()
	reloadedMux.ServeHTTP(delRec, delReq)
	if delRec.Code != http.StatusOK {
		t.Fatalf("delete community asset failed: HTTP %d body=%s", delRec.Code, delRec.Body.String())
	}
	var delResp map[string]any
	_ = json.Unmarshal(delRec.Body.Bytes(), &delResp)
	if delResp["ok"] != true || delResp["deleted"] != true {
		t.Fatalf("unexpected delete response: %+v", delResp)
	}

	// Idempotent second DELETE also returns 200 OK.
	delReq2 := httptest.NewRequest(
		http.MethodDelete,
		"/internal/community/asset?store=operators&rel_path=community/lappland_user.zip",
		nil,
	)
	delReq2.Header.Set("Authorization", "Bearer "+token)
	delRec2 := httptest.NewRecorder()
	reloadedMux.ServeHTTP(delRec2, delReq2)
	if delRec2.Code != http.StatusOK {
		t.Fatalf("second idempotent delete failed: HTTP %d", delRec2.Code)
	}

	// GET after DELETE must return 404.
	afterDelRec := httptest.NewRecorder()
	reloadedMux.ServeHTTP(afterDelRec, httptest.NewRequest(http.MethodGet, "/files/operators/community/lappland_user.zip", nil))
	if afterDelRec.Code != http.StatusNotFound {
		t.Fatalf("expected 404 after DELETE, got HTTP %d", afterDelRec.Code)
	}

	// TranscodedCount & overrides must also reflect removal.
	if st := reloadedNode.Status(); st.TranscodedCount != 0 {
		t.Fatalf("expected TranscodedCount=0 after deleting transcoded community operator, got %d", st.TranscodedCount)
	}
}
