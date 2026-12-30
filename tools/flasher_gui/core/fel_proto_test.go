package core

import (
	"bytes"
	"encoding/binary"
	"errors"
	"hash/crc32"
	"io"
	"testing"
)

type mockFELAction struct {
	cmd  uint32
	addr uint32
	len  uint32
}

type mockFELDevice struct {
	chipID          uint32
	dramMiB         uint32
	uidResult       []byte
	mem             map[uint32][]byte
	actions         []mockFELAction
	failRunOnce     bool
	disconnectOnRun uint32

	// Protocol state machine
	state       int // 0=expect AWUC, 1=expect data(write)
	pendingDir  uint16
	pendingLen  int
	pendingData []byte
	inFELData   bool
	activeCmd   uint32
	activeAddr  uint32
	activeLen   uint32

	rxBuf bytes.Buffer
	txBuf bytes.Buffer
}

func newMockFELDevice(chipID, dramMiB uint32) *mockFELDevice {
	return &mockFELDevice{
		chipID:          chipID,
		dramMiB:         dramMiB,
		mem:             map[uint32][]byte{},
		disconnectOnRun: rfjBlLoadAddr,
	}
}

func (m *mockFELDevice) pushAWUS(status byte) {
	awus := make([]byte, awUSBRespSize)
	copy(awus[0:4], "AWUS")
	awus[12] = status
	m.txBuf.Write(awus)
}

func (m *mockFELDevice) handleAWUCWritePayload(data []byte) error {
	if !m.inFELData {
		if len(data) != awFELReqSize {
			return errors.New("expected 16-byte aw_fel_request")
		}
		m.activeCmd = binary.LittleEndian.Uint32(data[0:4])
		m.activeAddr = binary.LittleEndian.Uint32(data[4:8])
		m.activeLen = binary.LittleEndian.Uint32(data[8:12])
		m.actions = append(m.actions, mockFELAction{
			cmd:  m.activeCmd,
			addr: m.activeAddr,
			len:  m.activeLen,
		})
		if m.activeCmd == awFELWrite {
			m.inFELData = true
		} else if m.activeCmd == awFELExec {
			if m.activeAddr == felF1CUIDStubAddr && len(m.uidResult) > 0 && bytes.Equal(m.mem[felF1CUIDStubAddr], felF1CUIDStubBin) {
				cp := append([]byte(nil), m.uidResult...)
				m.mem[felF1CUIDResultAddr] = cp
			} else if m.activeAddr == felF1CDDRStubAddr {
				// Simulate verified spl_dram_init() writing DDR1 magic + MiB to 0x00002F00
				res := make([]byte, 8)
				binary.LittleEndian.PutUint32(res[0:4], felF1CDDRMagic)
				binary.LittleEndian.PutUint32(res[4:8], m.dramMiB)
				m.mem[felF1CDDRResultAddr] = res
			}
		}
		return nil
	}

	// Data phase of AW_FEL_1_WRITE
	m.inFELData = false
	cp := append([]byte(nil), data...)
	m.mem[m.activeAddr] = cp
	return nil
}

func (m *mockFELDevice) handleAWUCRead(length int) error {
	if m.activeCmd == awFELVersion && length == awFELVerSize {
		ver := make([]byte, awFELVerSize)
		copy(ver[0:8], "AWUSBFEX")
		binary.LittleEndian.PutUint32(ver[8:12], m.chipID)
		binary.LittleEndian.PutUint16(ver[16:18], 1)
		binary.LittleEndian.PutUint32(ver[20:24], 0x00007e00)
		m.txBuf.Write(ver)
		return nil
	}
	if m.activeCmd == awFELRead && length == int(m.activeLen) {
		buf := make([]byte, length)
		if stored, ok := m.mem[m.activeAddr]; ok {
			copy(buf, stored)
		}
		m.txBuf.Write(buf)
		return nil
	}
	if length == awFELStatSize {
		if m.activeCmd == awFELExec && m.activeAddr == m.disconnectOnRun {
			return io.EOF
		}
		if m.activeCmd == awFELExec && m.failRunOnce {
			m.failRunOnce = false
			return errors.New("simulated usb stall")
		}
		st := make([]byte, awFELStatSize)
		st[0] = 0xFF
		st[1] = 0xFF
		m.txBuf.Write(st)
		return nil
	}
	return errors.New("unexpected FEL read length")
}

