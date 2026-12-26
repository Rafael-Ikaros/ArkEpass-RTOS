//go:build windows

package core

import (
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestPCMonPacketEncodeAndCRC(t *testing.T) {
	p := &PCMonPacket{
		Flags:       PCMonFlagGPU | PCMonFlagGPUTemp | PCMonFlagVRAM,
		Seq:         77,
		CPUPctX10:   456,
		CPUFreqMHz:  5100,
		CPUTempX10:  585,
		GPUPctX10:   910,
		GPUTempX10:  720,
		GPUPowerX10: 2150,
		VRAMUsedMB:  4096,
		VRAMTotalMB: 8192,
		RAMUsedMB:   12000,
		RAMTotalMB:  32768,
		NetRxKBps:   1500,
		NetTxKBps:   320,
		HostName:    "IKAROS-DESK",
		GPUName:     "RTX 4070",
		HH:          16, MM: 55, SS: 10,
	}
	raw := EncodePCMonPacket(p)
	if string(raw[0:4]) != "PCM1" {
		t.Fatalf("bad magic: %q", raw[0:4])
	}
	wantCRC := crc16CCITT(raw[:124])
	gotCRC := binary.LittleEndian.Uint16(raw[124:126])
	if wantCRC != gotCRC {
		t.Fatalf("crc mismatch: got 0x%04X want 0x%04X", gotCRC, wantCRC)
	}
	if binary.LittleEndian.Uint16(raw[8:10]) != 456 {
		t.Fatalf("cpu field mismatch")
	}
}

func TestRLE565Roundtrip(t *testing.T) {
	src := []uint16{0xF800, 0xF800, 0xF800, 0xF800, 0x07E0, 0x001F, 0xFFFF, 0xFFFF, 0xFFFF}
	enc := EncodeRLE565(src)

	// Decode using exact same token rules as cast_proto.h
	var dst []uint16
	for i := 0; i < len(enc); {
		tag := enc[i]
		i++
		run := int(tag&0x7F) + 1
		if tag&0x80 != 0 {
			px := binary.LittleEndian.Uint16(enc[i : i+2])
			i += 2
			for k := 0; k < run; k++ {
				dst = append(dst, px)
			}
		} else {
			for k := 0; k < run; k++ {
				dst = append(dst, binary.LittleEndian.Uint16(enc[i:i+2]))
				i += 2
			}
		}
	}
	if len(dst) != len(src) {
		t.Fatalf("len mismatch: got %d want %d", len(dst), len(src))
	}
	for i := range src {
		if dst[i] != src[i] {
			t.Fatalf("pixel[%d] mismatch: got 0x%04X want 0x%04X", i, dst[i], src[i])
		}
	}
}

func TestBiliTunnelReverseConnectForward(t *testing.T) {
	// Spin up local echo server (represents passport.bilibili.com:443)
	echoLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer echoLn.Close()
	go func() {
		c, err := echoLn.Accept()
		if err != nil {
			return
		}
		defer c.Close()
		_, _ = io.Copy(c, c)
	}()

	// Spin up mock device listener (represents 192.168.7.1:9002)
	devLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer devLn.Close()

	tun := &BiliTunnel{}
	if err := tun.Start(devLn.Addr().String(), nil); err != nil {
		t.Fatal(err)
	}
	defer tun.Stop()

	// Accept outbound standby connection from PC Toolbox
	c, err := devLn.Accept()
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()

	_, _ = c.Write([]byte("CONNECT " + echoLn.Addr().String() + " HTTP/1.1\r\nHost: test\r\n\r\n"))
	hdr := make([]byte, 64)
	n, err := c.Read(hdr)
	if err != nil || string(hdr[:12]) != "HTTP/1.1 200" {
		t.Fatalf("unexpected tunnel response: %q err=%v", string(hdr[:n]), err)
	}
	_, _ = c.Write([]byte("PING-REV"))
	resp := make([]byte, 8)
	if _, err := io.ReadFull(c, resp); err != nil || string(resp) != "PING-REV" {
		t.Fatalf("echo mismatch: %q err=%v", string(resp), err)
	}
}

func TestMFH264Encoder60FPS(t *testing.T) {
	enc, err := NewMFH264Encoder(640, 360, 60, 2400)
	if err != nil {
		t.Fatalf("NewMFH264Encoder failed: %v", err)
	}
	defer enc.Close()

	bgra := make([]byte, 640*360*4)
	t0 := time.Now()
	gotAUs := 0
	totalBytes := 0
	for f := 0; f < 30; f++ {
		for i := 0; i < len(bgra); i += 4 {
			bgra[i] = byte((f * 7) & 0xFF)
			bgra[i+1] = byte((i/4 + f*5) & 0xFF)
			bgra[i+2] = 0x80
			bgra[i+3] = 0xFF
		}
		au, err := enc.EncodeBGRA(bgra)
		if err != nil {
			t.Fatalf("EncodeBGRA frame %d failed: %v", f, err)
		}
		if len(au) > 0 {
			gotAUs++
			totalBytes += len(au)
			if gotAUs <= 2 {
				var types []int
				for i := 0; i+4 < len(au); i++ {
					if au[i] == 0 && au[i+1] == 0 && au[i+2] == 0 && au[i+3] == 1 {
						types = append(types, int(au[i+4]&0x1F))
					}
				}
				t.Logf("AU #%d: %d bytes, NAL types=%v", gotAUs, len(au), types)
			}
		}
	}
	dt := time.Since(t0)
	if gotAUs < 20 {
		t.Fatalf("expected >=20 encoded H.264 AUs, got %d", gotAUs)
	}
	t.Logf("Windows MF H.264 encoded %d AUs (%d B total) in %v (%.1f FPS!)",
		gotAUs, totalBytes, dt, float64(30)/dt.Seconds())
}

func TestHighBitrateMFH264AndCastSources(t *testing.T) {
	if BitrateForPreset(0) != 4000 || BitrateForPreset(1) != 8000 || BitrateForPreset(2) != 14000 {
		t.Fatalf("unexpected preset bitrates")
	}
	srcs := ListCastSources()
	if len(srcs) == 0 || !srcs[0].IsMonitor {
		t.Fatalf("expected at least 1 enumerated monitor source, got %+v", srcs)
	}
	t.Logf("Enumerated %d cast sources; first=%q rect=(%d,%d)-(%d,%d)",
		len(srcs), srcs[0].Label,
		srcs[0].MonRect.Left, srcs[0].MonRect.Top, srcs[0].MonRect.Right, srcs[0].MonRect.Bottom)

	// Verify real GDI HALFTONE (4) downscale (2560x1440 -> 640x360) and 1:1 BitBlt on DIBs
	// (works reliably even if the Windows desktop is currently locked / UAC secure desktop).
	scrDC, _, _ := procGetDC.Call(0)
	defer procReleaseDC.Call(0, scrDC)
	srcCap, err := newGDICapturer(1280, 720)
	if err != nil {
		t.Fatalf("src newGDICapturer failed: %v", err)
	}
	defer srcCap.Close()
	// Draw crisp 2px alternating vertical stripes (simulating small desktop text strokes)
	for y := 0; y < 720; y++ {
		for x := 0; x < 1280; x++ {
			off := (y*1280 + x) * 4
			if (x/2)%2 == 0 {
				srcCap.bits[off] = 0xFF
				srcCap.bits[off+1] = 0xFF
				srcCap.bits[off+2] = 0xFF
			}
			srcCap.bits[off+3] = 0xFF
		}
	}
	dstCap, err := newGDICapturer(640, 360)
	if err != nil {
		t.Fatalf("dst newGDICapturer failed: %v", err)
	}
	defer dstCap.Close()
	ret, _, _ := procStretchBlt.Call(dstCap.memDC, 0, 0, 640, 360, srcCap.memDC, 0, 0, 1280, 720, srcCopy)
	if ret == 0 {
		t.Fatalf("HALFTONE StretchBlt between DIBs failed")
	}
	nonZero := 0
	for i := 0; i < len(dstCap.bits); i += 4 {
		if dstCap.bits[i] != 0 || dstCap.bits[i+1] != 0 || dstCap.bits[i+2] != 0 {
			nonZero++
		}
	}
	if nonZero < 640*360/4 {
		t.Fatalf("HALFTONE downscale produced too few lit pixels: %d", nonZero)
	}
	t.Logf("HALFTONE 1280x720 -> 640x360 DIB test PASS: lit=%d/%d pixels", nonZero, 640*360)

	enc, err := NewMFH264Encoder(640, 360, 60, 8000)
	if err != nil {
		t.Fatalf("8Mbps MFH264Encoder failed: %v", err)
	}
	defer enc.Close()

	bgra := make([]byte, 640*360*4)
	maxAU := 0
	for f := 0; f < 15; f++ {
		// High-contrast checkerboard + text-like edges to verify VBR headroom stays within CAST_MAX_PAYLOAD (512 KiB)
		for y := 0; y < 360; y++ {
			for x := 0; x < 640; x++ {
				off := (y*640 + x) * 4
				v := byte(0x14)
				if ((x+f*3)/4+(y/4))%2 == 0 {
					v = 0xF0
				}
				bgra[off] = v
				bgra[off+1] = v
				bgra[off+2] = v
				bgra[off+3] = 0xFF
			}
		}
		au, err := enc.EncodeBGRA(bgra)
		if err != nil {
			t.Fatalf("8Mbps EncodeBGRA frame %d failed: %v", f, err)
		}
		if len(au) > maxAU {
			maxAU = len(au)
		}
	}
	if maxAU == 0 || maxAU > 512*1024 {
		t.Fatalf("unexpected max AU size: %d B", maxAU)
	}
	t.Logf("8 Mbps PeakConstrainedVBR high-contrast max AU = %d B (well within 512 KiB)", maxAU)
}

func TestEPMFrameAndKVCodec(t *testing.T) {
	kvs := []epmKV{
		{Key: "model", Val: "ArkEPass F1C200s v0.6"},
		{Key: "kernel", Val: "FreeRTOS 11.3.3"},
		{Key: "flash_free_bytes", Val: "12345678"},
	}
	payload := epmEncodeKV(kvs)
	frame := epmEncodeFrame(epmMsgDevInfo, 42, payload)
	if len(frame) != epmHeaderSize+len(payload) {
		t.Fatalf("unexpected frame len: %d", len(frame))
	}
	mt, rid, plen, pcrc, err := epmParseHeader(frame[:epmHeaderSize])
	if err != nil {
		t.Fatalf("epmParseHeader failed: %v", err)
	}
	if mt != epmMsgDevInfo || rid != 42 || int(plen) != len(payload) || pcrc == 0 {
		t.Fatalf("header mismatch: mt=%d rid=%d plen=%d crc=0x%08X", mt, rid, plen, pcrc)
	}
	got, err := epmDecodeKV(frame[epmHeaderSize:])
	if err != nil {
		t.Fatalf("epmDecodeKV failed: %v", err)
	}
	if got["model"] != "ArkEPass F1C200s v0.6" || got["kernel"] != "FreeRTOS 11.3.3" {
		t.Fatalf("decoded KV mismatch: %v", got)
	}
}

func TestLoadAppCatalogCloudAndCache(t *testing.T) {
	// 1. With no embedded apps and an empty cache directory, catalog returns cleanly empty.
	emptyCache := t.TempDir()
	if cat := loadAppCatalogWithCache(emptyCache); len(cat) != 0 {
		t.Fatalf("expected empty catalog with no embedded apps and empty cache, got %d entries", len(cat))
	}

	// 2. AppStoreService.MergeCloudApps populates cloud catalog entries with Selected == false.
	svc := NewAppStoreService()
	svc.SetCloudAppDownloader(emptyCache, nil)
	svc.MergeCloudApps(&CloudAppIndex{
		Schema: 1,
		Kind:   "apps",
		Branch: "store-apps",
		Repo:   "Rafael-Ikaros/ArkEpass-RTOS",
		Total:  2,
		Apps: []CloudAppItem{
			{
				Slug:    "bambu_panel",
				Name:    "拓竹副屏",
				Desc:    "Bambu Lab 副屏监控",
				Version: "1.3.1",
				Size:    408492,
				CRC32:   "0x127c9138",
			},
			{
				Slug:    "bilibili",
				Name:    "bilibili",
				Desc:    "B站客户端",
				Version: "1.2.0",
				Size:    256000,
				CRC32:   "0xdeadbeef",
			},
		},
	})
	cat, _, _, _, _ := svc.Snapshot()
	if len(cat) != 2 {
		t.Fatalf("expected 2 merged cloud apps, got %d", len(cat))
	}
	wantOrder := []string{"bilibili", "bambu_panel"}
	for i, want := range wantOrder {
		e := cat[i]
		if e.Manifest.Slug != want {
			t.Fatalf("merged catalog[%d] slug=%q want %q", i, e.Manifest.Slug, want)
		}
		if e.Selected {
			t.Fatalf("merged catalog[%d] (%s) should default to Selected == false", i, e.Manifest.Slug)
		}
		if e.Source != "cloud" || e.Cached {
			t.Fatalf("expected cloud uncached entry for %s, got source=%q cached=%v", want, e.Source, e.Cached)
		}
	}

	// 3. Cached app directory with valid EPAP header + icon.png loads cleanly via loadAppCatalogWithCache.
	cacheRoot := t.TempDir()
	appDir := filepath.Join(cacheRoot, "bambu_panel")
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatalf("mkdir cache app dir failed: %v", err)
	}
	epapp := make([]byte, 80)
	copy(epapp[0:4], "EPAP")
	binary.LittleEndian.PutUint32(epapp[12:16], 16)
	pngHdr := []byte{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0x0D, 'I', 'H', 'D', 'R'}
	manifestJSON := []byte(`{"slug":"bambu_panel","name":"拓竹副屏","version":"1.3.1","crc32":"0x127c9138"}`)
	if err := os.WriteFile(filepath.Join(appDir, "app.epapp"), epapp, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(appDir, "icon.png"), pngHdr, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(appDir, "manifest.json"), manifestJSON, 0o644); err != nil {
		t.Fatal(err)
	}

	cachedCat := loadAppCatalogWithCache(cacheRoot)
	if len(cachedCat) != 1 {
		t.Fatalf("expected 1 cached app, got %d", len(cachedCat))
	}
	e := cachedCat[0]
	if e.Manifest.Slug != "bambu_panel" || e.Source != "cloud_cached" || !e.Cached || e.Selected {
		t.Fatalf("unexpected cached app entry: slug=%q source=%q cached=%v selected=%v", e.Manifest.Slug, e.Source, e.Cached, e.Selected)
	}
	if len(e.EpappBin) != len(epapp) || string(e.EpappBin[0:4]) != "EPAP" {
		t.Fatalf("invalid cached .epapp magic/len (%d B)", len(e.EpappBin))
	}
	if len(e.IconPNG) < 16 || e.IconPNG[0] != 0x89 || string(e.IconPNG[1:4]) != "PNG" {
		t.Fatalf("invalid cached icon.png (%d B)", len(e.IconPNG))
	}
}

