package core

import (
	"archive/zip"
	"encoding/binary"
	"hash/crc32"
	"os"
	"path/filepath"
	"testing"
)

func buildSyntheticEPFW(socID uint32, tag string, payload []byte) []byte {
	buf := make([]byte, epfwHeaderSize+len(payload))
	binary.LittleEndian.PutUint32(buf[0:4], epfwMagic)
	binary.LittleEndian.PutUint32(buf[4:8], 2) // version 2
	binary.LittleEndian.PutUint32(buf[8:12], uint32(len(payload)))
	binary.LittleEndian.PutUint32(buf[12:16], 0x80000000)
	binary.LittleEndian.PutUint32(buf[16:20], 0x80000000)
	binary.LittleEndian.PutUint32(buf[20:24], crc32.ChecksumIEEE(payload))
	binary.LittleEndian.PutUint32(buf[24:28], 0) // hdr crc placeholder
	binary.LittleEndian.PutUint32(buf[28:32], socID)
	copy(buf[32:64], []byte(tag))
	binary.LittleEndian.PutUint32(buf[24:28], crc32.ChecksumIEEE(buf[:epfwHeaderSize]))
	copy(buf[epfwHeaderSize:], payload)
	return buf
}

func buildSyntheticEPU(tag string, bl, spl, fw []byte) []byte {
	hdr := make([]byte, epuHeaderSize)
	binary.LittleEndian.PutUint32(hdr[0:4], epuMagic)
	binary.LittleEndian.PutUint32(hdr[4:8], epuVersion)
	binary.LittleEndian.PutUint32(hdr[8:12], 1)
	copy(hdr[16:48], []byte(tag))

	cur := uint32(epuHeaderSize)
	blOff := cur
	binary.LittleEndian.PutUint32(hdr[48:52], blOff)
	binary.LittleEndian.PutUint32(hdr[52:56], uint32(len(bl)))
	binary.LittleEndian.PutUint32(hdr[56:60], crc32.ChecksumIEEE(bl))
	cur += uint32(len(bl))

	splOff := cur
	cur += uint32(len(spl))
	fwOff := cur

	off := 64
	binary.LittleEndian.PutUint32(hdr[off:off+4], socF1C200S)
	binary.LittleEndian.PutUint32(hdr[off+4:off+8], 0)
	binary.LittleEndian.PutUint32(hdr[off+8:off+12], fwOff)
	binary.LittleEndian.PutUint32(hdr[off+12:off+16], uint32(len(fw)))
	binary.LittleEndian.PutUint32(hdr[off+16:off+20], crc32.ChecksumIEEE(fw))
	binary.LittleEndian.PutUint32(hdr[off+20:off+24], splOff)
	binary.LittleEndian.PutUint32(hdr[off+24:off+28], uint32(len(spl)))
	binary.LittleEndian.PutUint32(hdr[off+28:off+32], crc32.ChecksumIEEE(spl))

	binary.LittleEndian.PutUint32(hdr[12:16], crc32.ChecksumIEEE(hdr))

	out := make([]byte, 0, epuHeaderSize+len(bl)+len(spl)+len(fw))
	out = append(out, hdr...)
	out = append(out, bl...)
	out = append(out, spl...)
	out = append(out, fw...)
	return out
}

func TestLoadFirmwarePackageEPUAndEPFW(t *testing.T) {
	tmp := t.TempDir()
	bl := buildSyntheticEPFW(socF1C200S, "BL-TEST", []byte("bootloader-bytes"))
	spl := []byte("eGON.BT0-spl-nand-bytes")
	fw := buildSyntheticEPFW(socF1C200S, "ArkEPass-RTOS-v1.0.1", []byte("freertos-app-payload"))

	epuPath := filepath.Join(tmp, "epass-universal.epu")
	if err := os.WriteFile(epuPath, buildSyntheticEPU("ArkEPass-RTOS-v1.0.1", bl, spl, fw), 0o644); err != nil {
		t.Fatal(err)
	}
	pkg, err := LoadFirmwarePackage(epuPath)
	if err != nil {
		t.Fatalf("LoadFirmwarePackage(.epu) failed: %v", err)
	}
	if !pkg.IsEPU || pkg.ReleaseTag != "ArkEPass-RTOS-v1.0.1" || len(pkg.Entries) != 1 {
		t.Fatalf("unexpected EPU metadata: %+v", pkg)
	}
	gotSpl, gotBl, gotFw, err := pkg.ExtractForSoc(socF1C200S)
	if err != nil {
		t.Fatalf("ExtractForSoc failed: %v", err)
	}
	if len(gotSpl) != len(spl) || len(gotBl) != len(bl) || len(gotFw) != len(fw) {
		t.Fatalf("extracted sizes mismatch: spl=%d bl=%d fw=%d", len(gotSpl), len(gotBl), len(gotFw))
	}

	epfwPath := filepath.Join(tmp, "epass-fw.epfw")
	if err := os.WriteFile(epfwPath, fw, 0o644); err != nil {
		t.Fatal(err)
	}
	pkg2, err := LoadFirmwarePackage(epfwPath)
	if err != nil {
		t.Fatalf("LoadFirmwarePackage(.epfw) failed: %v", err)
	}
	if pkg2.IsEPU || pkg2.SingleSocID != socF1C200S {
		t.Fatalf("unexpected EPFW metadata: %+v", pkg2)
	}
}

