package core

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"net/http"
	"strconv"
	"testing"
)

func buildMockScreenFramePayload(w, h, fmtCode uint16, seq uint32, pixels []byte) []byte {
	buf := make([]byte, epmScreenFrameHdrSize+len(pixels))
	binary.LittleEndian.PutUint16(buf[0:2], w)
	binary.LittleEndian.PutUint16(buf[2:4], h)
	binary.LittleEndian.PutUint16(buf[4:6], fmtCode)
	binary.LittleEndian.PutUint16(buf[6:8], 0)
	binary.LittleEndian.PutUint32(buf[8:12], seq)
	copy(buf[epmScreenFrameHdrSize:], pixels)
	return buf
}

func TestEPMParseScreenFrame(t *testing.T) {
	// 1. Valid 4x3 RGB565 LE frame
	wantPx := make([]byte, 4*3*2)
	for i := range wantPx {
		wantPx[i] = byte(i*17 + 3)
	}
	raw := buildMockScreenFramePayload(4, 3, epmScreenFmtRGB565LE, 42, wantPx)
	w, h, fmtCode, seq, gotPx, err := epmParseScreenFrame(raw)
	if err != nil {
		t.Fatalf("valid frame failed: %v", err)
	}
	if w != 4 || h != 3 || fmtCode != epmScreenFmtRGB565LE || seq != 42 {
		t.Fatalf("header mismatch: got %dx%d fmt=%d seq=%d", w, h, fmtCode, seq)
	}
	if !bytes.Equal(gotPx, wantPx) {
		t.Fatalf("pixel payload mismatch")
	}

	// 2. Boundary / malformed cases
	cases := []struct {
		name string
		body []byte
	}{
		{name: "empty", body: nil},
		{name: "short_header", body: make([]byte, epmScreenFrameHdrSize-1)},
		{name: "zero_width", body: buildMockScreenFramePayload(0, 16, epmScreenFmtRGB565LE, 1, nil)},
		{name: "zero_height", body: buildMockScreenFramePayload(16, 0, epmScreenFmtRGB565LE, 1, nil)},
		{name: "oversize_dim", body: buildMockScreenFramePayload(2049, 16, epmScreenFmtRGB565LE, 1, nil)},
		{name: "bad_format", body: buildMockScreenFramePayload(2, 2, 2, 1, make([]byte, 8))},
		{name: "truncated_pixels", body: buildMockScreenFramePayload(4, 4, epmScreenFmtRGB565LE, 1, make([]byte, 4*4*2-2))},
		{name: "extra_pixels", body: buildMockScreenFramePayload(4, 4, epmScreenFmtRGB565LE, 1, make([]byte, 4*4*2+2))},
	}
	for _, tc := range cases {
		if _, _, _, _, _, err := epmParseScreenFrame(tc.body); err == nil {
			t.Errorf("case %s: expected error, got nil", tc.name)
		}
	}
}

func TestEPMClientGetScreenFrame(t *testing.T) {
	dev := newMockEPMDevice()
	var gotMaxW, gotMaxH string
	wantPx := []byte{0x1F, 0x00, 0xE0, 0x07, 0x00, 0xF8, 0xFF, 0xFF} // 2x2 RGB565 LE
	dev.screenFrameFn = func(payload []byte) (uint16, []byte) {
		kv, err := epmDecodeKV(payload)
		if err != nil {
			return epmMsgError, epmEncodeKV([]epmKV{{Key: "message", Val: err.Error()}})
		}
		gotMaxW = kv["max_w"]
		gotMaxH = kv["max_h"]
		return epmMsgScreenFrame, buildMockScreenFramePayload(2, 2, epmScreenFmtRGB565LE, 7, wantPx)
	}

	c := NewEPMClient(dev)
	w, h, fmtCode, seq, px, err := c.GetScreenFrame(0, 0)
	if err != nil {
		t.Fatalf("GetScreenFrame default dims failed: %v", err)
	}
	if gotMaxW != "180" || gotMaxH != "320" {
		t.Fatalf("expected default max_w=180 max_h=320, got %q x %q", gotMaxW, gotMaxH)
	}
	if w != 2 || h != 2 || fmtCode != epmScreenFmtRGB565LE || seq != 7 || !bytes.Equal(px, wantPx) {
		t.Fatalf("unexpected frame result: %dx%d fmt=%d seq=%d len=%d", w, h, fmtCode, seq, len(px))
	}
	if len(dev.commands) != 0 || len(dev.putOrder) != 0 {
		t.Fatalf("GetScreenFrame must not execute CLI or write flash (cmds=%v puts=%v)", dev.commands, dev.putOrder)
	}
	if len(dev.timeouts) < 2 || dev.timeouts[0] != epmScreenTimeoutMs || dev.timeouts[len(dev.timeouts)-1] != epmDefaultTimeoutMs {
		t.Fatalf("expected read timeout 3000ms -> restored 20000ms, got %v", dev.timeouts)
	}

	// Unsupported firmware must return ErrScreenFrameUnsupported while preserving *epmDeviceError.
	oldDev := newMockEPMDevice()
	cOld := NewEPMClient(oldDev)
	_, _, _, _, _, err = cOld.GetScreenFrame(120, 200)
	if !errors.Is(err, ErrScreenFrameUnsupported) {
		t.Fatalf("expected ErrScreenFrameUnsupported, got %v", err)
	}
	var devErr *epmDeviceError
	if !errors.As(err, &devErr) {
		t.Fatalf("expected wrapped *epmDeviceError so withClient keeps USB handle open, got %T: %v", err, err)
	}
}

