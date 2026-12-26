package arkepassmobile

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"hash/crc32"
	"io"
	"net/http"
	"strings"
	"sync"
	"testing"

	"arkepass-flasher/core"
)

type fakeAndroidBulk struct {
	mu          sync.Mutex
	connected   bool
	closed      bool
	selectedID  string
	devicesJSON string
	writeChunks []int
	lastTimeout int
	rxBuf       bytes.Buffer
	txBuf       bytes.Buffer
}

func (f *fakeAndroidBulk) IsConnected() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.connected
}

func (f *fakeAndroidBulk) Open() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.connected = true
	f.closed = false
	return true
}

func (f *fakeAndroidBulk) Close() {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.connected = false
	f.closed = true
}

func (f *fakeAndroidBulk) ListDevicesJSON() string {
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.devicesJSON != "" {
		return f.devicesJSON
	}
	return `[{"id":"EP-0203-ANDROID1","serial":"EP-0203-ANDROID1","path":"/dev/bus/usb/001/002","label":"EP-0203-ANDROID1","active":true}]`
}

func (f *fakeAndroidBulk) SelectDevice(deviceID string) bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.selectedID = deviceID
	return true
}

type fakeAndroidFEL struct {
	mu        sync.Mutex
	present   bool
	connected bool
	closed    bool
	txBuf     bytes.Buffer
}

func (f *fakeAndroidFEL) HasDevice() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.present
}

func (f *fakeAndroidFEL) IsConnected() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.connected
}

func (f *fakeAndroidFEL) Open() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	if !f.present {
		return false
	}
	f.connected = true
	f.closed = false
	return true
}

func (f *fakeAndroidFEL) Close() {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.connected = false
	f.closed = true
}

func (f *fakeAndroidFEL) WriteBulk(data []byte, timeoutMs int32) (int32, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if len(data) == 36 && string(data[0:4]) == "AWUC" {
		dir := binary.LittleEndian.Uint16(data[16:18])
		reqLen := binary.LittleEndian.Uint32(data[8:12])
		if dir == 0x0011 { // AW_USB_READ
			if reqLen == 32 {
				ver := make([]byte, 32)
				copy(ver[0:8], "AWUSBFEX")
				binary.LittleEndian.PutUint32(ver[8:12], 0x00166300)
				f.txBuf.Write(ver)
			} else if reqLen == 8 {
				f.txBuf.Write(make([]byte, 8))
			}
			awus := make([]byte, 13)
			copy(awus[0:4], "AWUS")
			f.txBuf.Write(awus)
		}
	} else if len(data) == 16 {
		awus := make([]byte, 13)
		copy(awus[0:4], "AWUS")
		f.txBuf.Write(awus)
	}
	return int32(len(data)), nil
}

func (f *fakeAndroidFEL) ReadBulk(maxLen int32, timeoutMs int32) ([]byte, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.txBuf.Len() == 0 {
		return nil, errors.New("eof")
	}
	n := int(maxLen)
	if f.txBuf.Len() < n {
		n = f.txBuf.Len()
	}
	out := make([]byte, n)
	_, _ = f.txBuf.Read(out)
	return out, nil
}

func encodeTestEPMFrame(msgType uint16, reqID uint32, payload []byte) []byte {
	pkt := make([]byte, 24+len(payload))
	binary.LittleEndian.PutUint32(pkt[0:4], 0x45504153)
	binary.LittleEndian.PutUint16(pkt[4:6], 1)
	binary.LittleEndian.PutUint16(pkt[6:8], msgType)
	binary.LittleEndian.PutUint32(pkt[12:16], reqID)
	binary.LittleEndian.PutUint32(pkt[16:20], uint32(len(payload)))
	if len(payload) > 0 {
		binary.LittleEndian.PutUint32(pkt[20:24], crc32.ChecksumIEEE(payload))
		copy(pkt[24:], payload)
	}
	return pkt
}

func encodeTestKV(kvs [][2]string) []byte {
	var b bytes.Buffer
	var tmp [4]byte
	binary.LittleEndian.PutUint16(tmp[0:2], uint16(len(kvs)))
	b.Write(tmp[0:2])
	for _, kv := range kvs {
		binary.LittleEndian.PutUint16(tmp[0:2], uint16(len(kv[0])))
		binary.LittleEndian.PutUint16(tmp[2:4], uint16(len(kv[1])))
		b.Write(tmp[0:4])
		b.WriteString(kv[0])
		b.WriteString(kv[1])
	}
	return b.Bytes()
}