func TestInspectSDImageAndZip(t *testing.T) {
	tmp := t.TempDir()
	imgSize := (sdFatStartLba + 16) * 512
	img := make([]byte, imgSize)
	// MBR boot signature + partition 1 (type 0x0C, start sdFatStartLba)
	img[510] = 0x55
	img[511] = 0xAA
	img[446+4] = 0x0C
	binary.LittleEndian.PutUint32(img[446+8:446+12], sdFatStartLba)
	binary.LittleEndian.PutUint32(img[446+12:446+16], 16)
	// eGON.BT0 at offset 8 KiB + 4
	copy(img[sdSplOffset+4:sdSplOffset+12], []byte("eGON.BT0"))
	// EPFW at sector 128
	fw := buildSyntheticEPFW(socF1C200S, "ArkEPass-RTOS-v1.0.1", []byte("sd-rtos"))
	copy(img[sdFwOffset:], fw)
	// Bootloader at sector 20480
	bl := buildSyntheticEPFW(socF1C200S, "BL-SD", []byte("sd-bl"))
	copy(img[sdBlOffset:], bl)

	imgPath := filepath.Join(tmp, "epass-sdcard.img")
	if err := os.WriteFile(imgPath, img, 0o644); err != nil {
		t.Fatal(err)
	}
	info, err := InspectSDImage(imgPath)
	if err != nil {
		t.Fatalf("InspectSDImage(.img) failed: %v", err)
	}
	if !info.HasBL || info.FWTag != "ArkEPass-RTOS-v1.0.1" {
		t.Fatalf("unexpected SDImageInfo: %+v", info)
	}

	zipPath := filepath.Join(tmp, "ArkEPass-RTOS-SDCard-v1.0.1.img.zip")
	zf, err := os.Create(zipPath)
	if err != nil {
		t.Fatal(err)
	}
	zw := zip.NewWriter(zf)
	w, err := zw.Create("epass-sdcard.img")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(img); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := zf.Close(); err != nil {
		t.Fatal(err)
	}

	zinfo, err := InspectSDImage(zipPath)
	if err != nil {
		t.Fatalf("InspectSDImage(.img.zip) failed: %v", err)
	}
	if !zinfo.IsZip || !zinfo.HasBL || zinfo.FWTag != "ArkEPass-RTOS-v1.0.1" {
		t.Fatalf("unexpected zipped SDImageInfo: %+v", zinfo)
	}
}

