package core

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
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
	model       string
	screen      string
	display     string
	rxBuf       bytes.Buffer
	txBuf       bytes.Buffer
	timeouts    []uint32
	files       map[string][]byte
	dirs        map[string][]string
	putPath     string
	putBuf      bytes.Buffer
	putOrder    []string
	commands      []string
	cmdHandlers   map[string]string
	screenFrameFn func(payload []byte) (uint16, []byte)
	closed        bool
}

func newMockEPMDevice() *mockEPMDevice {
	return &mockEPMDevice{
		model:   "ArkEPass F1C200s",
		screen:  "360x640",
		display: "360x640 rev=3 scr=0",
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
			{Key: "model", Val: m.model},
			{Key: "kernel", Val: "FreeRTOS v1.1.0"},
			{Key: "platform", Val: "suniv"},
			{Key: "arch", Val: "arm926ej-s"},
			{Key: "screen", Val: m.screen},
			{Key: "display", Val: m.display},
			{Key: "sd_mounted", Val: "1"},
			{Key: "nand_total_bytes", Val: "134217728"},
			{Key: "nand_free_bytes", Val: "67108864"},
		})
	case epmMsgFileList:
		kv, _ := epmDecodeKV(payload)
		p := kv["path"]
		if p == "." {
			p = ""
		}
		list := m.dirs[p]
		var fileList []string
		prefix := p
		if prefix != "" {
			prefix += "/"
		}
		for fp := range m.files {
			if prefix == "" {
				if !strings.Contains(fp, "/") {
					fileList = append(fileList, fp)
				}
			} else if strings.HasPrefix(fp, prefix) {
				rest := strings.TrimPrefix(fp, prefix)
				if !strings.Contains(rest, "/") {
					fileList = append(fileList, rest)
				}
			}
		}
		return epmMsgFileList, epmEncodeKV([]epmKV{
			{Key: "dirs", Val: strings.Join(list, "\n")},
			{Key: "files", Val: strings.Join(fileList, "\n")},
		})
	case epmMsgFileStat:
		kv, _ := epmDecodeKV(payload)
		p := kv["path"]
		if data, ok := m.files[p]; ok {
			return epmMsgStatus, epmEncodeKV([]epmKV{
				{Key: "size", Val: fmt.Sprintf("%d", len(data))},
				{Key: "type", Val: "file"},
			})
		}
		if _, ok := m.dirs[p]; ok {
			return epmMsgStatus, epmEncodeKV([]epmKV{
				{Key: "size", Val: "0"},
				{Key: "type", Val: "dir"},
			})
		}
		return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: "stat failed: not found"}})
	case epmMsgFileMkdir:
		kv, _ := epmDecodeKV(payload)
		p := strings.Trim(kv["path"], "/")
		if p != "" {
			if _, ok := m.dirs[p]; !ok {
				m.dirs[p] = []string{}
			}
			parent := ""
			name := p
			if idx := strings.LastIndex(p, "/"); idx >= 0 {
				parent = p[:idx]
				name = p[idx+1:]
			}
			exists := false
			for _, d := range m.dirs[parent] {
				if d == name {
					exists = true
					break
				}
			}
			if !exists {
				m.dirs[parent] = append(m.dirs[parent], name)
			}
		}
		return epmMsgStatus, nil
	case epmMsgFileDelete:
		kv, _ := epmDecodeKV(payload)
		p := strings.Trim(kv["path"], "/")
		delete(m.files, p)
		delete(m.dirs, p)
		parent := ""
		name := p
		if idx := strings.LastIndex(p, "/"); idx >= 0 {
			parent = p[:idx]
			name = p[idx+1:]
		}
		if list, ok := m.dirs[parent]; ok {
			filtered := make([]string, 0, len(list))
			for _, d := range list {
				if d != name {
					filtered = append(filtered, d)
				}
			}
			m.dirs[parent] = filtered
		}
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
		m.putOrder = append(m.putOrder, m.putPath)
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
	case epmMsgScreenFrame:
		if m.screenFrameFn != nil {
			return m.screenFrameFn(payload)
		}
		return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: "unsupported message type"}})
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
	if len(dev.timeouts) != 4 ||
		dev.timeouts[0] != 30000 || dev.timeouts[1] != epmDefaultTimeoutMs ||
		dev.timeouts[2] != 95000 || dev.timeouts[3] != epmDefaultTimeoutMs {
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

func TestMultiDeviceEPMSelectionAndFallbackAPI(t *testing.T) {
	devA := newMockEPMDevice()
	devB := newMockEPMDevice()
	devA.cmdHandlers["ota status"] = "active_slot=A\npending_slot=none\nboot_count=0\nversion=v1.3.1-A\n"
	devB.cmdHandlers["ota status"] = "active_slot=B\npending_slot=none\nboot_count=0\nversion=v1.3.1-B\n"

	var mu sync.Mutex
	entries := []EPMDeviceEntry{
		{ID: "EP-0203-AAAA1111", Serial: "EP-0203-AAAA1111", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-aaaa1111#{guid}`, Label: "EP-0203-AAAA1111"},
		{ID: "EP-0203-BBBB2222", Serial: "EP-0203-BBBB2222", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-bbbb2222#{guid}`, Label: "EP-0203-BBBB2222"},
	}

	SetEPMDeviceEnumerator(func() []EPMDeviceEntry {
		mu.Lock()
		defer mu.Unlock()
		cp := make([]EPMDeviceEntry, len(entries))
		copy(cp, entries)
		return cp
	})
	defer SetEPMDeviceEnumerator(nil)

	SetEPMTransportOpener(func() (EPMTransport, error) {
		mu.Lock()
		cur := make([]EPMDeviceEntry, len(entries))
		copy(cur, entries)
		mu.Unlock()
		chosen, ok := ResolveSelectedEPMDevice(cur, GetSelectedEPMDeviceID())
		if !ok {
			return nil, io.EOF
		}
		setLastOpenedEPMDevice(chosen)
		if chosen.ID == "EP-0203-BBBB2222" {
			return devB, nil
		}
		return devA, nil
	})
	defer func() {
		_ = SetSelectedEPMDeviceID("")
		SetEPMTransportOpener(nil)
	}()
	_ = SetSelectedEPMDeviceID("")

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Initial probe picks first device (EP-0203-AAAA1111)
	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("initial Probe failed: %v", err)
	}
	app.refreshEPMDevices()
	_, d0, _, _, _ := app.appStore.Snapshot()
	if d0.Serial != "EP-0203-AAAA1111" {
		t.Fatalf("expected initial serial EP-0203-AAAA1111, got %q", d0.Serial)
	}

	// Switch to second device via POST /api/device/select
	selResp, err := http.Post(baseURL+"/api/device/select", "application/json", strings.NewReader(`{"id":"EP-0203-BBBB2222"}`))
	if err != nil {
		t.Fatalf("POST /api/device/select failed: %v", err)
	}
	var selBody map[string]any
	_ = json.NewDecoder(selResp.Body).Decode(&selBody)
	selResp.Body.Close()
	if selBody["ok"] != true || selBody["selected_id"] != "EP-0203-BBBB2222" {
		t.Fatalf("unexpected /api/device/select response: %+v", selBody)
	}

	// Verify /api/state exposes both devices and active selection
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	_ = json.NewDecoder(stResp.Body).Decode(&st)
	stResp.Body.Close()
	epmObj, _ := st["epm"].(map[string]any)
	if epmObj["selected_id"] != "EP-0203-BBBB2222" || epmObj["serial"] != "EP-0203-BBBB2222" {
		t.Fatalf("expected active device EP-0203-BBBB2222 in /api/state, got %+v", epmObj)
	}
	devs, _ := epmObj["devices"].([]any)
	if len(devs) != 2 {
		t.Fatalf("expected 2 devices in /api/state epm.devices, got %d (%+v)", len(devs), epmObj["devices"])
	}

	// Simulate unplugging device B -> probing automatically falls back to remaining device A
	mu.Lock()
	entries = entries[:1]
	mu.Unlock()

	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("fallback Probe failed: %v", err)
	}
	_, dAfter, _, _, _ := app.appStore.Snapshot()
	if dAfter.Serial != "EP-0203-AAAA1111" {
		t.Fatalf("expected fallback to EP-0203-AAAA1111 after unplug, got %q", dAfter.Serial)
	}
	if got := GetSelectedEPMDeviceID(); got != "EP-0203-AAAA1111" {
		t.Fatalf("expected selected ID updated to EP-0203-AAAA1111 after fallback, got %q", got)
	}
}

func TestEPMFileManagerListProtectAndHTTPAPI(t *testing.T) {
	// 1. Path normalization & critical system file protection checks
	drv, disp, rel, err := NormalizeEPMFilePath("1:/assets/amiya")
	if err != nil || drv != "1:" || disp != "1:/assets/amiya" || rel != "assets/amiya" {
		t.Fatalf("unexpected normalize for 1:/assets/amiya: drv=%q disp=%q rel=%q err=%v", drv, disp, rel, err)
	}
	drv, disp, rel, err = NormalizeEPMFilePath("0:/log/asset.log")
	if err != nil || drv != "0:" || disp != "0:/log/asset.log" || rel != "sd/log/asset.log" {
		t.Fatalf("unexpected normalize for 0:/log/asset.log: drv=%q disp=%q rel=%q err=%v", drv, disp, rel, err)
	}
	if _, _, _, err := NormalizeEPMFilePath("1:/assets/../epass_cfg_a.bin"); err == nil {
		t.Fatalf("expected path traversal rejection for ..")
	}
	for _, prot := range []string{"", "/", "1:/", "0:/", "sd", "1:/epass_cfg_a.bin", "1:/EPASS_CFG_B.BIN", "0:/epass_cfg_a.bin"} {
		if !IsProtectedEPMPath(prot) {
			t.Fatalf("expected %q to be protected", prot)
		}
	}
	if IsProtectedEPMPath("1:/log/asset.log") {
		t.Fatalf("did not expect 1:/log/asset.log to be protected")
	}

	// 2. Mock EPM device with root dirs (including virtual "sd"), protected configs, and log file
	dev := newMockEPMDevice()
	dev.dirs[""] = []string{"assets", "apps", "log", "sd"}
	dev.files["epass_cfg_a.bin"] = []byte("CFG_A_DATA")
	dev.files["epass_cfg_b.bin"] = []byte("CFG_B_DATA")
	dev.files["log/asset.log"] = []byte("WARN: demo asset warning\n")

	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// List root 1:/ -> must include dirs & files with sizes, mark epass_cfg_a/b protected, and hide virtual "sd"
	resp, err := http.Get(baseURL + "/api/files/list?path=1:/")
	if err != nil {
		t.Fatalf("GET /api/files/list failed: %v", err)
	}
	var listRes struct {
		OK        bool           `json:"ok"`
		Drive     string         `json:"drive"`
		Path      string         `json:"path"`
		SDMounted bool           `json:"sd_mounted"`
		Entries   []EPMFileEntry `json:"entries"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&listRes); err != nil {
		resp.Body.Close()
		t.Fatalf("decode /api/files/list failed: %v", err)
	}
	resp.Body.Close()
	if !listRes.OK || listRes.Drive != "1:" || listRes.Path != "1:/" || !listRes.SDMounted {
		t.Fatalf("unexpected list meta: %+v", listRes)
	}
	var sawCfgA, sawAssets, sawVirtualSD bool
	for _, e := range listRes.Entries {
		if e.Name == "epass_cfg_a.bin" {
			sawCfgA = true
			if !e.Protected || e.Size != 10 || e.IsDir {
				t.Fatalf("unexpected epass_cfg_a.bin entry: %+v", e)
			}
		}
		if e.Name == "assets" && e.IsDir {
			sawAssets = true
		}
		if e.Name == "sd" {
			sawVirtualSD = true
		}
	}
	if !sawCfgA || !sawAssets || sawVirtualSD {
		t.Fatalf("unexpected root entries: sawCfgA=%v sawAssets=%v sawVirtualSD=%v entries=%+v",
			sawCfgA, sawAssets, sawVirtualSD, listRes.Entries)
	}

	// Mkdir 1:/custom_dir
	mkResp, err := http.Post(baseURL+"/api/files/mkdir", "application/json", strings.NewReader(`{"dir":"1:/","name":"custom_dir"}`))
	if err != nil {
		t.Fatalf("POST /api/files/mkdir failed: %v", err)
	}
	var mkBody map[string]any
	_ = json.NewDecoder(mkResp.Body).Decode(&mkBody)
	mkResp.Body.Close()
	if mkBody["ok"] != true || mkBody["path"] != "1:/custom_dir" {
		t.Fatalf("unexpected mkdir response: %+v", mkBody)
	}

	// Upload file into 1:/custom_dir
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("dir", "1:/custom_dir")
	fw, _ := mw.CreateFormFile("file", "note.txt")
	_, _ = fw.Write([]byte("hello arkepass"))
	_ = mw.Close()
	upResp, err := http.Post(baseURL+"/api/files/upload", mw.FormDataContentType(), &body)
	if err != nil {
		t.Fatalf("POST /api/files/upload failed: %v", err)
	}
	var upBody map[string]any
	_ = json.NewDecoder(upResp.Body).Decode(&upBody)
	upResp.Body.Close()
	if upBody["ok"] != true || upBody["path"] != "1:/custom_dir/note.txt" {
		t.Fatalf("unexpected upload response: %+v", upBody)
	}

	// Download uploaded file
	dlResp, err := http.Get(baseURL + "/api/files/download?path=1:/custom_dir/note.txt")
	if err != nil {
		t.Fatalf("GET /api/files/download failed: %v", err)
	}
	dlBytes, _ := io.ReadAll(dlResp.Body)
	dlResp.Body.Close()
	if dlResp.StatusCode != http.StatusOK || string(dlBytes) != "hello arkepass" {
		t.Fatalf("unexpected download status=%d body=%q", dlResp.StatusCode, string(dlBytes))
	}

	// Refusing deletion of protected system config
	delProtResp, err := http.Post(baseURL+"/api/files/delete", "application/json", strings.NewReader(`{"path":"1:/epass_cfg_a.bin"}`))
	if err != nil {
		t.Fatalf("POST /api/files/delete (protected) failed: %v", err)
	}
	var delProtBody map[string]any
	_ = json.NewDecoder(delProtResp.Body).Decode(&delProtBody)
	delProtResp.Body.Close()
	if delProtBody["error"] == nil || delProtBody["ok"] == true {
		t.Fatalf("expected protected delete error, got %+v", delProtBody)
	}

	// Deleting normal user file succeeds
	delResp, err := http.Post(baseURL+"/api/files/delete", "application/json", strings.NewReader(`{"path":"1:/custom_dir/note.txt"}`))
	if err != nil {
		t.Fatalf("POST /api/files/delete failed: %v", err)
	}
	var delBody map[string]any
	_ = json.NewDecoder(delResp.Body).Decode(&delBody)
	delResp.Body.Close()
	if delBody["ok"] != true {
		t.Fatalf("expected delete ok, got %+v", delBody)
	}
	if _, stillThere := dev.files["custom_dir/note.txt"]; stillThere {
		t.Fatalf("expected custom_dir/note.txt removed from mock EPM device")
	}
}

func TestEPMClientPersistenceAndFastProbe(t *testing.T) {
	dev := newMockEPMDevice()
	openCount := 0
	SetEPMTransportOpener(func() (EPMTransport, error) {
		openCount++
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	svc := NewAppStoreService()
	if _, err := svc.Probe(); err != nil {
		t.Fatalf("first Probe failed: %v", err)
	}
	if _, err := svc.ExecCommandTimeout("ui key 3", 2000); err != nil {
		t.Fatalf("first ExecCommandTimeout failed: %v", err)
	}
	if _, err := svc.ExecCommandTimeout("ui key 2", 2000); err != nil {
		t.Fatalf("second ExecCommandTimeout failed: %v", err)
	}
	if _, err := svc.Probe(); err != nil {
		t.Fatalf("second Probe failed: %v", err)
	}
	if openCount != 1 {
		t.Fatalf("expected persistent EPMClient to open once across Probe+Exec calls, got %d opens", openCount)
	}
}

func TestMultiDeviceSwitchClearsPreviousWiFiAndCaches(t *testing.T) {
	// Device A: B0.1 with Wi-Fi 192.168.0.98, bambulab.txt, and B0.1 apps
	devA := newMockEPMDevice()
	devA.model = `ArkEPass B0.1 (10" 800x1280)`
	devA.screen = "800x1280"
	devA.display = "800x1280 rev=4 scr=6"
	devA.files["assets/bambulab.txt"] = []byte("ip=192.168.0.55\nserial=01P00A0001\naccess_code=12345678\n")
	devA.cmdHandlers["wifi status"] = "state=CONNECTED hw_ready=1 ssid=Studio24G ip=192.168.0.98 gw=192.168.0.1 rssi=-48\n"
	devA.cmdHandlers["app list"] = "apps: bambu_panel usb_cast pc_monitor\n"
	devA.cmdHandlers["bootapp"] = "boot_app=bambu_panel\n"
	devA.cmdHandlers["ota status"] = "booted=A confirmed=A slotA=VALID(ArkEPass-Lite-v1.3.1) slotB=EMPTY\n"

	// Device B: Standard v0.6 without Wi-Fi or bambulab.txt
	devB := newMockEPMDevice()
	devB.model = "ArkEPass F1C200s v0.6"
	devB.screen = "360x640"
	devB.display = "360x640 rev=3 scr=0"
	devB.cmdHandlers["wifi status"] = "state=DISCONNECTED hw_ready=0 ssid= ip=0.0.0.0 gw=0.0.0.0 rssi=0\n"
	devB.cmdHandlers["app list"] = "apps: epass bilibili\n"
	devB.cmdHandlers["bootapp"] = "boot_app=none\n"
	devB.cmdHandlers["ota status"] = "booted=B confirmed=B slotA=VALID(ArkEPass-RTOS-v1.3.0) slotB=VALID(ArkEPass-RTOS-v1.3.1)\n"

	entries := []EPMDeviceEntry{
		{ID: "EP-0203-44DC0DD1", Serial: "EP-0203-44DC0DD1", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-44dc0dd1#{guid}`, Label: "EP-0203-44DC0DD1"},
		{ID: "EP-0203-A2552492", Serial: "EP-0203-A2552492", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-a2552492#{guid}`, Label: "EP-0203-A2552492"},
	}

	SetEPMDeviceEnumerator(func() []EPMDeviceEntry {
		cp := make([]EPMDeviceEntry, len(entries))
		copy(cp, entries)
		return cp
	})
	defer SetEPMDeviceEnumerator(nil)

	SetEPMTransportOpener(func() (EPMTransport, error) {
		chosen, ok := ResolveSelectedEPMDevice(entries, GetSelectedEPMDeviceID())
		if !ok {
			return nil, io.EOF
		}
		setLastOpenedEPMDevice(chosen)
		if chosen.ID == "EP-0203-A2552492" {
			return devB, nil
		}
		return devA, nil
	})
	defer func() {
		_ = SetSelectedEPMDeviceID("")
		SetEPMTransportOpener(nil)
	}()
	_ = SetSelectedEPMDeviceID("EP-0203-44DC0DD1")

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Seed Device A as active with Wi-Fi HTTP IP 192.168.0.98 & full cached state
	if _, _, _, err := app.SelectEPMDevice("EP-0203-44DC0DD1"); err != nil {
		t.Fatalf("initial SelectEPMDevice(A) failed: %v", err)
	}
	app.mu.Lock()
	app.targetIP = "192.168.0.98"
	app.rndis = rndisStatus{
		Online: true,
		IP:     "192.168.0.98",
		Model:  devA.model,
		Screen: "800x1280",
	}
	app.httpOTA = OTAStatusInfo{Available: true, BootedSlot: "A", SlotATag: "ArkEPass-Lite-v1.3.1"}
	app.mu.Unlock()

	// Switch to Device B via POST /api/device/select
	selResp, err := http.Post(baseURL+"/api/device/select", "application/json", strings.NewReader(`{"id":"EP-0203-A2552492"}`))
	if err != nil {
		t.Fatalf("POST /api/device/select failed: %v", err)
	}
	var selBody map[string]any
	_ = json.NewDecoder(selResp.Body).Decode(&selBody)
	selResp.Body.Close()

	if selBody["ok"] != true ||
		selBody["selected_id"] != "EP-0203-A2552492" ||
		selBody["serial"] != "EP-0203-A2552492" ||
		selBody["model"] != "ArkEPass F1C200s v0.6" ||
		selBody["screen"] != "360x640" {
		t.Fatalf("unexpected /api/device/select summary: %+v", selBody)
	}

	// Verify GET /api/state has zero leftover Wi-Fi/HTTP/Bambu/remoteApps from Device A
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	_ = json.NewDecoder(stResp.Body).Decode(&st)
	stResp.Body.Close()

	rndisObj, _ := st["rndis"].(map[string]any)
	if rndisObj["online"] != false || rndisObj["target_ip"] != DefaultDeviceIP || rndisObj["is_wifi_ip"] != false {
		t.Fatalf("stale rndis/wifi IP leaked after device switch: %+v", rndisObj)
	}

	wifiObj, _ := st["wifi"].(map[string]any)
	wifiSt, _ := wifiObj["status"].(map[string]any)
	if wifiObj["has_ip"] != false || wifiSt["ip"] == "192.168.0.98" {
		t.Fatalf("stale wifi status leaked after device switch: %+v", wifiObj)
	}

	bambuObj, _ := st["bambu"].(map[string]any)
	bambuCfg, _ := bambuObj["device_cfg"].(map[string]any)
	if bambuCfg["found"] != false {
		t.Fatalf("stale bambuDeviceCfg leaked after device switch: %+v", bambuCfg)
	}

	remoteObj, _ := st["remote"].(map[string]any)
	if remoteObj["boot_app"] != "none" {
		t.Fatalf("expected Device B boot_app=none, got %+v", remoteObj)
	}
	remApps, _ := remoteObj["apps"].([]any)
	for _, a := range remApps {
		if a == "usb_cast" || a == "bambu_panel" {
			t.Fatalf("stale Device A remoteApps leaked into Device B: %+v", remApps)
		}
	}

	epmObj, _ := st["epm"].(map[string]any)
	if epmObj["model"] != "ArkEPass F1C200s v0.6" || epmObj["serial"] != "EP-0203-A2552492" {
		t.Fatalf("unexpected epm state after switch: %+v", epmObj)
	}
	devs, _ := epmObj["devices"].([]any)
	modelByID := map[string]string{}
	for _, item := range devs {
		if m, ok := item.(map[string]any); ok {
			id, _ := m["id"].(string)
			mod, _ := m["model"].(string)
			modelByID[id] = mod
		}
	}
	if modelByID["EP-0203-44DC0DD1"] != devA.model || modelByID["EP-0203-A2552492"] != devB.model {
		t.Fatalf("expected both devices to retain cached models in epm.devices, got %+v", modelByID)
	}
}

type exclusiveWinUSBTransport struct {
	*mockEPMDevice
	onClose func()
}

func (e *exclusiveWinUSBTransport) Close() error {
	if e.onClose != nil {
		e.onClose()
	}
	return e.mockEPMDevice.Close()
}

func TestExclusiveWinUSBHandleSingleOpenAcrossAllOperations(t *testing.T) {
	dev := newMockEPMDevice()
	dev.dirs["apps"] = []string{"bambu_panel"}
	dev.files["apps/bambu_panel/manifest.json"] = []byte(`{"slug":"bambu_panel","name":"拓竹副屏","version":"1.0.0"}`)
	dev.cmdHandlers["app reload"] = "reloaded 1 apps"
	dev.cmdHandlers["ui key 3"] = "OK"

	var (
		mu                sync.Mutex
		handleOpen        bool
		openCount         int
		accessDeniedCount int
	)

	SetEPMTransportOpener(func() (EPMTransport, error) {
		mu.Lock()
		defer mu.Unlock()
		if handleOpen {
			accessDeniedCount++
			return nil, fmt.Errorf("打开 WinUSB 设备失败: Access is denied.")
		}
		handleOpen = true
		openCount++
		return &exclusiveWinUSBTransport{
			mockEPMDevice: dev,
			onClose: func() {
				mu.Lock()
				handleOpen = false
				mu.Unlock()
			},
		}, nil
	})
	defer SetEPMTransportOpener(nil)

	cacheDir := t.TempDir()
	bambuDir := filepath.Join(cacheDir, "bambu_panel")
	if err := os.MkdirAll(bambuDir, 0o755); err != nil {
		t.Fatalf("mkdir temp app cache failed: %v", err)
	}
	fakeEpapp := make([]byte, 80)
	copy(fakeEpapp[0:4], "EPAP")
	if err := os.WriteFile(filepath.Join(bambuDir, "app.epapp"), fakeEpapp, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(bambuDir, "manifest.json"), []byte(`{"slug":"bambu_panel","name":"拓竹副屏","version":"1.3.1"}`), 0o644); err != nil {
		t.Fatal(err)
	}

	svc := NewAppStoreService()
	svc.SetCloudAppDownloader(cacheDir, nil)
	defer svc.CloseClient()

	// 1. ProbeFull opens the single persistent WinUSB handle
	if _, err := svc.ProbeFull(); err != nil {
		t.Fatalf("ProbeFull failed: %v", err)
	}

	// 2. ReadBambuConfig when missing must return error WITHOUT closing or double-opening handle
	if _, err := svc.ReadBambuConfig(); err == nil {
		t.Fatalf("expected missing bambulab.txt error on first ReadBambuConfig")
	}

	// 3. UploadBambuConfig + ReadBambuConfig reuse the same handle
	bambuTxt := []byte("ip=192.168.1.20\nserial=01P00A9999\naccess_code=87654321\n")
	if err := svc.UploadBambuConfig(bambuTxt, nil); err != nil {
		t.Fatalf("UploadBambuConfig failed: %v", err)
	}
	cfg, err := svc.ReadBambuConfig()
	if err != nil || !cfg.Found || cfg.IP != "192.168.1.20" {
		t.Fatalf("ReadBambuConfig after upload failed: cfg=%+v err=%v", cfg, err)
	}

	// 4. InstallSelected reuses the same handle (select first catalog entry with binary)
	svc.mu.Lock()
	targetIdx := -1
	for i := range svc.catalog {
		svc.catalog[i].Selected = false
		if len(svc.catalog[i].EpappBin) > 0 && targetIdx < 0 {
			targetIdx = i
			svc.catalog[i].Selected = true
		}
	}
	svc.mu.Unlock()
	if targetIdx < 0 {
		t.Fatalf("expected at least one bundled app with EpappBin in catalog")
	}
	instDone := make(chan struct{})
	var instErr string
	svc.InstallSelected(func(pct int, stage, line string) {
		if strings.Contains(line, "Access is denied") || strings.Contains(stage, "失败") {
			instErr = stage + " | " + line
		}
	}, func() { close(instDone) })
	<-instDone
	if instErr != "" {
		t.Fatalf("InstallSelected reported error: %s", instErr)
	}

	// 5. UpdateOutdated reuses the same handle (seed older manifest on device, ProbeFull, then UpdateOutdated)
	dev.mu.Lock()
	dev.files["apps/bambu_panel/manifest.json"] = []byte(`{"slug":"bambu_panel","name":"拓竹副屏","version":"0.0.1"}`)
	dev.mu.Unlock()
	if _, err := svc.ProbeFull(); err != nil {
		t.Fatalf("ProbeFull before UpdateOutdated failed: %v", err)
	}
	updDone := make(chan struct{})
	var updErr string
	cnt := svc.UpdateOutdated(func(pct int, stage, line string) {
		if strings.Contains(line, "Access is denied") || strings.Contains(stage, "失败") {
			updErr = stage + " | " + line
		}
	}, func() { close(updDone) })
	if cnt == 0 {
		t.Fatalf("expected UpdateOutdated to find >=1 outdated app")
	}
	<-updDone
	if updErr != "" {
		t.Fatalf("UpdateOutdated reported error: %s", updErr)
	}

	// 6. ListFiles + ExecCommandTimeout reuse the exact same single handle
	if _, _, _, entries, err := svc.ListFiles("1:/"); err != nil || len(entries) == 0 {
		t.Fatalf("ListFiles failed: entries=%d err=%v", len(entries), err)
	}
	if out, err := svc.ExecCommandTimeout("ui key 3", 2000); err != nil || strings.TrimSpace(out) != "OK" {
		t.Fatalf("ExecCommandTimeout failed: out=%q err=%v", out, err)
	}

	mu.Lock()
	gotOpens := openCount
	gotDenied := accessDeniedCount
	mu.Unlock()
	if gotDenied != 0 {
		t.Fatalf("exclusive WinUSB handle violated: %d Access is denied errors occurred", gotDenied)
	}
	if gotOpens != 1 {
		t.Fatalf("expected exactly 1 WinUSB handle open across entire workflow, got %d", gotOpens)
	}
}

type staleFrameTrackingTransport struct {
	*mockEPMDevice
	staleFrames [][]byte
	timeouts    []uint32
}

func (s *staleFrameTrackingTransport) SetReadTimeout(timeoutMs uint32) error {
	s.timeouts = append(s.timeouts, timeoutMs)
	return s.mockEPMDevice.SetReadTimeout(timeoutMs)
}

func (s *staleFrameTrackingTransport) Write(p []byte) (int, error) {
	if len(s.staleFrames) > 0 {
		// Prepend stale late responses from an earlier timed-out request before real reply.
		s.mockEPMDevice.mu.Lock()
		for _, sf := range s.staleFrames {
			s.mockEPMDevice.txBuf.Write(sf)
		}
		s.staleFrames = nil
		s.mockEPMDevice.mu.Unlock()
	}
	return s.mockEPMDevice.Write(p)
}

func TestEPMDeleteTimeoutAndStaleResponseResync(t *testing.T) {
	dev := newMockEPMDevice()
	dev.files["assets/op1/loop.mp4"] = []byte("video")
	dev.files["assets/op2/loop.mp4"] = []byte("video2")
	tr := &staleFrameTrackingTransport{mockEPMDevice: dev}
	cli := NewEPMClient(tr)

	// 1. DeletePath must extend read timeout to epmDeleteTimeoutMs (60s) and restore 20s afterward.
	if err := cli.DeletePath("assets/op1/loop.mp4"); err != nil {
		t.Fatalf("DeletePath failed: %v", err)
	}
	if len(tr.timeouts) < 2 || tr.timeouts[0] != epmDeleteTimeoutMs || tr.timeouts[len(tr.timeouts)-1] != epmDefaultTimeoutMs {
		t.Fatalf("expected DeletePath timeout sequence [%d, ..., %d], got %v",
			epmDeleteTimeoutMs, epmDefaultTimeoutMs, tr.timeouts)
	}

	// 2. Simulate 2 late stale frames (reqID < current reqSeq) lingering in Bulk IN before ListDir reply.
	stale1 := epmEncodeFrame(epmMsgStatus, 0, epmEncodeKV([]epmKV{{Key: "status", Val: "ok"}}))
	stale2 := epmEncodeFrame(epmMsgError, cli.reqSeq-1, epmEncodeKV([]epmKV{{Key: "message", Val: "late stale"}}))
	tr.staleFrames = [][]byte{stale1, stale2}

	dirs, err := cli.ListDirs("assets")
	if err != nil {
		t.Fatalf("ListDirs failed after stale frames: %v", err)
	}
	if len(dirs) == 0 {
		t.Fatalf("expected non-empty dirs after draining stale frames, got %v", dirs)
	}
}

func TestInstallOperatorZipUploadsEPConfigLastAndReloads(t *testing.T) {
	dev := newMockEPMDevice()
	dev.cmdHandlers["prts reload"] = "PRTS reload rc=0 ops=2\n"
	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	zipPath := filepath.Join(t.TempDir(), "lappland_alter.zip")
	zipData := makeZipBytes(t, map[string][]byte{
		"epconfig.json": []byte(`{"version":3,"uuid":"11111111-2222-4333-8444-555555555555","name":"Lappland","loop":{"file":"loop.mp4"}}`),
		"icon.png":      []byte("PNG_ICON"),
		"intro.mp4":     []byte("INTRO_VIDEO_DATA"),
		"logo.png":      []byte("LOGO_PNG"),
		"loop.mp4":      []byte("LOOP_VIDEO_DATA"),
	})
	if err := os.WriteFile(zipPath, zipData, 0644); err != nil {
		t.Fatal(err)
	}

	svc := NewAppStoreService()
	doneCh := make(chan error, 1)
	if err := svc.InstallOperatorZip("lappland_alter", "荒芜拉普兰德", zipPath, false, nil, func(err error) {
		doneCh <- err
	}); err != nil {
		t.Fatalf("InstallOperatorZip failed to start: %v", err)
	}
	select {
	case err := <-doneCh:
		if err != nil {
			t.Fatalf("InstallOperatorZip returned error: %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("InstallOperatorZip timed out")
	}

	dev.mu.Lock()
	order := append([]string(nil), dev.putOrder...)
	cmds := append([]string(nil), dev.commands...)
	dev.mu.Unlock()

	if len(order) != 5 {
		t.Fatalf("expected 5 uploaded files, got %d: %v", len(order), order)
	}
	last := order[len(order)-1]
	if last != "assets/lappland_alter/epconfig.json" {
		t.Fatalf("expected epconfig.json to be strictly the LAST uploaded file, got upload order: %v", order)
	}
	foundReload := false
	for _, cmd := range cmds {
		if cmd == "prts reload" {
			foundReload = true
			break
		}
	}
	if !foundReload {
		t.Fatalf("expected prts reload command after operator upload, got commands: %v", cmds)
	}
}
