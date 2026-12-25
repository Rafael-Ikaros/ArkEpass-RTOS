package core

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"hash/crc32"
	"io"
	"mime/multipart"
	"net/http"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

type mockEPMDevice struct {
	mu          sync.Mutex
	rxBuf       bytes.Buffer
	txBuf       bytes.Buffer
	timeouts    []uint32
	files       map[string][]byte
	dirs        map[string][]string
	putPath     string
	putBuf      bytes.Buffer
	commands    []string
	cmdHandlers map[string]string
	closed      bool
}

func newMockEPMDevice() *mockEPMDevice {
	return &mockEPMDevice{
		files: map[string][]byte{
			"apps/bilibili/manifest.json": []byte(`{"slug":"bilibili","name":"B站","version":"1.0.0"}`),
		},
		dirs: map[string][]string{
			"apps":      {"bilibili"},
			"sd/apps":   {"video_player"},
			"assets":    {"amiya"},
			"sd/assets": {"kaltsit"},
		},
		cmdHandlers: map[string]string{
			"ota status": "active_slot=A\npending_slot=none\nboot_count=0\nversion=v1.1.0\n",
			"ota flash":  "CRC32 PASS\n",
		},
	}
}

func (m *mockEPMDevice) Write(p []byte) (int, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.rxBuf.Write(p)
	for m.rxBuf.Len() >= epmHeaderSize {
		raw := m.rxBuf.Bytes()
		msgType, reqID, plen, pcrc, err := epmParseHeader(raw[:epmHeaderSize])
		if err != nil {
			return len(p), err
		}
		if uint32(m.rxBuf.Len()) < epmHeaderSize+plen {
			break
		}
		frame := make([]byte, epmHeaderSize+plen)
		_, _ = m.rxBuf.Read(frame)
		payload := frame[epmHeaderSize:]
		if plen > 0 && crc32.ChecksumIEEE(payload) != pcrc {
			m.txBuf.Write(epmEncodeFrame(epmMsgError, reqID, epmEncodeKV([]epmKV{{Key: "message", Val: "bad crc"}})))
			continue
		}
		respType, respBody := m.handleFrame(msgType, payload)
		m.txBuf.Write(epmEncodeFrame(respType, reqID, respBody))
	}
	return len(p), nil
}

func (m *mockEPMDevice) handleFrame(msgType uint16, payload []byte) (uint16, []byte) {
	switch msgType {
	case epmMsgHello:
		return epmMsgStatus, nil
	case epmMsgDevInfo:
		return epmMsgDevInfo, epmEncodeKV([]epmKV{
			{Key: "model", Val: "ArkEPass F1C200s"},
			{Key: "kernel", Val: "FreeRTOS v1.1.0"},
			{Key: "platform", Val: "suniv"},
			{Key: "arch", Val: "arm926ej-s"},
			{Key: "screen", Val: "360x640"},
			{Key: "display", Val: "360x640 rev=3 scr=0"},
			{Key: "sd_mounted", Val: "1"},
			{Key: "nand_total_bytes", Val: "134217728"},
			{Key: "nand_free_bytes", Val: "67108864"},
		})
	case epmMsgFileList:
		kv, _ := epmDecodeKV(payload)
		list := m.dirs[kv["path"]]
		return epmMsgFileList, epmEncodeKV([]epmKV{{Key: "dirs", Val: strings.Join(list, "\n")}})
	case epmMsgFileMkdir, epmMsgFileDelete:
		return epmMsgStatus, nil
	case epmMsgFileGet:
		kv, _ := epmDecodeKV(payload)
		data, ok := m.files[kv["path"]]
		if !ok {
			return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: "not found"}})
		}
		return epmMsgFileGet, data
	case epmMsgFilePutBegin:
		kv, _ := epmDecodeKV(payload)
		m.putPath = kv["path"]
		m.putBuf.Reset()
		return epmMsgStatus, nil
	case epmMsgFilePutChunk:
		if len(payload) > 4 {
			m.putBuf.Write(payload[4:])
		}
		return epmMsgStatus, nil
	case epmMsgFilePutEnd:
		cp := append([]byte(nil), m.putBuf.Bytes()...)
		m.files[m.putPath] = cp
		return epmMsgStatus, nil
	case epmMsgCommandExec:
		if len(payload) < 16 {
			return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: "short cmd"}})
		}
		cmdLen := binary.LittleEndian.Uint32(payload[12:16])
		cmd := string(payload[16 : 16+cmdLen])
		m.commands = append(m.commands, cmd)
		out := "OK"
		for k, v := range m.cmdHandlers {
			if strings.HasPrefix(cmd, k) {
				out = v
				break
			}
		}
		res := make([]byte, 20+len(out))
		binary.LittleEndian.PutUint32(res[12:16], uint32(len(out)))
		copy(res[20:], out)
		return epmMsgCommandRes, res
	default:
		return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: "unsupported"}})
	}
}

func (m *mockEPMDevice) Read(p []byte) (int, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.txBuf.Len() == 0 {
		return 0, io.EOF
	}
	return m.txBuf.Read(p)
}

func (m *mockEPMDevice) SetReadTimeout(timeoutMs uint32) error {
	m.mu.Lock()
	m.timeouts = append(m.timeouts, timeoutMs)
	m.mu.Unlock()
	return nil
}

func (m *mockEPMDevice) Close() error {
	m.mu.Lock()
	m.closed = true
	m.mu.Unlock()
	return nil
}