func TestBuildRamFlashJob(t *testing.T) {
	epu := []byte("synthetic-epu-payload-bytes")
	job := BuildRamFlashJob(epu, FlashOptions{
		TurboRAM:     true,
		FactoryClean: true,
		Preconfig:    true,
		BoardRev:     3, // v0.6
		ScreenType:   0, // laowu
		SwapBR:       true,
		BootMode:     rfjBootQuickStart,
		Brightness:   6,
		UITheme:      2, // endfield
	})
	if len(job) != 64 {
		t.Fatalf("expected 64-byte RFJ1 job, got %d", len(job))
	}
	if binary.LittleEndian.Uint32(job[0:4]) != rfjMagic {
		t.Fatalf("bad magic")
	}
	if binary.LittleEndian.Uint32(job[8:12]) != (rfjFlagEraseAll | rfjFlagPreconfig | rfjFlagAutoReboot) {
		t.Fatalf("bad flags: 0x%x", binary.LittleEndian.Uint32(job[8:12]))
	}
	if job[24] != 3 || job[25] != 0 || job[26] != 1 || job[27] != rfjBootQuickStart || job[28] != 6 || job[29] != 2 {
		t.Fatalf("bad preconfig fields: %v", job[24:30])
	}
	if crc32.ChecksumIEEE(job[0:60]) != binary.LittleEndian.Uint32(job[60:64]) {
		t.Fatalf("RFJ1 CRC32 mismatch")
	}

	// Out-of-range UITheme (>5) must safely encode as 0xFF (keep default) with valid CRC32
	jobDef := BuildRamFlashJob(epu, FlashOptions{
		Preconfig:  true,
		BoardRev:   3,
		ScreenType: 5, // hg4274 -> auto swap_br=0
		UITheme:    0xFF,
	})
	if jobDef[25] != 5 || jobDef[26] != 0 || jobDef[29] != 0xFF {
		t.Fatalf("expected screen=5 swap=0 theme=0xFF, got %v", jobDef[25:30])
	}
	if crc32.ChecksumIEEE(jobDef[0:60]) != binary.LittleEndian.Uint32(jobDef[60:64]) {
		t.Fatalf("RFJ1 default-theme CRC32 mismatch")
	}
	jobInvalidTheme := BuildRamFlashJob(epu, FlashOptions{ScreenType: 3, UITheme: 99})
	if jobInvalidTheme[25] != 2 || jobInvalidTheme[26] != 0 || jobInvalidTheme[29] != 0xFF {
		t.Fatalf("expected deprecated screen 3->2 (swap=0) and invalid theme 99->0xFF, got %v", jobInvalidTheme[25:30])
	}
	if crc32.ChecksumIEEE(jobInvalidTheme[0:60]) != binary.LittleEndian.Uint32(jobInvalidTheme[60:64]) {
		t.Fatalf("RFJ1 invalid-theme CRC32 mismatch")
	}

	// RFJ1 with attached TPK1 theme pack populates bytes [32:44] and preserves CRC32 over [0:60]
	tpk, err := BuildThemePackTPK1("my_custom_01", map[string][]byte{
		"theme.json":    []byte(`{"id":"my_custom_01","name":"Custom"}`),
		"epconfig.json": []byte(`{"version":1}`),
	})
	if err != nil {
		t.Fatalf("BuildThemePackTPK1 failed: %v", err)
	}
	jobTPK := BuildRamFlashJob(epu, FlashOptions{
		TurboRAM:   true,
		Preconfig:  true,
		BoardRev:   3,
		ScreenType: 5,
		ThemeID:    "my_custom_01",
		ThemePack:  tpk,
	})
	if jobTPK[29] != 0xFF || jobTPK[30] != 0 || jobTPK[31] != 0 {
		t.Fatalf("unexpected theme hint / pad bytes: %v", jobTPK[29:32])
	}
	if gotAddr := binary.LittleEndian.Uint32(jobTPK[32:36]); gotAddr != rfjThemeAddr {
		t.Fatalf("theme_addr = 0x%08X, want 0x%08X", gotAddr, rfjThemeAddr)
	}
	if gotSz := binary.LittleEndian.Uint32(jobTPK[36:40]); gotSz != uint32(len(tpk)) {
		t.Fatalf("theme_size = %d, want %d", gotSz, len(tpk))
	}
	if gotCRC := binary.LittleEndian.Uint32(jobTPK[40:44]); gotCRC != crc32.ChecksumIEEE(tpk) {
		t.Fatalf("theme_crc32 mismatch: 0x%08X != 0x%08X", gotCRC, crc32.ChecksumIEEE(tpk))
	}
	if crc32.ChecksumIEEE(jobTPK[0:60]) != binary.LittleEndian.Uint32(jobTPK[60:64]) {
		t.Fatalf("RFJ1 TPK1 CRC32 mismatch")
	}
}