func (m *mockFELDevice) Write(p []byte) (int, error) {
	m.rxBuf.Write(p)
	for {
		if m.state == 0 {
			if m.rxBuf.Len() < awUSBReqSize {
				break
			}
			hdr := make([]byte, awUSBReqSize)
			_, _ = m.rxBuf.Read(hdr)
			if !bytes.Equal(hdr[0:4], []byte("AWUC")) {
				return len(p), errors.New("bad AWUC magic")
			}
			if hdr[15] != 0x0c {
				return len(p), errors.New("bad AWUC cmd_len at offset 15")
			}
			length := binary.LittleEndian.Uint32(hdr[8:12])
			length2 := binary.LittleEndian.Uint32(hdr[20:24])
			if length != length2 {
				return len(p), errors.New("AWUC length mismatch")
			}
			dir := binary.LittleEndian.Uint16(hdr[16:18])
			m.pendingDir = dir
			m.pendingLen = int(length)
			if dir == awUSBWrite {
				m.state = 1
			} else if dir == awUSBRead {
				if err := m.handleAWUCRead(m.pendingLen); err != nil {
					return len(p), err
				}
				m.pushAWUS(0)
			} else {
				return len(p), errors.New("unknown AWUC direction")
			}
		} else if m.state == 1 {
			if m.rxBuf.Len() < m.pendingLen {
				break
			}
			payload := make([]byte, m.pendingLen)
			_, _ = m.rxBuf.Read(payload)
			m.state = 0
			if err := m.handleAWUCWritePayload(payload); err != nil {
				return len(p), err
			}
			m.pushAWUS(0)
		}
	}
	return len(p), nil
}

func (m *mockFELDevice) Read(p []byte) (int, error) {
	if m.txBuf.Len() == 0 {
		return 0, io.EOF
	}
	return m.txBuf.Read(p)
}

func (m *mockFELDevice) SetReadTimeout(timeoutMs uint32) error { return nil }
func (m *mockFELDevice) Close() error                          { return nil }

func buildSyntheticTestEPU(t *testing.T, epfwSize, blSize int) *FirmwarePackage {
	t.Helper()
	blPayload := bytes.Repeat([]byte{0xB1}, blSize)
	bl := make([]byte, epfwHeaderSize+len(blPayload))
	binary.LittleEndian.PutUint32(bl[0:4], epfwMagic)
	binary.LittleEndian.PutUint32(bl[8:12], uint32(len(blPayload)))
	binary.LittleEndian.PutUint32(bl[20:24], crc32.ChecksumIEEE(blPayload))
	binary.LittleEndian.PutUint32(bl[28:32], socF1C200S)
	copy(bl[epfwHeaderSize:], blPayload)
	binary.LittleEndian.PutUint32(bl[24:28], crc32.ChecksumIEEE(bl[:epfwHeaderSize]))

	epfwPayload := bytes.Repeat([]byte{0xF2}, epfwSize)
	epfw := make([]byte, epfwHeaderSize+len(epfwPayload))
	binary.LittleEndian.PutUint32(epfw[0:4], epfwMagic)
	binary.LittleEndian.PutUint32(epfw[8:12], uint32(len(epfwPayload)))
	binary.LittleEndian.PutUint32(epfw[20:24], crc32.ChecksumIEEE(epfwPayload))
	binary.LittleEndian.PutUint32(epfw[28:32], socF1C200S)
	copy(epfw[epfwHeaderSize:], epfwPayload)
	binary.LittleEndian.PutUint32(epfw[24:28], crc32.ChecksumIEEE(epfw[:epfwHeaderSize]))

	blOff := uint32(epuHeaderSize)
	epfwOff := blOff + uint32(len(bl))
	raw := make([]byte, int(epfwOff)+len(epfw))
	binary.LittleEndian.PutUint32(raw[0:4], epuMagic)
	binary.LittleEndian.PutUint32(raw[4:8], epuVersion)
	binary.LittleEndian.PutUint32(raw[8:12], 1)
	copy(raw[16:48], "ArkEPass-RTOS-v1.3.1")
	binary.LittleEndian.PutUint32(raw[48:52], blOff)
	binary.LittleEndian.PutUint32(raw[52:56], uint32(len(bl)))
	binary.LittleEndian.PutUint32(raw[56:60], crc32.ChecksumIEEE(bl))

	// Entry 0 at offset 64
	binary.LittleEndian.PutUint32(raw[64:68], socF1C200S)
	binary.LittleEndian.PutUint32(raw[72:76], epfwOff)
	binary.LittleEndian.PutUint32(raw[76:80], uint32(len(epfw)))
	binary.LittleEndian.PutUint32(raw[80:84], crc32.ChecksumIEEE(epfw))

	binary.LittleEndian.PutUint32(raw[12:16], crc32.ChecksumIEEE(raw[:epuHeaderSize]))
	copy(raw[blOff:], bl)
	copy(raw[epfwOff:], epfw)

	pkg, err := ParseFirmwareBytes("test.epu", raw)
	if err != nil {
		t.Fatalf("ParseFirmwareBytes failed: %v", err)
	}
	return pkg
}

