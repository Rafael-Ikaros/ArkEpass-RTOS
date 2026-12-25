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
	mu           sync.Mutex
	connected    bool
	closed       bool
	writeChunks  []int
	lastTimeout  int
	rxBuf        bytes.Buffer
	txBuf        bytes.Buffer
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

	// Verify >16KB write is chunked into <=16384 byte USB URBs
	hub := newAndroidTransportHub(fake)
	sess, err := hub.openSession()
	if err != nil {
		t.Fatalf("openSession failed: %v", err)
	}
	bigPayload := make([]byte, 40000)
	fake.mu.Lock()
	fake.writeChunks = nil
	fake.mu.Unlock()
	if _, err := sess.Write(encodeTestEPMFrame(1, 99, bigPayload)); err != nil {
		t.Fatalf("chunked Write failed: %v", err)
	}
	fake.mu.Lock()
	chunks := append([]int(nil), fake.writeChunks...)
	fake.mu.Unlock()
	if len(chunks) < 3 {
		t.Fatalf("expected >=3 bulk chunks for 40KB payload, got %v", chunks)
	}
	for _, c := range chunks {
		if c > maxAndroidBulkChunk {
			t.Fatalf("chunk %d exceeded Android 16KB URB limit", c)
		}
	}
	_ = sess.Close()

	TriggerProbe()
	StopServer()
	if IsRunning() {
		t.Fatalf("expected server stopped")
	}
	if !fake.closed {
		t.Fatalf("expected StopServer to close underlying BulkTransport")
	}
}