func TestBuildThemePackTPK1(t *testing.T) {
	files := map[string][]byte{
		"theme.json":    []byte(`{"id":"rhine_v2","name":"Rhine V2"}`),
		"boot_logo.png": []byte{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A},
	}
	tpk, err := BuildThemePackTPK1("rhine_v2", files)
	if err != nil {
		t.Fatalf("BuildThemePackTPK1 failed: %v", err)
	}
	dataStart := tpkHeaderSize + 2*tpkEntrySize
	wantTotal := dataStart + len(files["boot_logo.png"]) + len(files["theme.json"])
	if len(tpk) != wantTotal {
		t.Fatalf("tpk len = %d, want %d", len(tpk), wantTotal)
	}
	if binary.LittleEndian.Uint32(tpk[0:4]) != tpkMagic || binary.LittleEndian.Uint32(tpk[4:8]) != tpkVersion {
		t.Fatalf("bad TPK1 magic/version")
	}
	if cstr(tpk[8:32]) != "rhine_v2" {
		t.Fatalf("bad TPK1 theme_id: %q", cstr(tpk[8:32]))
	}
	if binary.LittleEndian.Uint32(tpk[32:36]) != 2 || binary.LittleEndian.Uint32(tpk[36:40]) != uint32(wantTotal) {
		t.Fatalf("bad TPK1 file_count/total_size")
	}
	if binary.LittleEndian.Uint32(tpk[40:44]) != crc32.ChecksumIEEE(tpk[dataStart:]) {
		t.Fatalf("bad TPK1 payload_crc32")
	}
	if binary.LittleEndian.Uint32(tpk[44:48]) != crc32.ChecksumIEEE(tpk[0:44]) {
		t.Fatalf("bad TPK1 header_crc32")
	}
	e0 := tpk[tpkHeaderSize : tpkHeaderSize+tpkEntrySize]
	e1 := tpk[tpkHeaderSize+tpkEntrySize : tpkHeaderSize+2*tpkEntrySize]
	if cstr(e0[0:40]) != "boot_logo.png" || cstr(e1[0:40]) != "theme.json" {
		t.Fatalf("unexpected entry ordering: %q, %q", cstr(e0[0:40]), cstr(e1[0:40]))
	}
	off0 := binary.LittleEndian.Uint32(e0[40:44])
	sz0 := binary.LittleEndian.Uint32(e0[44:48])
	if binary.LittleEndian.Uint32(e0[48:52]) != crc32.ChecksumIEEE(tpk[off0:off0+sz0]) {
		t.Fatalf("entry 0 data_crc32 mismatch")
	}

	if _, err := BuildThemePackTPK1("../evil", files); err == nil {
		t.Fatalf("expected error for traversal theme ID")
	}
	if _, err := BuildThemePackTPK1("UpperBad", files); err == nil {
		t.Fatalf("expected error for uppercase theme ID")
	}
	if _, err := BuildThemePackTPK1("ok_id", map[string][]byte{"../evil.json": []byte("{}")}); err == nil {
		t.Fatalf("expected error for traversal filename")
	}
	if _, err := BuildThemePackTPK1("ok_id", map[string][]byte{"sub/a.json": []byte("{}")}); err == nil {
		t.Fatalf("expected error for nested path filename")
	}
	if _, err := BuildThemePackTPK1("ok_id", map[string][]byte{}); err == nil {
		t.Fatalf("expected error for empty file map")
	}
}

func TestDefaultSwapBRForScreen(t *testing.T) {
	cases := []struct {
		scr  uint8
		want bool
	}{
		{0, true},  // laowu
		{1, false}, // hsd
		{2, false}, // boe
		{5, false}, // hg4274
		{6, true},  // lcd10
	}
	for _, tc := range cases {
		if got := DefaultSwapBRForScreen(tc.scr); got != tc.want {
			t.Fatalf("DefaultSwapBRForScreen(%d) = %v, want %v", tc.scr, got, tc.want)
		}
	}
}

func TestLoadUnifiedBundle(t *testing.T) {
	tmp := t.TempDir()
	bl := buildSyntheticEPFW(socF1C200S, "BL-BUNDLE", []byte("bootloader-bytes"))
	spl := []byte("eGON.BT0-spl-nand-bytes")
	fw := buildSyntheticEPFW(socF1C200S, "ArkEPass-RTOS-v1.1.0", []byte("freertos-app-payload"))
	epuBytes := buildSyntheticEPU("ArkEPass-RTOS-v1.1.0", bl, spl, fw)

	imgSize := (sdFatStartLba + 16) * 512
	img := make([]byte, imgSize)
	img[510] = 0x55
	img[511] = 0xAA
	copy(img[sdSplOffset+4:sdSplOffset+12], []byte("eGON.BT0"))
	copy(img[sdFwOffset:], fw)
	copy(img[sdBlOffset:], bl)

	bundleZip := filepath.Join(tmp, "ArkEPass-RTOS-Firmware-Bundle-v1.1.0.zip")
	zf, err := os.Create(bundleZip)
	if err != nil {
		t.Fatal(err)
	}
	zw := zip.NewWriter(zf)
	w1, err := zw.Create("epass-universal.epu")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w1.Write(epuBytes); err != nil {
		t.Fatal(err)
	}
	w2, err := zw.Create("epass-sdcard.img")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w2.Write(img); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := zf.Close(); err != nil {
		t.Fatal(err)
	}

	res, err := LoadUnifiedBundle(bundleZip)
	if err != nil {
		t.Fatalf("LoadUnifiedBundle failed: %v", err)
	}
	if res.FW == nil || !res.FW.IsEPU || res.FW.ReleaseTag != "ArkEPass-RTOS-v1.1.0" {
		t.Fatalf("expected EPU in unified bundle, got: %+v", res.FW)
	}
	if res.SD == nil || !res.SD.IsZip || res.SD.FWTag != "ArkEPass-RTOS-v1.1.0" {
		t.Fatalf("expected SD image in unified bundle, got: %+v", res.SD)
	}
}