func TestWebUIScreenFrameEndpoint(t *testing.T) {
	dev := newMockEPMDevice()
	var reqW, reqH uint32
	wantPx := make([]byte, 16*8*2)
	for i := range wantPx {
		wantPx[i] = byte((i * 13) & 0xFF)
	}
	var seqCounter uint32
	dev.screenFrameFn = func(payload []byte) (uint16, []byte) {
		kv, _ := epmDecodeKV(payload)
		wv, _ := strconv.ParseUint(kv["max_w"], 10, 32)
		hv, _ := strconv.ParseUint(kv["max_h"], 10, 32)
		reqW = uint32(wv)
		reqH = uint32(hv)
		seqCounter++
		return epmMsgScreenFrame, buildMockScreenFramePayload(16, 8, epmScreenFmtRGB565LE, seqCounter, wantPx)
	}

	SetEPMTransportOpener(func() (EPMTransport, error) {
		return dev, nil
	})
	defer SetEPMTransportOpener(nil)

	app := newAppState()
	defer app.shutdown()

	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer srv.Close()

	// 1. Disconnected device -> 503 Service Unavailable
	resp503, err := http.Get(baseURL + "/api/epm/screen_frame")
	if err != nil {
		t.Fatalf("GET /api/epm/screen_frame (disconnected) failed: %v", err)
	}
	resp503.Body.Close()
	if resp503.StatusCode != http.StatusServiceUnavailable {
		t.Fatalf("disconnected status = %d, want 503", resp503.StatusCode)
	}

	// 2. Connect mock device -> 200 OK with exact binary headers & pixels
	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("mock EPM Probe failed: %v", err)
	}
	resp200, err := http.Get(baseURL + "/api/epm/screen_frame?w=160&h=240")
	if err != nil {
		t.Fatalf("GET /api/epm/screen_frame (connected) failed: %v", err)
	}
	body, _ := io.ReadAll(resp200.Body)
	resp200.Body.Close()
	if resp200.StatusCode != http.StatusOK {
		t.Fatalf("connected status = %d, want 200 (body=%q)", resp200.StatusCode, string(body))
	}
	if reqW != 160 || reqH != 240 {
		t.Fatalf("query params not forwarded: got max_w=%d max_h=%d, want 160x240", reqW, reqH)
	}
	if ct := resp200.Header.Get("Content-Type"); ct != "application/octet-stream" {
		t.Fatalf("Content-Type = %q, want application/octet-stream", ct)
	}
	if cc := resp200.Header.Get("Cache-Control"); cc != "no-store" {
		t.Fatalf("Cache-Control = %q, want no-store", cc)
	}
	if resp200.Header.Get("X-Frame-Width") != "16" ||
		resp200.Header.Get("X-Frame-Height") != "8" ||
		resp200.Header.Get("X-Frame-Format") != "rgb565le" ||
		resp200.Header.Get("X-Frame-Seq") != "1" {
		t.Fatalf("unexpected frame headers: w=%q h=%q fmt=%q seq=%q",
			resp200.Header.Get("X-Frame-Width"),
			resp200.Header.Get("X-Frame-Height"),
			resp200.Header.Get("X-Frame-Format"),
			resp200.Header.Get("X-Frame-Seq"))
	}
	if !bytes.Equal(body, wantPx) {
		t.Fatalf("body length=%d mismatch want=%d", len(body), len(wantPx))
	}

	// 3. Unsupported firmware -> 501 Not Implemented
	dev.screenFrameFn = nil
	resp501, err := http.Get(baseURL + "/api/epm/screen_frame")
	if err != nil {
		t.Fatalf("GET /api/epm/screen_frame (unsupported) failed: %v", err)
	}
	resp501.Body.Close()
	if resp501.StatusCode != http.StatusNotImplemented {
		t.Fatalf("unsupported status = %d, want 501", resp501.StatusCode)
	}
}
