package submissions

import (
	"archive/zip"
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/assetsync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storesync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func buildBox(boxType string, payload []byte) []byte {
	var buf bytes.Buffer
	_ = binary.Write(&buf, binary.BigEndian, uint32(8+len(payload)))
	buf.WriteString(boxType)
	buf.Write(payload)
	return buf.Bytes()
}

func makeSyntheticMP4(fourcc string, w, h uint16, profileIDC byte) []byte {
	vis := make([]byte, 78)
	binary.BigEndian.PutUint16(vis[6:8], 1)
	binary.BigEndian.PutUint16(vis[24:26], w)
	binary.BigEndian.PutUint16(vis[26:28], h)
	var payload []byte
	payload = append(payload, vis...)
	if profileIDC > 0 {
		payload = append(payload, buildBox("avcC", []byte{1, profileIDC, 0, 41, 0xff, 0xe1})...)
	}
	stsdPl := make([]byte, 8)
	binary.BigEndian.PutUint32(stsdPl[4:8], 1)
	stsdPl = append(stsdPl, buildBox(fourcc, payload)...)
	moov := buildBox("moov", buildBox("trak", buildBox("mdia", buildBox("minf", buildBox("stbl", buildBox("stsd", stsdPl))))))
	return append(buildBox("ftyp", []byte("isom\x00\x00\x02\x00isommp41")), moov...)
}

func makeZip(t *testing.T, files map[string][]byte) []byte {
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

var tinyPNG = []byte{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52}

func postMultipartSubmission(t *testing.T, h http.HandlerFunc, fields map[string]string, fileName string, fileBytes []byte, previewBytes []byte, ip string) *httptest.ResponseRecorder {
	t.Helper()
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	for k, v := range fields {
		if err := mw.WriteField(k, v); err != nil {
			t.Fatal(err)
		}
	}
	if fileName != "" {
		fw, err := mw.CreateFormFile("file", fileName)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := fw.Write(fileBytes); err != nil {
			t.Fatal(err)
		}
	}
	if len(previewBytes) > 0 {
		pw, err := mw.CreateFormFile("preview", "preview.png")
		if err != nil {
			t.Fatal(err)
		}
		if _, err := pw.Write(previewBytes); err != nil {
			t.Fatal(err)
		}
	}
	if err := mw.Close(); err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, "/api/v1/submissions", &body)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	if ip != "" {
		req.Header.Set("X-Forwarded-For", ip)
	}
	rec := httptest.NewRecorder()
	h(rec, req)
	return rec
}

func TestSubmissionsValidationAuthTurnstileRateLimit(t *testing.T) {
	turnstileOK := atomic.Bool{}
	turnstileOK.Store(true)
	tsSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = r.ParseForm()
		ok := turnstileOK.Load() && r.FormValue("response") == "good-turnstile-token"
		_ = json.NewEncoder(w).Encode(map[string]any{"success": ok})
	}))
	defer tsSrv.Close()

	dataDir := t.TempDir()
	st, err := OpenStore(filepath.Join(dataDir, "devices.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	now := time.Unix(1767000000, 0)
	svc := NewService(st, Options{
		DataDir:            dataDir,
		Enabled:            true,
		Passcode:           "ark-pass-2026",
		TurnstileSiteKey:   "site-key",
		TurnstileSecretKey: "secret-key",
		TurnstileVerifyURL: tsSrv.URL,
		MaxOperatorMB:      5,
		MaxThemeMB:         2,
		RatePerHour:        6,
		RateBurst:          2,
		HTTPClient:         tsSrv.Client(),
		Now:                func() time.Time { return now },
	})

	validOpZip := makeZip(t, map[string][]byte{
		"lappland/epconfig.json": []byte(`{"name":"荒芜拉普兰德","uuid":"lappland-alt","screen":"360x640"}`),
		"lappland/loop.mp4":      makeSyntheticMP4("hvc1", 720, 1280, 0),
		"lappland/preview.png":   tinyPNG,
	})

	// 1. Wrong passcode -> 403
	rec := postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "operators", "passcode": "wrong", "cf_turnstile_response": "good-turnstile-token",
	}, "op.zip", validOpZip, nil, "198.51.100.1")
	if rec.Code != http.StatusForbidden {
		t.Fatalf("wrong passcode: want 403, got %d (%s)", rec.Code, rec.Body.String())
	}

	// 2. Bad Turnstile token -> 403
	rec = postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "operators", "passcode": "ark-pass-2026", "cf_turnstile_response": "bad-token",
	}, "op.zip", validOpZip, nil, "198.51.100.2")
	if rec.Code != http.StatusForbidden {
		t.Fatalf("bad turnstile: want 403, got %d (%s)", rec.Code, rec.Body.String())
	}

	// 3. Invalid operator ZIP (missing epconfig.json) -> 400
	badOpZip := makeZip(t, map[string][]byte{"readme.txt": []byte("hello")})
	rec = postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "operators", "passcode": "ark-pass-2026", "cf_turnstile_response": "good-turnstile-token",
	}, "bad.zip", badOpZip, nil, "198.51.100.3")
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("missing epconfig: want 400, got %d (%s)", rec.Code, rec.Body.String())
	}

	// 4. Invalid theme ZIP (nested subdirectory disallowed by TPK1 flat rule) -> 400
	badThemeZip := makeZip(t, map[string][]byte{
		"theme.json":    []byte(`{"name":"BadTheme"}`),
		"sub/intro.mp4": []byte("nested"),
	})
	rec = postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "themes", "item_id": "badtheme", "passcode": "ark-pass-2026", "cf_turnstile_response": "good-turnstile-token",
	}, "theme.zip", badThemeZip, nil, "198.51.100.4")
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("nested theme zip: want 400, got %d (%s)", rec.Code, rec.Body.String())
	}

	// 5. Valid operator submission -> 201 Created, detects HEVC needs_transcode=true, auto-fills name & extracts preview.
	rec = postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "operators", "author": "Dr.Ikaros", "contact": "secret-qq@example.com",
		"passcode": "ark-pass-2026", "cf_turnstile_response": "good-turnstile-token",
	}, "op.zip", validOpZip, nil, "198.51.100.10")
	if rec.Code != http.StatusCreated {
		t.Fatalf("valid operator upload: want 201, got %d (%s)", rec.Code, rec.Body.String())
	}
	var created struct {
		OK             bool     `json:"ok"`
		ID             string   `json:"id"`
		ItemID         string   `json:"item_id"`
		Name           string   `json:"name"`
		NeedsTranscode bool     `json:"needs_transcode"`
		Codecs         []string `json:"codecs"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &created); err != nil {
		t.Fatal(err)
	}
	if !created.OK || created.ItemID != "lappland-alt" || created.Name != "荒芜拉普兰德" || !created.NeedsTranscode {
		t.Fatalf("unexpected created payload: %+v", created)
	}

	// Public status GET must sanitize submitter_ip, contact, pending_zip_path!
	stRec := httptest.NewRecorder()
	svc.HandleSubmissionByID(stRec, httptest.NewRequest(http.MethodGet, "/api/v1/submissions/"+created.ID, nil))
	if stRec.Code != http.StatusOK {
		t.Fatalf("GET public status HTTP %d", stRec.Code)
	}
	bodyStr := stRec.Body.String()
	if strings.Contains(bodyStr, "198.51.100.10") || strings.Contains(bodyStr, "secret-qq@example.com") || strings.Contains(bodyStr, "pending") && strings.Contains(bodyStr, ".zip") {
		t.Fatalf("public status leaked private fields: %s", bodyStr)
	}

	// 6. Rate limiting: 2nd request from same IP passes (burst=2), 3rd returns 429.
	validThemeZip := makeZip(t, map[string][]byte{
		"theme.json": []byte(`{"name":"星轨主题","accent":"#E6C775","is_dark":true}`),
	})
	rec2 := postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "themes", "item_id": "star_custom", "passcode": "ark-pass-2026", "cf_turnstile_response": "good-turnstile-token",
	}, "theme.zip", validThemeZip, tinyPNG, "198.51.100.10")
	if rec2.Code != http.StatusCreated {
		t.Fatalf("2nd burst request: want 201, got %d (%s)", rec2.Code, rec2.Body.String())
	}
	rec3 := postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
		"kind": "themes", "item_id": "star_custom2", "passcode": "ark-pass-2026", "cf_turnstile_response": "good-turnstile-token",
	}, "theme.zip", validThemeZip, tinyPNG, "198.51.100.10")
	if rec3.Code != http.StatusTooManyRequests {
		t.Fatalf("3rd request over burst: want 429, got %d", rec3.Code)
	}
}

func TestSubmissionsApproveDualMergeArchiveRetryRejectAndDelete(t *testing.T) {
	ctx := context.Background()
	hubDataDir := t.TempDir()
	assetDataDir := t.TempDir()
	internalToken := "bridge-secret-token"

	// 1. Upstream GitHub raw + API mock (for storesync + GitHub archiving)
	upstreamAmiya := []byte("OFFICIAL-AMIYA-ZIP")
	var ghFailOnce atomic.Bool
	ghFailOnce.Store(true)
	var mu sync.Mutex
	var uploadedReleaseAssets []string
	var putContentsPaths []string
	var ghSrvURL string

	ghSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case r.URL.Path == "/test/repo/store-operators/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"schema": 1,
				"kind":   "operators",
				"total":  1,
				"operators": []map[string]any{
					{
						"id":           "amiya",
						"name":         "Amiya Official",
						"pack_path":    "packs/amiya.zip",
						"download_url": ghSrvURL + "/upstream/amiya.zip",
						"sha256":       storeutil.SHA256Bytes(upstreamAmiya),
						"size":         len(upstreamAmiya),
					},
				},
			})
		case r.URL.Path == "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "apps": []any{}})
		case r.URL.Path == "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "themes": []any{}})
		case r.URL.Path == "/upstream/amiya.zip":
			_, _ = w.Write(upstreamAmiya)

		// GitHub Release & Contents API for async archiving
		case r.URL.Path == "/repos/test/repo/releases/tags/operator-packs-community":
			if ghFailOnce.CompareAndSwap(true, false) {
				http.Error(w, "simulated transient github error", http.StatusBadGateway)
				return
			}
			http.NotFound(w, r) // trigger POST create release
		case r.URL.Path == "/repos/test/repo/releases" && r.Method == http.MethodPost:
			w.WriteHeader(http.StatusCreated)
			_ = json.NewEncoder(w).Encode(map[string]any{
				"id":         9001,
				"tag_name":   "operator-packs-community",
				"html_url":   ghSrvURL + "/releases/tag/operator-packs-community",
				"upload_url": ghSrvURL + "/repos/test/repo/releases/9001/assets{?name,label}",
			})
		case r.URL.Path == "/repos/test/repo/releases/9001/assets" && r.Method == http.MethodPost:
			assetName := r.URL.Query().Get("name")
			_, _ = io.ReadAll(r.Body)
			mu.Lock()
			uploadedReleaseAssets = append(uploadedReleaseAssets, assetName)
			mu.Unlock()
			w.WriteHeader(http.StatusCreated)
			_ = json.NewEncoder(w).Encode(map[string]any{
				"browser_download_url": ghSrvURL + "/releases/download/operator-packs-community/" + assetName,
			})
		case strings.HasPrefix(r.URL.Path, "/repos/test/repo/contents/"):
			if r.Method == http.MethodGet {
				http.NotFound(w, r)
				return
			}
			if r.Method == http.MethodPut {
				rel := strings.TrimPrefix(r.URL.Path, "/repos/test/repo/contents/")
				mu.Lock()
				putContentsPaths = append(putContentsPaths, rel)
				mu.Unlock()
				w.WriteHeader(http.StatusCreated)
				_ = json.NewEncoder(w).Encode(map[string]any{
					"content": map[string]any{"html_url": ghSrvURL + "/blob/" + rel},
				})
				return
			}
			http.NotFound(w, r)
		default:
			http.NotFound(w, r)
		}
	}))
	defer ghSrv.Close()
	ghSrvURL = ghSrv.URL

	// 2. Real Server B (assetsync.Node) backed by mock transcode hook
	transcodedZip := makeZip(t, map[string][]byte{
		"epconfig.json": []byte(`{"name":"维什戴尔","screen":"360x640"}`),
		"loop.mp4":      makeSyntheticMP4("avc1", 360, 640, 100),
	})
	assetNode := assetsync.New(ctx, assetsync.Options{
		DataDir:              assetDataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        ghSrv.URL,
		InternalSyncToken:    internalToken,
		AutoTranscodeHEVC:    true,
		TranscodeConcurrency: 1,
		TranscodeZipFn: func(ctx context.Context, zipPath string) (bool, int64, string, []string, error) {
			if err := storeutil.AtomicWriteFile(zipPath, transcodedZip, 0o644); err != nil {
				return false, 0, "", nil, err
			}
			return true, int64(len(transcodedZip)), storeutil.SHA256Bytes(transcodedZip), []string{"hevc"}, nil
		},
		HTTPClient: ghSrv.Client(),
	})
	assetMux := http.NewServeMux()
	assetNode.Register(assetMux)
	assetSrv := httptest.NewServer(assetMux)
	defer assetSrv.Close()

	// 3. Real Server A storesync + submissions.Service
	storeSync := storesync.New(storesync.Options{
		DataDir:              hubDataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        ghSrv.URL,
		HubPublicURL:         "https://ep.ikarosr.top",
		AssetNodePublicURL:   assetSrv.URL,
		AssetNodeInternalURL: assetSrv.URL,
		InternalSyncToken:    internalToken,
		HTTPClient:           assetSrv.Client(),
	})

	subStore, err := OpenStore(filepath.Join(hubDataDir, "devices.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer subStore.Close()

	svc := NewService(subStore, Options{
		DataDir:                  hubDataDir,
		HubPublicURL:             "https://ep.ikarosr.top",
		AssetNodePublicURL:       assetSrv.URL,
		AssetNodeInternalURL:     assetSrv.URL,
		InternalSyncToken:        internalToken,
		Enabled:                  true,
		MaxOperatorMB:            35,
		MaxThemeMB:               10,
		RatePerHour:              60,
		RateBurst:                20,
		GitHubRepo:               "test/repo",
		GitHubArchiveToken:       "ghp_mock_archive_token",
		GitHubAPIBase:            ghSrv.URL,
		GitHubUploadBase:         ghSrv.URL,
		OperatorsBranch:          "store-operators",
		ThemesBranch:             "store-themes",
		GitHubOperatorArchiveTag: "operator-packs-community",
		OnStoreChanged:           storeSync.RebuildWithCommunity,
		HTTPClient:               ghSrv.Client(),
	})
	storeSync.SetCommunityProvider(svc.CommunityEntriesForStore)

	// Initial upstream Sync on Server A (contains only official "amiya")
	if err := storeSync.Sync(ctx); err != nil {
		t.Fatalf("initial storesync failed: %v", err)
	}

	// Submit community operator "wisadel_comm" (HEVC) + a duplicate-id "amiya" + a submission to reject
	hevcZip := makeZip(t, map[string][]byte{
		"epconfig.json": []byte(`{"name":"维什戴尔","screen":"360x640"}`),
		"loop.mp4":      makeSyntheticMP4("hvc1", 720, 1280, 0),
	})
	submitOp := func(itemID string) string {
		rec := postMultipartSubmission(t, svc.HandleSubmissions, map[string]string{
			"kind": "operators", "item_id": itemID, "author": "CommunityUser",
		}, itemID+".zip", hevcZip, tinyPNG, "203.0.113.5")
		if rec.Code != http.StatusCreated {
			t.Fatalf("submit %s failed: HTTP %d %s", itemID, rec.Code, rec.Body.String())
		}
		var resp map[string]any
		_ = json.Unmarshal(rec.Body.Bytes(), &resp)
		return resp["id"].(string)
	}

	wisadelSubID := submitOp("wisadel_comm")
	dupAmiyaSubID := submitOp("amiya")
	rejectSubID := submitOp("to_reject")

	// Reject one submission -> status=rejected, pending zip deleted.
	rejSub, err := svc.Reject(ctx, rejectSubID, "清晰度不足")
	if err != nil || rejSub.Status != StatusRejected || rejSub.ReviewNote != "清晰度不足" {
		t.Fatalf("reject failed: sub=%+v err=%v", rejSub, err)
	}
	if _, err := os.Stat(filepath.Join(hubDataDir, "submissions", "pending", rejectSubID+".zip")); !os.IsNotExist(err) {
		t.Fatalf("expected rejected pending zip removed")
	}

	// Approve wisadel_comm -> pushes to Server B (transcoded H.264), merges into operators/index.json immediately,
	// first async archive hits simulated 502 -> status=failed.
	appSub, err := svc.Approve(ctx, wisadelSubID, "优质干员")
	if err != nil {
		t.Fatalf("approve wisadel_comm failed: %v", err)
	}
	if appSub.Status != StatusApproved || !appSub.TranscodedH264 || appSub.PublishedSHA256 != storeutil.SHA256Bytes(transcodedZip) {
		t.Fatalf("unexpected approved submission: %+v", appSub)
	}
	svc.WaitArchives()
	afterFail, _ := svc.Get(ctx, wisadelSubID)
	if afterFail.GitHubArchiveStat != ArchiveFailed || afterFail.GitHubArchiveError == "" {
		t.Fatalf("expected first archive attempt to record failed, got %+v", afterFail)
	}

	// RetryArchive -> succeeds! Uploads transcoded zip as release asset + commits meta.json & preview.png.
	if _, err := svc.RetryArchive(ctx, wisadelSubID); err != nil {
		t.Fatalf("RetryArchive failed: %v", err)
	}
	svc.WaitArchives()
	afterRetry, _ := svc.Get(ctx, wisadelSubID)
	if afterRetry.GitHubArchiveStat != ArchiveArchived || afterRetry.GitHubArchiveURL == "" {
		t.Fatalf("expected archived after retry, got %+v", afterRetry)
	}
	mu.Lock()
	if len(uploadedReleaseAssets) != 1 || uploadedReleaseAssets[0] != "wisadel_comm.zip" {
		t.Fatalf("unexpected uploaded release assets: %v", uploadedReleaseAssets)
	}
	joinedPuts := strings.Join(putContentsPaths, ",")
	mu.Unlock()
	if !strings.Contains(joinedPuts, "operators/wisadel_comm/meta.json") || !strings.Contains(joinedPuts, "operators/wisadel_comm/preview.png") {
		t.Fatalf("expected meta.json and preview.png committed to store-operators, got %s", joinedPuts)
	}

	// Approve duplicate-id "amiya" -> must NOT produce duplicate "amiya" entry in /api/v1/store/operators/index.json!
	if _, err := svc.Approve(ctx, dupAmiyaSubID, "dup test"); err != nil {
		t.Fatalf("approve dup amiya failed: %v", err)
	}
	svc.WaitArchives()

	// Check merged /api/v1/store/operators/index.json: total=2 ("amiya" official + "wisadel_comm" community).
	readOperatorsIndex := func() ([]map[string]any, int) {
		rec := httptest.NewRecorder()
		storeSync.HandleIndex(rec, httptest.NewRequest(http.MethodGet, "/api/v1/store/operators/index.json", nil))
		if rec.Code != http.StatusOK {
			t.Fatalf("HandleIndex HTTP %d", rec.Code)
		}
		var doc map[string]any
		_ = json.Unmarshal(rec.Body.Bytes(), &doc)
		rawOps := doc["operators"].([]any)
		out := make([]map[string]any, 0, len(rawOps))
		for _, item := range rawOps {
			out = append(out, item.(map[string]any))
		}
		return out, int(doc["total"].(float64))
	}

	ops, total := readOperatorsIndex()
	if total != 2 || len(ops) != 2 {
		t.Fatalf("expected deduplicated total=2 (amiya + wisadel_comm), got total=%d ops=%+v", total, ops)
	}
	byID := make(map[string]map[string]any)
	for _, op := range ops {
		byID[op["id"].(string)] = op
	}
	if byID["amiya"]["name"] != "Amiya Official" {
		t.Fatalf("expected upstream official amiya to take precedence, got %+v", byID["amiya"])
	}
	if byID["wisadel_comm"]["sha256"] != storeutil.SHA256Bytes(transcodedZip) || byID["wisadel_comm"]["transcoded_h264"] != true {
		t.Fatalf("expected community wisadel_comm with transcoded H.264 metadata, got %+v", byID["wisadel_comm"])
	}

	// Verify community preview is served by storesync and survives a subsequent upstream Sync()!
	if err := storeSync.Sync(ctx); err != nil {
		t.Fatalf("second storesync failed: %v", err)
	}
	pvRec := httptest.NewRecorder()
	storeSync.HandlePreview(pvRec, httptest.NewRequest(http.MethodGet, "/files/store-previews/operators/community/wisadel_comm/preview.png", nil))
	if pvRec.Code != http.StatusOK || !bytes.Equal(pvRec.Body.Bytes(), tinyPNG) {
		t.Fatalf("community preview not preserved across Sync: HTTP %d", pvRec.Code)
	}

	// DeleteApproved wisadel_comm -> unpublishes from Server B (404) and removes from operators/index.json (total=1)!
	if err := svc.DeleteApproved(ctx, wisadelSubID); err != nil {
		t.Fatalf("DeleteApproved failed: %v", err)
	}
	assetGetRec := httptest.NewRecorder()
	assetMux.ServeHTTP(assetGetRec, httptest.NewRequest(http.MethodGet, "/files/operators/community/wisadel_comm/pack.zip", nil))
	if assetGetRec.Code != http.StatusNotFound {
		t.Fatalf("expected 404 on Server B after DeleteApproved, got %d", assetGetRec.Code)
	}
	opsAfterDel, totalAfterDel := readOperatorsIndex()
	if totalAfterDel != 1 || len(opsAfterDel) != 1 || opsAfterDel[0]["id"] != "amiya" {
		t.Fatalf("expected wisadel_comm removed from operators index after DeleteApproved, got total=%d ops=%+v", totalAfterDel, opsAfterDel)
	}
}