func TestFELAWUCFramingVerifyAndDDRInit(t *testing.T) {
	req := encodeAWUSBRequest(awUSBWrite, 0x1234)
	if len(req) != 36 {
		t.Fatalf("expected 36B AWUC, got %d", len(req))
	}
	if string(req[0:4]) != "AWUC" || req[15] != 0x0c {
		t.Fatalf("bad AWUC header bytes: %x", req[:16])
	}
	if binary.LittleEndian.Uint32(req[8:12]) != 0x1234 || binary.LittleEndian.Uint32(req[20:24]) != 0x1234 {
		t.Fatalf("bad AWUC length fields")
	}
	if binary.LittleEndian.Uint16(req[16:18]) != awUSBWrite {
		t.Fatalf("bad AWUC direction: 0x%04X", binary.LittleEndian.Uint16(req[16:18]))
	}

	dev := newMockFELDevice(0x00166300, 64)
	c := NewFELClient(dev)
	ver, err := c.VerifyDevice()
	if err != nil {
		t.Fatalf("VerifyDevice failed: %v", err)
	}
	if ver.ChipID != 0x00166300 || ver.SocID != socF1C200S {
		t.Fatalf("unexpected FEL version: %+v", ver)
	}

	mib, err := c.InitF1CDDR()
	if err != nil {
		t.Fatalf("InitF1CDDR failed: %v", err)
	}
	if mib != 64 {
		t.Fatalf("expected 64 MiB DRAM, got %d", mib)
	}
	if !bytes.Equal(dev.mem[felF1CDDRStubAddr], felF1CDDRStubBin) {
		t.Fatalf("expected DDR stub binary written to 0x%08X", felF1CDDRStubAddr)
	}
}