func (f *fakeAndroidBulk) WriteBulk(data []byte, timeoutMs int32) (int32, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if !f.connected {
		return 0, errors.New("not connected")
	}
	f.writeChunks = append(f.writeChunks, len(data))
	f.rxBuf.Write(data)

	for f.rxBuf.Len() >= 24 {
		raw := f.rxBuf.Bytes()
		if binary.LittleEndian.Uint32(raw[0:4]) != 0x45504153 {
			return int32(len(data)), errors.New("bad magic")
		}
		msgType := binary.LittleEndian.Uint16(raw[6:8])
		reqID := binary.LittleEndian.Uint32(raw[12:16])
		plen := int(binary.LittleEndian.Uint32(raw[16:20]))
		if f.rxBuf.Len() < 24+plen {
			break
		}
		frame := make([]byte, 24+plen)
		_, _ = f.rxBuf.Read(frame)
		switch msgType {
		case 1: // Hello
			f.txBuf.Write(encodeTestEPMFrame(2, reqID, nil))
		case 30: // DevInfo
			body := encodeTestKV([][2]string{
				{"model", "ArkEPass Android Test"},
				{"kernel", "FreeRTOS v1.2.0"},
				{"platform", "suniv"},
				{"arch", "arm926ej-s"},
				{"nand_total_bytes", "134217728"},
				{"nand_free_bytes", "67108864"},
			})
			f.txBuf.Write(encodeTestEPMFrame(30, reqID, body))
		default:
			f.txBuf.Write(encodeTestEPMFrame(2, reqID, nil))
		}
	}
	return int32(len(data)), nil
}

func (f *fakeAndroidBulk) ReadBulk(maxLen int32, timeoutMs int32) ([]byte, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.lastTimeout = int(timeoutMs)
	if !f.connected {
		return nil, errors.New("not connected")
	}
	if f.txBuf.Len() == 0 {
		return nil, errors.New("timeout")
	}
	n := int(maxLen)
	if f.txBuf.Len() < n {
		n = f.txBuf.Len()
	}
	out := make([]byte, n)
	_, _ = f.txBuf.Read(out)
	return out, nil
}