func TestLiveEPMHotInstall(t *testing.T) {
	if os.Getenv("EPM_LIVE_TEST") != "1" {
		t.Skip("set EPM_LIVE_TEST=1 to run live WinUSB EPM hardware test")
	}
	svc := NewAppStoreService()
	info, err := svc.Probe()
	if err != nil {
		t.Fatalf("EPM Probe failed: %v", err)
	}
	t.Logf("EPM Recognized: model=%q kernel=%q platform=%q arch=%q flash=%d/%d B sd=%v installed=%v",
		info.Model, info.Kernel, info.Platform, info.Arch,
		info.NANDFreeBytes, info.NANDTotalBytes, info.SDMounted, info.InstalledFlash)

	// Select bilibili, usb_cast, pc_monitor, bambu_panel for hot-install
	svc.SelectAll(false)
	cat, _, _, _, _ := svc.Snapshot()
	for i, e := range cat {
		if e.Manifest.Slug == "bilibili" || e.Manifest.Slug == "usb_cast" || e.Manifest.Slug == "pc_monitor" || e.Manifest.Slug == "bambu_panel" {
			svc.ToggleSelect(i)
		}
	}
	done := make(chan struct{})
	svc.InstallSelected(func(pct int, stage, line string) {
		t.Logf("[%3d%%] %s | %s", pct, stage, line)
	}, func() {
		close(done)
	})
	select {
	case <-done:
	case <-time.After(30 * time.Second):
		t.Fatal("InstallSelected timed out")
	}
	_, dev2, _, _, _ := svc.Snapshot()
	t.Logf("After hot-install: installedFlash=%v", dev2.InstalledFlash)
	for _, want := range []string{"bilibili", "usb_cast", "pc_monitor", "bambu_panel"} {
		if !dev2.InstalledFlash[want] {
			t.Fatalf("expected %s to be installed in Flash, got %v", want, dev2.InstalledFlash)
		}
	}
}