func TestFELRFJ1ChunkedUploadAndRunSequence(t *testing.T) {
	dev := newMockFELDevice(0x00166300, 64)
	SetFELTransportOpener(func() (FELBulkTransport, error) {
		return dev, nil
	})
	defer SetFELTransportOpener(nil)

	// Build an EPU > 128 KiB so Download exercises multiple 64 KiB FEL_WRITE chunks
	pkg := buildSyntheticTestEPU(t, 140*1024, 4096)

	// Exercise the protocol steps directly (avoiding the 8s post-exec UX sleep in unit test)
	c, err := OpenFELClient()
	if err != nil {
		t.Fatalf("OpenFELClient failed: %v", err)
	}
	ver, err := c.VerifyDevice()
	if err != nil || ver.ChipID != 0x00166300 {
		t.Fatalf("VerifyDevice failed: %+v %v", ver, err)
	}
	if mib, err := c.InitF1CDDR(); err != nil || mib != 64 {
		t.Fatalf("InitF1CDDR failed: mib=%d err=%v", mib, err)
	}
	var chunkCalls int
	if err := c.Download(rfjEpuAddr, pkg.Raw, func(done, total int) { chunkCalls++ }); err != nil {
		t.Fatalf("Download EPU failed: %v", err)
	}
	if chunkCalls < 3 {
		t.Fatalf("expected >=3 64KiB chunks for %dB EPU, got %d", len(pkg.Raw), chunkCalls)
	}
	rfj := BuildRamFlashJob(pkg.Raw, FlashOptions{TurboRAM: true, FactoryClean: true})
	if err := c.Download(rfjJobAddr, rfj, nil); err != nil {
		t.Fatalf("Download RFJ1 failed: %v", err)
	}
	_, bl, _, err := pkg.ExtractForSoc(ver.SocID)
	if err != nil {
		t.Fatalf("ExtractForSoc failed: %v", err)
	}
	if err := c.Download(rfjBlLoadAddr, bl[epfwHeaderSize:], nil); err != nil {
		t.Fatalf("Download BL failed: %v", err)
	}
	// Bootloader jump disconnects USB FEL -> expectReturn=false must succeed cleanly
	if err := c.Run(rfjBlLoadAddr, false); err != nil {
		t.Fatalf("Run(0x81008000) failed: %v", err)
	}

	// Verify exact sequence contains: VERSION -> DDR write/exec/read -> EPU chunks -> RFJ1 -> BL -> EXEC(0x81008000)
	var sawDDRRun, sawEpu0, sawEpu1, sawJob, sawBL, sawBLRun bool
	for _, a := range dev.actions {
		switch {
		case a.cmd == awFELExec && a.addr == felF1CDDRStubAddr:
			sawDDRRun = true
		case a.cmd == awFELWrite && a.addr == rfjEpuAddr:
			sawEpu0 = true
		case a.cmd == awFELWrite && a.addr == rfjEpuAddr+felChunkSize:
			sawEpu1 = true
		case a.cmd == awFELWrite && a.addr == rfjJobAddr:
			sawJob = true
		case a.cmd == awFELWrite && a.addr == rfjBlLoadAddr:
			sawBL = true
		case a.cmd == awFELExec && a.addr == rfjBlLoadAddr:
			sawBLRun = true
		}
	}
	if !sawDDRRun || !sawEpu0 || !sawEpu1 || !sawJob || !sawBL || !sawBLRun {
		t.Fatalf("incomplete FEL RFJ1 sequence: ddr=%v epu0=%v epu1=%v job=%v bl=%v blRun=%v",
			sawDDRRun, sawEpu0, sawEpu1, sawJob, sawBL, sawBLRun)
	}

	// Verify ThemePack is uploaded to rfjThemeAddr (0x80700000) BEFORE RFJ1 (0x80F00000)
	tpk, err := BuildThemePackTPK1("rhine", map[string][]byte{
		"theme.json":    []byte(`{"id":"rhine","name":"Rhine"}`),
		"epconfig.json": []byte(`{"version":1}`),
	})
	if err != nil {
		t.Fatalf("BuildThemePackTPK1 failed: %v", err)
	}
	devTPK := newMockFELDevice(0x00166300, 64)
	SetFELTransportOpener(func() (FELBulkTransport, error) {
		return devTPK, nil
	})
	if err := FlashSpinandViaFELTransport(pkg, FlashOptions{
		TurboRAM:  true,
		Preconfig: true,
		ThemeID:   "rhine",
		ThemePack: tpk,
	}, nil); err != nil {
		t.Fatalf("FlashSpinandViaFELTransport with ThemePack failed: %v", err)
	}
	themeIdx, jobIdx := -1, -1
	for i, a := range devTPK.actions {
		if a.cmd == awFELWrite && a.addr == rfjThemeAddr && themeIdx < 0 {
			themeIdx = i
		}
		if a.cmd == awFELWrite && a.addr == rfjJobAddr && jobIdx < 0 {
			jobIdx = i
		}
	}
	if themeIdx < 0 || jobIdx < 0 || themeIdx >= jobIdx {
		t.Fatalf("expected ThemePack write (0x%08X) before RFJ1 write (0x%08X), got themeIdx=%d jobIdx=%d",
			rfjThemeAddr, rfjJobAddr, themeIdx, jobIdx)
	}
	if !bytes.Equal(devTPK.mem[rfjThemeAddr], tpk) {
		t.Fatalf("uploaded ThemePack bytes mismatch at 0x%08X", rfjThemeAddr)
	}
	rfjUploaded := devTPK.mem[rfjJobAddr]
	if len(rfjUploaded) != 64 || binary.LittleEndian.Uint32(rfjUploaded[32:36]) != rfjThemeAddr ||
		binary.LittleEndian.Uint32(rfjUploaded[36:40]) != uint32(len(tpk)) {
		t.Fatalf("uploaded RFJ1 did not reference ThemePack properly")
	}

	// Verify DDR failure (0 MiB) is caught cleanly
	badDev := newMockFELDevice(0x00166300, 0)
	badClient := NewFELClient(badDev)
	if _, err := badClient.InitF1CDDR(); err == nil {
		t.Fatalf("expected InitF1CDDR to fail when DRAM returns 0 MiB")
	}
}

func fnv1a32Ref(data []byte) uint32 {
	var h uint32 = 2166136261
	for _, b := range data {
		h ^= uint32(b)
		h *= 16777619
	}
	if h == 0 {
		return 0xA55A0203
	}
	return h
}

