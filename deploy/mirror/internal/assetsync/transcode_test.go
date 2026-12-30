package assetsync

import (
	"archive/zip"
	"bytes"
	"context"
	"encoding/binary"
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

func buildMP4Box(boxType string, payload []byte, use64 bool) []byte {
	var buf bytes.Buffer
	if use64 {
		_ = binary.Write(&buf, binary.BigEndian, uint32(1))
		buf.WriteString(boxType)
		_ = binary.Write(&buf, binary.BigEndian, uint64(16+len(payload)))
	} else {
		_ = binary.Write(&buf, binary.BigEndian, uint32(8+len(payload)))
		buf.WriteString(boxType)
	}
	buf.Write(payload)
	return buf.Bytes()
}

func buildSyntheticMP4(fourcc string, width, height uint16, avcProfileIDC int, use64Moov bool) []byte {
	// VisualSampleEntry payload: 78 bytes before child boxes
	vis := make([]byte, 78)
	binary.BigEndian.PutUint16(vis[6:8], 1)
	binary.BigEndian.PutUint16(vis[24:26], width)
	binary.BigEndian.PutUint16(vis[26:28], height)

	var entryPayload []byte
	entryPayload = append(entryPayload, vis...)
	if avcProfileIDC > 0 {
		avcc := buildMP4Box("avcC", []byte{1, byte(avcProfileIDC), 0, 41, 0xff, 0xe1}, false)
		entryPayload = append(entryPayload, avcc...)
	}
	sampleEntry := buildMP4Box(fourcc, entryPayload, false)

	stsdPayload := make([]byte, 8)
	binary.BigEndian.PutUint32(stsdPayload[4:8], 1)
	stsdPayload = append(stsdPayload, sampleEntry...)
	stsd := buildMP4Box("stsd", stsdPayload, false)

	moov := buildMP4Box("moov", buildMP4Box("trak", buildMP4Box("mdia", buildMP4Box("minf", buildMP4Box("stbl", stsd, false), false), false), false), use64Moov)
	ftyp := buildMP4Box("ftyp", []byte("isom\x00\x00\x02\x00isommp41"), false)
	return append(ftyp, moov...)
}

func buildTestZipBytes(t *testing.T, files map[string][]byte) []byte {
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

func TestInspectMP4BytesPureGo(t *testing.T) {
	// 1. Compatible 8-bit H.264 (avc1, High profile_idc=100)
	avc8 := buildSyntheticMP4("avc1", 360, 640, 100, false)
	r1 := InspectMP4Bytes(avc8)
	if !r1.Compatible || r1.Codec != "h264" || r1.FourCC != "avc1" || r1.Width != 360 || r1.Height != 640 || r1.ProfileIDC != 100 {
		t.Fatalf("unexpected avc1 8-bit result: %+v", r1)
	}

	// 2. Compatible 8-bit H.264 inside 64-bit moov box
	avc64 := buildSyntheticMP4("avc3", 360, 640, 77, true)
	r2 := InspectMP4Bytes(avc64)
	if !r2.Compatible || r2.Codec != "h264" || r2.FourCC != "avc3" {
		t.Fatalf("unexpected 64-bit avc3 result: %+v", r2)
	}

	// 3. Incompatible HEVC (hvc1)
	hevc := buildSyntheticMP4("hvc1", 720, 1280, 0, false)
	r3 := InspectMP4Bytes(hevc)
	if r3.Compatible || r3.Codec != "hevc" || r3.FourCC != "hvc1" || r3.Width != 720 || r3.Height != 1280 {
		t.Fatalf("unexpected hvc1 result: %+v", r3)
	}

	// 4. Incompatible H.264 High 10 (profile_idc=110)
	hi10 := buildSyntheticMP4("avc1", 720, 1280, 110, false)
	r4 := InspectMP4Bytes(hi10)
	if r4.Compatible || r4.Codec != "h264" || r4.ProfileIDC != 110 {
		t.Fatalf("unexpected High10 result: %+v", r4)
	}

	// 5. Incompatible AV1 / VP9
	for _, fcc := range []string{"av01", "vp09"} {
		r := InspectMP4Bytes(buildSyntheticMP4(fcc, 360, 640, 0, false))
		if r.Compatible || r.FourCC != fcc {
			t.Fatalf("expected %s incompatible, got %+v", fcc, r)
		}
	}
}

func TestEnsureF1CCompatibleOperatorZipSkipsCompatibleAndFailsWithoutFFmpeg(t *testing.T) {
	dir := t.TempDir()

	// Compatible H.264 zip: untouched, transcoded=false
	okZipPath := filepath.Join(dir, "ok.zip")
	okBytes := buildTestZipBytes(t, map[string][]byte{
		"epconfig.json": []byte(`{"name":"amiya"}`),
		"loop.mp4":      buildSyntheticMP4("avc1", 360, 640, 100, false),
	})
	if err := os.WriteFile(okZipPath, okBytes, 0o644); err != nil {
		t.Fatal(err)
	}
	origSize, origSHA, _ := storeutil.SHA256File(okZipPath)

	tr, sz, sha, codecs, err := EnsureF1CCompatibleOperatorZip(context.Background(), okZipPath, "nonexistent-ffmpeg-binary", "nonexistent-ffprobe-binary")
	if err != nil {
		t.Fatalf("unexpected error for compatible zip: %v", err)
	}
	if tr || sz != origSize || sha != origSHA || len(codecs) != 1 || codecs[0] != "h264" {
		t.Fatalf("unexpected compatible zip output: tr=%v sz=%d sha=%s codecs=%v", tr, sz, sha, codecs)
	}

	// HEVC zip without ffmpeg: returns error and preserves original zip intact
	hevcZipPath := filepath.Join(dir, "hevc.zip")
	hevcBytes := buildTestZipBytes(t, map[string][]byte{
		"epconfig.json": []byte(`{"name":"wisadel"}`),
		"intro.mp4":     buildSyntheticMP4("hvc1", 720, 1280, 0, false),
	})
	if err := os.WriteFile(hevcZipPath, hevcBytes, 0o644); err != nil {
		t.Fatal(err)
	}
	tr, _, _, codecs, err = EnsureF1CCompatibleOperatorZip(context.Background(), hevcZipPath, "", "nonexistent-ffprobe-binary")
	// Even if host has ffmpeg in PATH, explicitly force missing binary by clearing PATH via t.Setenv.
	t.Setenv("PATH", "")
	tr, _, _, codecs, err = EnsureF1CCompatibleOperatorZip(context.Background(), hevcZipPath, "", "")
	if err == nil || tr {
		t.Fatalf("expected missing ffmpeg error for HEVC zip, got tr=%v err=%v", tr, err)
	}
	if len(codecs) == 0 || codecs[0] != "hevc" {
		t.Fatalf("expected hevc codec detected, got %v", codecs)
	}
	afterBytes, rerr := os.ReadFile(hevcZipPath)
	if rerr != nil || !bytes.Equal(afterBytes, hevcBytes) {
		t.Fatalf("original HEVC zip should be preserved on error")
	}
}

func TestAssetNodeTranscodeManifestIdempotencyFailureRetentionAndOverridesEndpoint(t *testing.T) {
	hevcOrig := []byte("UPSTREAM-HEVC-ZIP-RAW")
	h264Transcoded := []byte("SERVED-H264-TRANSCODED-ZIP")
	nativeOrig := []byte("UPSTREAM-H264-NATIVE-ZIP")
	brokenOrig := []byte("UPSTREAM-BROKEN-ZIP")

	var includeBroken atomic.Bool
	includeBroken.Store(true)
	var hevcDownloads atomic.Int32
	var nativeDownloads atomic.Int32
	var transcodeCalls atomic.Int32

	var srvURL string
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/test/repo/store-operators/index.json":
			ops := []map[string]any{
				{
					"id":           "wisadel",
					"pack_path":    "packs/wisadel.zip",
					"download_url": srvURL + "/upstream/wisadel.zip",
					"sha256":       storeutil.SHA256Bytes(hevcOrig),
					"size":         len(hevcOrig),
				},
				{
					"id":           "amiya",
					"pack_path":    "packs/amiya.zip",
					"download_url": srvURL + "/upstream/amiya.zip",
					"sha256":       storeutil.SHA256Bytes(nativeOrig),
					"size":         len(nativeOrig),
				},
			}
			if includeBroken.Load() {
				ops = append(ops, map[string]any{
					"id":           "broken",
					"pack_path":    "packs/broken.zip",
					"download_url": srvURL + "/upstream/broken.zip",
					"sha256":       storeutil.SHA256Bytes(brokenOrig),
					"size":         len(brokenOrig),
				})
			}
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "operators": ops})
		case "/test/repo/store-apps/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "apps": []any{}})
		case "/test/repo/store-themes/index.json":
			_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "themes": []any{}})
		case "/upstream/wisadel.zip":
			hevcDownloads.Add(1)
			_, _ = w.Write(hevcOrig)
		case "/upstream/amiya.zip":
			nativeDownloads.Add(1)
			_, _ = w.Write(nativeOrig)
		case "/upstream/broken.zip":
			_, _ = w.Write(brokenOrig)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	srvURL = srv.URL

	dataDir := t.TempDir()
	// Pre-populate amiya.zip on disk matching upstream to verify in-place check without re-downloading.
	amiyaDisk := filepath.Join(dataDir, "files", "operators", "packs", "amiya.zip")
	if err := os.MkdirAll(filepath.Dir(amiyaDisk), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(amiyaDisk, nativeOrig, 0o644); err != nil {
		t.Fatal(err)
	}

	token := "secret-token-override"
	mockTranscode := func(ctx context.Context, zipPath string) (bool, int64, string, []string, error) {
		transcodeCalls.Add(1)
		base := filepath.Base(zipPath)
		switch base {
		case "wisadel.zip":
			if err := storeutil.AtomicWriteFile(zipPath, h264Transcoded, 0o644); err != nil {
				return false, 0, "", nil, err
			}
			return true, int64(len(h264Transcoded)), storeutil.SHA256Bytes(h264Transcoded), []string{"hevc"}, nil
		case "amiya.zip":
			return false, int64(len(nativeOrig)), storeutil.SHA256Bytes(nativeOrig), []string{"h264"}, nil
		case "broken.zip":
			return false, 0, "", []string{"hevc"}, errors.New("simulated ffmpeg failure")
		default:
			return false, 0, "", nil, nil
		}
	}

	node := New(context.Background(), Options{
		DataDir:              dataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        srv.URL,
		InternalSyncToken:    token,
		SyncConcurrency:      2,
		AutoTranscodeHEVC:    true,
		TranscodeConcurrency: 1,
		TranscodeZipFn:       mockTranscode,
		HTTPClient:           srv.Client(),
	})

	// Round 1: downloads wisadel & broken (amiya pre-cached on disk), transcodes wisadel, preserves broken.
	rep1, err := node.Sync(context.Background())
	if err == nil {
		t.Fatalf("expected transcode error for broken.zip in round 1")
	}
	if rep1.Downloaded != 2 || rep1.Transcoded != 1 || rep1.Skipped != 1 {
		t.Fatalf("unexpected round 1 report: %+v", rep1)
	}
	if nativeDownloads.Load() != 0 {
		t.Fatalf("pre-cached amiya.zip should not be re-downloaded, got %d", nativeDownloads.Load())
	}
	// Verify broken.zip verified original file was preserved on disk despite transcode failure.
	brokenDisk := filepath.Join(dataDir, "files", "operators", "packs", "broken.zip")
	if gotBroken, rerr := os.ReadFile(brokenDisk); rerr != nil || !bytes.Equal(gotBroken, brokenOrig) {
		t.Fatalf("expected broken.zip original bytes preserved on transcode failure")
	}

	// Verify /internal/asset-overrides.json authorization & payload (only wisadel transcoded).
	mux := http.NewServeMux()
	node.Register(mux)

	unauthRec := httptest.NewRecorder()
	mux.ServeHTTP(unauthRec, httptest.NewRequest(http.MethodGet, "/internal/asset-overrides.json", nil))
	if unauthRec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauth overrides request, got %d", unauthRec.Code)
	}

	ovReq := httptest.NewRequest(http.MethodGet, "/internal/asset-overrides.json", nil)
	ovReq.Header.Set("Authorization", "Bearer "+token)
	ovRec := httptest.NewRecorder()
	mux.ServeHTTP(ovRec, ovReq)
	if ovRec.Code != http.StatusOK {
		t.Fatalf("expected 200 for authorized overrides request, got %d", ovRec.Code)
	}
	var ovPayload storeutil.AssetOverridesResponse
	if err := json.Unmarshal(ovRec.Body.Bytes(), &ovPayload); err != nil {
		t.Fatalf("decode overrides: %v", err)
	}
	if len(ovPayload.Overrides) != 1 {
		t.Fatalf("expected exactly 1 transcoded override (wisadel), got %+v", ovPayload.Overrides)
	}
	wOv, ok := ovPayload.Overrides["operators/packs/wisadel.zip"]
	if !ok || !wOv.Transcoded || wOv.ServedSize != int64(len(h264Transcoded)) || wOv.ServedSHA256 != storeutil.SHA256Bytes(h264Transcoded) {
		t.Fatalf("unexpected wisadel override: %+v", wOv)
	}
	if st := node.Status(); st.TranscodedCount != 1 {
		t.Fatalf("expected Status.TranscodedCount=1, got %d", st.TranscodedCount)
	}

	// Round 2: remove broken from upstream, re-create Node from persisted manifest -> must skip wisadel & amiya with 0 downloads & 0 transcodes!
	includeBroken.Store(false)
	prevHevcDl := hevcDownloads.Load()
	prevTrCalls := transcodeCalls.Load()

	nodeReloaded := New(context.Background(), Options{
		DataDir:              dataDir,
		GitHubRepo:           "test/repo",
		GitHubRawBase:        srv.URL,
		InternalSyncToken:    token,
		SyncConcurrency:      2,
		AutoTranscodeHEVC:    true,
		TranscodeConcurrency: 1,
		TranscodeZipFn:       mockTranscode,
		HTTPClient:           srv.Client(),
	})
	rep2, err := nodeReloaded.Sync(context.Background())
	if err != nil {
		t.Fatalf("round 2 sync failed: %v", err)
	}
	if rep2.Downloaded != 0 || rep2.Transcoded != 0 || rep2.Skipped != 2 || rep2.Pruned != 1 {
		t.Fatalf("unexpected round 2 idempotent report: %+v", rep2)
	}
	if hevcDownloads.Load() != prevHevcDl || transcodeCalls.Load() != prevTrCalls {
		t.Fatalf("round 2 should not re-download or re-transcode manifest hits: dl=%d/%d tr=%d/%d",
			hevcDownloads.Load(), prevHevcDl, transcodeCalls.Load(), prevTrCalls)
	}
}