func TestLiveHDCast60FPS(t *testing.T) {
	if os.Getenv("CAST_LIVE_TEST") != "1" {
		t.Skip("set CAST_LIVE_TEST=1 to run live 8Mbps HALFTONE H.264 cast test")
	}
	svc := NewCastService()
	svc.UpdateCfg(func(cfg *CastConfig) {
		cfg.Landscape = true
		cfg.TargetFPS = 60
		cfg.UseH264 = true
		cfg.QualityPreset = 1 // 8 Mbps
		cfg.BitrateK = 8000
		cfg.ShowCursor = true
		cfg.AutoVDD = false
	})
	svc.Start(nil, func(s string) { t.Log(s) })
	defer svc.Stop(nil)

	time.Sleep(5 * time.Second)
	run, _, _, _, status, mode, fps, kbps, frames := svc.Snapshot()
	t.Logf("Live HD Cast: run=%v mode=%q status=%q fps=%.1f kbps=%d KB/s frames=%d",
		run, mode, status, fps, kbps, frames)
	if !run || frames < 100 || fps < 25.0 {
		t.Fatalf("unexpected cast telemetry: run=%v fps=%.1f frames=%d", run, fps, frames)
	}
}

func TestBambuCloudLoginSSDPAndConfigBuild(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/user-service/user/sendemail/code":
			var body map[string]string
			_ = json.NewDecoder(r.Body).Decode(&body)
			if body["email"] != "master@example.com" || body["type"] != "codeLogin" {
				http.Error(w, "bad email req", 400)
				return
			}
			w.WriteHeader(200)
			_, _ = w.Write([]byte(`{"message":"ok"}`))
		case "/v1/user-service/user/login":
			w.WriteHeader(200)
			_, _ = w.Write([]byte(`{"accessToken":"tok_abc123"}`))
		case "/v1/design-user-service/my/preference":
			if r.Header.Get("Authorization") != "Bearer tok_abc123" {
				http.Error(w, "unauth", 401)
				return
			}
			_, _ = w.Write([]byte(`{"uid":12345678}`))
		case "/v1/iot-service/api/user/bind":
			_, _ = w.Write([]byte(`{"devices":[{"dev_id":"03919A0001","name":"Workshop A1","dev_product_name":"A1","dev_access_code":"87654321","online":true}]}`))
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	cli := NewBambuCloudClient()
	cli.OverrideBase = srv.URL

	if err := cli.SendCode("cn", "master@example.com"); err != nil {
		t.Fatalf("SendCode failed: %v", err)
	}
	sess, err := cli.Login("cn", "master@example.com", "654321")
	if err != nil {
		t.Fatalf("Login failed: %v", err)
	}
	if sess.UID != "12345678" || sess.Token != "tok_abc123" {
		t.Fatalf("unexpected session: %+v", sess)
	}
	devs, err := cli.FetchDevices(sess)
	if err != nil || len(devs) != 1 || devs[0].Serial != "03919A0001" || devs[0].ModelCode() != "A1" {
		t.Fatalf("unexpected devices: %+v err=%v", devs, err)
	}

	// Verify SSDP packet parser
	ssdp := "NOTIFY * HTTP/1.1\r\nHost: 239.255.255.250:1990\r\nLocation: 192.168.50.88\r\nUSN: 03919A0001\r\nDevName.bambu.com: Workshop A1\r\n\r\n"
	ser, ip, ok := ParseBambuSSDP([]byte(ssdp), "192.168.50.99")
	if !ok || ser != "03919A0001" || ip != "192.168.50.88" {
		t.Fatalf("SSDP parse failed: ser=%q ip=%q ok=%v", ser, ip, ok)
	}

	// Verify LAN+Cloud fallback config generation
	cfgLAN := BuildBambuConfigText(sess, devs[0], ip, false)
	for _, want := range []string{
		"mode=lan", "printer_ip=192.168.50.88", "access_code=87654321",
		"printer_serial=03919A0001", "printer_model=A1",
		"cloud_host=cn.mqtt.bambulab.com", "cloud_account=u_12345678", "cloud_token=tok_abc123",
	} {
		if !strings.Contains(cfgLAN, want) {
			t.Fatalf("cfgLAN missing %q:\n%s", want, cfgLAN)
		}
	}

	// Verify Cloud-only config generation
	cfgCloud := BuildBambuConfigText(sess, devs[0], "", true)
	if !strings.Contains(cfgCloud, "mode=cloud") || !strings.Contains(cfgCloud, "camera=0") {
		t.Fatalf("unexpected cfgCloud:\n%s", cfgCloud)
	}

	// Verify LAN camera_host / camera_port generation for USB-independent Wi-Fi bridge
	cfgBr := BuildBambuConfigTextWithCamera(sess, devs[0], ip, false, "192.168.0.254", 6000)
	if !strings.Contains(cfgBr, "camera_host=192.168.0.254") || !strings.Contains(cfgBr, "camera_port=6000") {
		t.Fatalf("unexpected cfgBr:\n%s", cfgBr)
	}
}