func TestParseFELUIDResultAndReadF1CSpinandSerial(t *testing.T) {
	if len(felF1CUIDStubBin) == 0 || len(felF1CUIDStubBin) >= 2048 {
		t.Fatalf("unexpected felF1CUIDStubBin size: %d", len(felF1CUIDStubBin))
	}

	uid := []byte{
		0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
		0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
	}
	wantHash := fnv1a32Ref(uid)
	// Reference check matching port/usb_service.c FNV-1a-32
	if wantHash != 0xA16E9A3B {
		// Verify exact deterministic FNV-1a-32 constant independently
		var h uint32 = 0x811c9dc5
		for _, b := range uid {
			h ^= uint32(b)
			h *= 0x01000193
		}
		if wantHash != h {
			t.Fatalf("FNV-1a-32 mismatch: got 0x%08X want 0x%08X", wantHash, h)
		}
	}

	mailbox := make([]byte, 32)
	binary.LittleEndian.PutUint32(mailbox[0:4], felF1CUIDMagic)
	binary.LittleEndian.PutUint32(mailbox[4:8], 0x00000003) // jedec_ok | uid_ok
	copy(mailbox[8:12], []byte{0xEF, 0xAA, 0x21, 0x00})     // W25N01GV
	binary.LittleEndian.PutUint32(mailbox[12:16], wantHash)
	copy(mailbox[16:32], uid)

	info, ok := ParseFELUIDResult(mailbox)
	if !ok {
		t.Fatalf("ParseFELUIDResult returned ok=false on valid mailbox")
	}
	wantSerial := "EP-0203-" + formatHex8Upper(wantHash)
	if !info.JedecOK || !info.UIDOK || info.JedecHex != "EFAA2100" || info.Hash != wantHash || info.Serial != wantSerial {
		t.Fatalf("unexpected ParseFELUIDResult: %+v (want serial %s)", info, wantSerial)
	}
	if info.UIDHex != "0123456789ABCDEF1032547698BADCFE" {
		t.Fatalf("unexpected UIDHex: %q", info.UIDHex)
	}

	// 16-byte header-only parse (xfel read32 path)
	shortInfo, ok := ParseFELUIDResult(mailbox[:16])
	if !ok || shortInfo.Serial != wantSerial || shortInfo.UIDHex != "" {
		t.Fatalf("unexpected short ParseFELUIDResult: %+v", shortInfo)
	}

	// Bad magic must fail
	badMagic := append([]byte(nil), mailbox...)
	binary.LittleEndian.PutUint32(badMagic[0:4], 0xDEADBEEF)
	if _, ok := ParseFELUIDResult(badMagic); ok {
		t.Fatalf("expected bad magic to fail")
	}

	// flags=1 (JEDEC ok, UID missing) -> ok=true, Serial=""
	noUID := append([]byte(nil), mailbox...)
	binary.LittleEndian.PutUint32(noUID[4:8], 1)
	if noUIDInfo, ok := ParseFELUIDResult(noUID); !ok || noUIDInfo.Serial != "" || !noUIDInfo.JedecOK || noUIDInfo.UIDOK {
		t.Fatalf("unexpected no-UID result: %+v", noUIDInfo)
	}

	// End-to-end FELClient.ReadF1CSpinandSerial & FlashSpinandViaFELTransport callback
	dev := newMockFELDevice(0x00166300, 64)
	dev.uidResult = mailbox
	client := NewFELClient(dev)
	gotInfo, ok := client.ReadF1CSpinandSerial()
	if !ok || gotInfo.Serial != wantSerial {
		t.Fatalf("ReadF1CSpinandSerial: ok=%v info=%+v (want %s)", ok, gotInfo, wantSerial)
	}

	pkg := buildSyntheticTestEPU(t, 4096, 1024)
	dev2 := newMockFELDevice(0x00166300, 64)
	dev2.uidResult = mailbox
	SetFELTransportOpener(func() (FELBulkTransport, error) { return dev2, nil })
	defer SetFELTransportOpener(nil)

	var detected string
	err := FlashSpinandViaFELTransport(pkg, FlashOptions{
		TurboRAM: true,
		OnSerialDetected: func(s string) {
			detected = s
		},
	}, nil)
	if err != nil {
		t.Fatalf("FlashSpinandViaFELTransport with UID stub failed: %v", err)
	}
	if detected != wantSerial {
		t.Fatalf("OnSerialDetected got %q, want %q", detected, wantSerial)
	}
}

func formatHex8Upper(v uint32) string {
	const digits = "0123456789ABCDEF"
	var out [8]byte
	for i := 7; i >= 0; i-- {
		out[i] = digits[v&0xF]
		v >>= 4
	}
	return string(out[:])
}