func TestMobileServerAndBulkBridge(t *testing.T) {
	fake := &fakeAndroidBulk{connected: true}
	tmpDir := t.TempDir()

	url, err := StartServer(tmpDir, fake)
	if err != nil {
		t.Fatalf("StartServer failed: %v", err)
	}
	defer StopServer()

	if !IsRunning() || CurrentURL() != url {
		t.Fatalf("expected running server at %q, got running=%v url=%q", url, IsRunning(), CurrentURL())
	}
	if !strings.HasSuffix(url, "/?mobile=1") {
		t.Fatalf("expected mobile URL suffix, got %q", url)
	}

	// Verify embedded 4-tab WebUI HTML is served
	resp, err := http.Get(url)
	if err != nil {
		t.Fatalf("GET %s failed: %v", url, err)
	}
	htmlBytes, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("unexpected status %d", resp.StatusCode)
	}
	html := string(htmlBytes)
	for _, needle := range []string{
		`id="mob-dev-seg-wrap"`,
		`id="mob-res-seg-wrap"`,
		`id="mob-ota-cloud-card"`,
		`id="mob-status-pill"`,
		`id="page-about"`,
		`EP设备管理器`,
		`__epHandleBack`,
	} {
		if !strings.Contains(html, needle) {
			t.Fatalf("embedded mobile 4-tab HTML missing expected element %s", needle)
		}
	}

	// Verify /api/state responds cleanly
	baseURL := strings.TrimSuffix(url, "/?mobile=1")
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	if err := json.NewDecoder(stResp.Body).Decode(&st); err != nil {
		stResp.Body.Close()
		t.Fatalf("decode /api/state failed: %v", err)
	}
	stResp.Body.Close()
	if _, ok := st["capabilities"]; !ok {
		t.Fatalf("expected capabilities field in /api/state")
	}

	// Verify core.OpenEPMClient routes through the Android BulkTransport bridge
	client, err := core.OpenEPMClient()
	if err != nil {
		t.Fatalf("OpenEPMClient failed: %v", err)
	}
	if err := client.Hello(); err != nil {
		client.Close()
		t.Fatalf("EPM Hello over Android bridge failed: %v", err)
	}
	info, err := client.DevInfo()
	client.Close()
	if err != nil {
		t.Fatalf("EPM DevInfo over Android bridge failed: %v", err)
	}
	if info.Model != "ArkEPass Android Test" || info.NANDTotalBytes != 134217728 {
		t.Fatalf("unexpected DevInfo: %+v", info)
	}

	// Verify multi-device listing and selection over Android BulkTransport bridge
	fake.mu.Lock()
	fake.devicesJSON = `[
		{"id":"EP-0203-ANDROID1","serial":"EP-0203-ANDROID1","path":"/dev/bus/usb/001/002","label":"EP-0203-ANDROID1","active":true},
		{"id":"EP-0203-ANDROID2","serial":"EP-0203-ANDROID2","path":"/dev/bus/usb/001/003","label":"EP-0203-ANDROID2","active":false}
	]`
	fake.mu.Unlock()
	if listed := core.ListEPMDevices(); len(listed) != 2 {
		t.Fatalf("expected 2 Android EPM devices from ListEPMDevices, got %d (%+v)", len(listed), listed)
	}
	selResp, err := http.Post(baseURL+"/api/device/select", "application/json", strings.NewReader(`{"id":"EP-0203-ANDROID2"}`))
	if err != nil {
		t.Fatalf("POST /api/device/select failed: %v", err)
	}
	var selRes map[string]any
	_ = json.NewDecoder(selResp.Body).Decode(&selRes)
	selResp.Body.Close()
	if selRes["ok"] != true || selRes["selected_id"] != "EP-0203-ANDROID2" {
		t.Fatalf("unexpected mobile /api/device/select response: %+v", selRes)
	}
	fake.mu.Lock()
	gotSel := fake.selectedID
	fake.mu.Unlock()
	if gotSel != "EP-0203-ANDROID2" {
		t.Fatalf("expected Android BulkTransport SelectDevice called with EP-0203-ANDROID2, got %q", gotSel)
	}

	// Verify >16KB write is chunked into <=16384 byte USB URBs using an isolated transport
	// so background probes on srvHub cannot interleave frames into the chunk test buffer.
	chunkFake := &fakeAndroidBulk{connected: true}
	hub := newAndroidTransportHub(chunkFake)
	sess, err := hub.openSession()
	if err != nil {
		t.Fatalf("openSession failed: %v", err)
	}
	bigPayload := make([]byte, 40000)
	if _, err := sess.Write(encodeTestEPMFrame(1, 99, bigPayload)); err != nil {
		t.Fatalf("chunked Write failed: %v", err)
	}
	chunkFake.mu.Lock()
	chunks := append([]int(nil), chunkFake.writeChunks...)
	chunkFake.mu.Unlock()
	if len(chunks) < 3 {
		t.Fatalf("expected >=3 bulk chunks for 40KB payload, got %v", chunks)
	}
	for _, c := range chunks {
		if c > maxAndroidBulkChunk {
			t.Fatalf("chunk %d exceeded Android 16KB URB limit", c)
		}
	}
	_ = sess.Close()

	// Verify Android USB OTG FEL bridge registration & VerifyDevice roundtrip
	felFake := &fakeAndroidFEL{present: true}
	SetFELTransport(felFake)
	if !core.HasFELTransportOpener() {
		t.Fatalf("expected core.HasFELTransportOpener() == true after SetFELTransport")
	}
	felSt := core.ProbeFELViaTransport()
	if !felSt.Connected || felSt.ChipID != 0x00166300 {
		t.Fatalf("unexpected ProbeFELViaTransport result: %+v", felSt)
	}

	TriggerProbe()
	StopServer()
	if IsRunning() {
		t.Fatalf("expected server stopped")
	}
	if !fake.closed {
		t.Fatalf("expected StopServer to close underlying BulkTransport")
	}
	if !felFake.closed {
		t.Fatalf("expected StopServer to close underlying FELTransport")
	}
}