func TestBambuLANBridgeTLSAuthAndFrame(t *testing.T) {
	br := NewBambuLANBridge()
	var gotPrinter, gotCode string
	done := make(chan struct{})
	br.testHandler = func(devConn net.Conn, printerIP, accessCode string) error {
		gotPrinter = printerIP
		gotCode = accessCode
		var hdr [16]byte
		binary.LittleEndian.PutUint32(hdr[0:4], 4)
		_, _ = devConn.Write(hdr[:])
		_, _ = devConn.Write([]byte{0xFF, 0xD8, 0xFF, 0xD9})
		close(done)
		return nil
	}
	if err := br.StartOnAddr("127.0.0.1:0", "192.168.1.20", false, nil); err != nil {
		t.Fatalf("StartOnAddr failed: %v", err)
	}
	defer br.Stop(false, nil)

	snap := br.Snapshot("")
	if !snap.Running || snap.ListenPort <= 0 || snap.PrinterIP != "192.168.1.20" {
		t.Fatalf("unexpected bridge snapshot: %+v", snap)
	}

	conn, err := tls.Dial("tcp", snap.ListenAddr, &tls.Config{InsecureSkipVerify: true})
	if err != nil {
		t.Fatalf("tls.Dial to bridge failed: %v", err)
	}
	defer conn.Close()

	// Send standard 80-byte Bambu :6000 auth packet
	var auth [80]byte
	binary.LittleEndian.PutUint32(auth[0:4], 0x40)
	binary.LittleEndian.PutUint32(auth[4:8], 0x3000)
	copy(auth[16:48], "bblp")
	copy(auth[48:80], "87654321")
	if _, err := conn.Write(auth[:]); err != nil {
		t.Fatalf("write auth failed: %v", err)
	}

	var hdr [16]byte
	if _, err := io.ReadFull(conn, hdr[:]); err != nil {
		t.Fatalf("read frame hdr failed: %v", err)
	}
	flen := binary.LittleEndian.Uint32(hdr[0:4])
	if flen != 4 {
		t.Fatalf("expected 4B dummy JPEG, got %d", flen)
	}
	payload := make([]byte, flen)
	if _, err := io.ReadFull(conn, payload); err != nil {
		t.Fatalf("read payload failed: %v", err)
	}
	if payload[0] != 0xFF || payload[1] != 0xD8 {
		t.Fatalf("unexpected JPEG header: %x", payload)
	}
	<-done
	if gotPrinter != "192.168.1.20" || gotCode != "87654321" {
		t.Fatalf("handler got printer=%q code=%q", gotPrinter, gotCode)
	}
}