func TestEPMTransportRoundtripPutFileAndTimeout(t *testing.T) {
	dev := newMockEPMDevice()
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	c, err := OpenEPMClient()
	if err != nil {
		t.Fatalf("OpenEPMClient failed: %v", err)
	}
	defer c.Close()

	if err := c.Hello(); err != nil {
		t.Fatalf("Hello failed: %v", err)
	}
	info, err := c.DevInfo()
	if err != nil {
		t.Fatalf("DevInfo failed: %v", err)
	}
	if !info.Connected || info.Model != "ArkEPass F1C200s" || !info.SDMounted || info.NANDFreeBytes != 67108864 || info.Screen != "360x640" || info.Display != "360x640 rev=3 scr=0" {
		t.Fatalf("unexpected DevInfo: %+v", info)
	}

	// Multi-chunk PutFileProgress (> 16384 bytes)
	payload := bytes.Repeat([]byte("ArkEPass-EPM-Data-"), 2500) // ~45 KB
	var chunks int
	var lastDone int
	if err := c.PutFileProgress("update/test.bin", payload, func(done, total int) {
		chunks++
		lastDone = done
		if total != len(payload) {
			t.Fatalf("unexpected total=%d want=%d", total, len(payload))
		}
	}); err != nil {
		t.Fatalf("PutFileProgress failed: %v", err)
	}
	if chunks < 3 || lastDone != len(payload) {
		t.Fatalf("expected >=3 progress callbacks, got chunks=%d lastDone=%d", chunks, lastDone)
	}
	if !bytes.Equal(dev.files["update/test.bin"], payload) {
		t.Fatalf("uploaded payload mismatch")
	}

	// Long command should extend timeout and restore default afterward
	out, err := c.ExecCommandTimeout("ota flash update/test.bin", 90000)
	if err != nil {
		t.Fatalf("ExecCommandTimeout failed: %v", err)
	}
	if !strings.Contains(out, "PASS") {
		t.Fatalf("unexpected command output: %q", out)
	}
	if len(dev.timeouts) != 2 || dev.timeouts[0] != 95000 || dev.timeouts[1] != epmDefaultTimeoutMs {
		t.Fatalf("unexpected timeout sequence: %v", dev.timeouts)
	}
}

func TestAppStoreServiceProbeOverInjectedTransport(t *testing.T) {
	dev := newMockEPMDevice()
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	svc := NewAppStoreService()
	info, err := svc.Probe()
	if err != nil {
		t.Fatalf("Probe failed: %v", err)
	}
	if !info.InstalledFlash["bilibili"] || info.InstalledFlashMeta["bilibili"].Version != "1.0.0" {
		t.Fatalf("flash app probe mismatch: %+v / %+v", info.InstalledFlash, info.InstalledFlashMeta)
	}
	if !info.InstalledSD["video_player"] {
		t.Fatalf("sd app probe mismatch: %+v", info.InstalledSD)
	}
	if !info.InstalledOpsFlash["amiya"] || !info.InstalledOpsSD["kaltsit"] {
		t.Fatalf("operator probe mismatch: flash=%+v sd=%+v", info.InstalledOpsFlash, info.InstalledOpsSD)
	}
}

func TestCrossPlatformWebUICapabilitiesDataDirAndUpload(t *testing.T) {
	dev := newMockEPMDevice()
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	tmpDir := t.TempDir()
	defer SetBambuSessionDir("")

	app := newAppStateWithOptions(AppStateOptions{DataDir: tmpDir})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Verify DataDir propagated to Bambu session path
	if err := SaveBambuSession(&BambuSession{Region: "cn", Token: "tok", UID: "123"}); err != nil {
		t.Fatalf("SaveBambuSession failed: %v", err)
	}
	if _, err := os.Stat(filepath.Join(tmpDir, "bambu_cloud.json")); err != nil {
		t.Fatalf("expected bambu_cloud.json inside DataDir: %v", err)
	}

	// Verify /api/state exposes platform & capabilities
	resp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	if err := json.NewDecoder(resp.Body).Decode(&st); err != nil {
		t.Fatalf("decode /api/state failed: %v", err)
	}
	resp.Body.Close()

	if st["platform"] != runtime.GOOS {
		t.Fatalf("platform = %v, want %q", st["platform"], runtime.GOOS)
	}
	caps, ok := st["capabilities"].(map[string]any)
	if !ok {
		t.Fatalf("missing capabilities block in /api/state")
	}
	for _, key := range []string{"epm", "ota", "app_store", "operators", "file_upload"} {
		if caps[key] != true {
			t.Fatalf("expected capabilities.%s == true, got %v", key, caps[key])
		}
	}
	for _, key := range []string{"rndis", "cli", "tunnel"} {
		if _, ok := caps[key]; !ok {
			t.Fatalf("expected capabilities.%s key to exist", key)
		}
	}

	// Verify multipart upload of bambulab.txt reaches mock EPM device
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	fw, err := mw.CreateFormFile("file", "bambulab.txt")
	if err != nil {
		t.Fatalf("CreateFormFile failed: %v", err)
	}
	_, _ = fw.Write([]byte("ip=192.168.1.88\n"))
	_ = mw.Close()

	upResp, err := http.Post(baseURL+"/api/upload/bambu-txt", mw.FormDataContentType(), &body)
	if err != nil {
		t.Fatalf("POST /api/upload/bambu-txt failed: %v", err)
	}
	var upRes map[string]any
	_ = json.NewDecoder(upResp.Body).Decode(&upRes)
	upResp.Body.Close()
	if upRes["ok"] != true {
		t.Fatalf("unexpected upload response: %+v", upRes)
	}

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		dev.mu.Lock()
		got := string(dev.files["assets/bambulab.txt"])
		dev.mu.Unlock()
		if got == "ip=192.168.1.88\n" {
			return
		}
		time.Sleep(30 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for uploaded bambulab.txt on mock EPM device")
}