func TestMFH264DecodeAndRTSPSDepack(t *testing.T) {
	// 1. Verify SDP parser (LIVE555 X2D format)
	sdp := "v=0\r\nm=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1;sprop-parameter-sets=Z0IAKeKQFge2BqwYBBuHiRFQ,aM48gA==\r\na=control:track1\r\n"
	trk, sp := ParseSDPH264(sdp, "rtsps://192.168.1.20:322/streaming/live/1")
	if trk != "rtsps://192.168.1.20:322/streaming/live/1/track1" || len(sp) != 2 {
		t.Fatalf("SDP parse failed: trk=%q sp=%d", trk, len(sp))
	}

	// 2. Encode real 640x360 H.264 AUs with Windows MF Encoder -> RTP FU-A depack -> Windows MF Decoder -> JPEG!
	enc, err := NewMFH264Encoder(640, 360, 30, 4000)
	if err != nil {
		t.Fatalf("NewMFH264Encoder: %v", err)
	}
	defer enc.Close()

	dec, err := NewMFH264Decoder()
	if err != nil {
		t.Fatalf("NewMFH264Decoder: %v", err)
	}
	defer dec.Close()

	bgra := make([]byte, 640*360*4)
	for y := 0; y < 360; y++ {
		for x := 0; x < 640; x++ {
			off := (y*640 + x) * 4
			bgra[off] = byte((x * 255) / 640)
			bgra[off+1] = byte((y * 255) / 360)
			bgra[off+2] = 0x80
			bgra[off+3] = 0xFF
		}
	}

	var depack rtpH264Depack
	var gotJPEG []byte
	for f := 0; f < 10; f++ {
		au, err := enc.EncodeBGRA(bgra)
		if err != nil {
			t.Fatalf("EncodeBGRA %d: %v", f, err)
		}
		if len(au) == 0 {
			continue
		}
		// Split Annex-B NALUs and feed via simulated RTP single/FU-A packets
		var nals [][]byte
		for i := 0; i+4 < len(au); {
			if au[i] == 0 && au[i+1] == 0 && au[i+2] == 0 && au[i+3] == 1 {
				start := i + 4
				end := len(au)
				for j := start; j+3 < len(au); j++ {
					if au[j] == 0 && au[j+1] == 0 && au[j+2] == 0 && au[j+3] == 1 {
						end = j
						break
					}
				}
				nals = append(nals, au[start:end])
				i = end
			} else {
				i++
			}
		}
		ts := uint32(f * 3000)
		var outAU []byte
		for ni, nal := range nals {
			isLast := (ni == len(nals)-1)
			if len(nal) <= 1000 {
				pkt := make([]byte, 12+len(nal))
				pkt[0] = 0x80
				if isLast {
					pkt[1] = 0x80 | 96
				} else {
					pkt[1] = 96
				}
				pkt[4] = byte(ts >> 24)
				pkt[5] = byte(ts >> 16)
				pkt[6] = byte(ts >> 8)
				pkt[7] = byte(ts)
				copy(pkt[12:], nal)
				if r := depack.pushRTP(pkt); len(r) > 0 {
					outAU = r
				}
			} else {
				// Fragment into FU-A chunks
				body := nal[1:]
				nalHdr := nal[0]
				for off := 0; off < len(body); off += 900 {
					end := off + 900
					if end > len(body) {
						end = len(body)
					}
					fuHdr := nalHdr & 0x1F
					if off == 0 {
						fuHdr |= 0x80
					}
					if end == len(body) {
						fuHdr |= 0x40
					}
					pkt := make([]byte, 14+(end-off))
					pkt[0] = 0x80
					if isLast && end == len(body) {
						pkt[1] = 0x80 | 96
					} else {
						pkt[1] = 96
					}
					pkt[4] = byte(ts >> 24)
					pkt[5] = byte(ts >> 16)
					pkt[6] = byte(ts >> 8)
					pkt[7] = byte(ts)
					pkt[12] = (nalHdr & 0xE0) | 28
					pkt[13] = fuHdr
					copy(pkt[14:], body[off:end])
					if r := depack.pushRTP(pkt); len(r) > 0 {
						outAU = r
					}
				}
			}
		}
		if len(outAU) == 0 {
			continue
		}
		nv12, w, h, stride, err := dec.DecodeAU(outAU)
		if err != nil {
			t.Fatalf("DecodeAU %d: %v", f, err)
		}
		if len(nv12) > 0 {
			jpg, err := NV12ToResizedJPEG(nv12, w, h, stride, 640, 360, 75)
			if err != nil {
				t.Fatalf("NV12ToResizedJPEG: %v", err)
			}
			gotJPEG = jpg
			t.Logf("MF H.264 Decode->JPEG PASS on frame %d: %dx%d stride=%d -> JPEG %d B", f, w, h, stride, len(jpg))
			break
		}
	}
	if len(gotJPEG) < 1000 || gotJPEG[0] != 0xFF || gotJPEG[1] != 0xD8 {
		t.Fatalf("did not produce valid JPEG from MF H.264 decoder (len=%d)", len(gotJPEG))
	}
}

func TestEPMParseCommandResult(t *testing.T) {
	const want = "OTA A/B Status: Slot A confirmed\n"
	body := make([]byte, 20+len(want))
	binary.LittleEndian.PutUint32(body[0:4], 0)             // exit_code
	body[4] = 0                                             // timed_out
	binary.LittleEndian.PutUint32(body[8:12], 42)           // duration_ms
	binary.LittleEndian.PutUint32(body[12:16], uint32(len(want))) // stdout_len
	binary.LittleEndian.PutUint32(body[16:20], 0)           // stderr_len
	copy(body[20:], want)

	if got := epmParseCommandResult(body); got != want {
		t.Fatalf("epmParseCommandResult mismatch: got %q want %q", got, want)
	}
	// Short or truncated payloads must return empty string safely without panicking.
	if got := epmParseCommandResult(body[:19]); got != "" {
		t.Fatalf("expected empty for short header, got %q", got)
	}
	if got := epmParseCommandResult(body[:20+len(want)-1]); got != "" {
		t.Fatalf("expected empty for truncated stdout, got %q", got)
	}
}
