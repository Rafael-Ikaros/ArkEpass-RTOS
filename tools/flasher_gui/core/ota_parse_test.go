package core

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"testing"
)

func TestParseOTAStatusOutput(t *testing.T) {
	raw := `OTA A/B Status (SoC=F1C200s 64MiB):
  booted=Slot B (src=1 load=82 ms) active=Slot B confirmed=Slot A
  trial=1 tries_left=2 rolled_back=0 rollbacks=0 bc_seq=5
  Slot A: VALID (v1.0.9-std)
  Slot B: VALID (v1.1.0-std)`

	st := ParseOTAStatusOutput(raw)
	if !st.Available {
		t.Fatalf("expected Available=true")
	}
	if st.SoC != "F1C200s 64MiB" || st.BootedSlot != "B" || st.ActiveSlot != "B" || st.ConfirmedSlot != "A" {
		t.Fatalf("unexpected slots: %+v", st)
	}
	if !st.TrialPending || st.TriesLeft != 2 || st.RolledBack {
		t.Fatalf("unexpected trial flags: %+v", st)
	}
	if !st.SlotAValid || st.SlotATag != "v1.0.9-std" || !st.SlotBValid || st.SlotBTag != "v1.1.0-std" {
		t.Fatalf("unexpected slot tags: %+v", st)
	}
}

func TestEvaluateAppUpdate(t *testing.T) {
	loc := AppPkgManifest{Slug: "bambu_panel", Version: "1.1.0", CRC32: "0x2f3da2f4", Size: 370556}

	if st, v := EvaluateAppUpdate(loc, nil, false); st != "not_installed" || v != "" {
		t.Fatalf("not_installed failed: %s %s", st, v)
	}
	if st, _ := EvaluateAppUpdate(loc, nil, true); st != "update_available" {
		t.Fatalf("missing manifest should be update_available, got %s", st)
	}
	oldVer := AppPkgManifest{Slug: "bambu_panel", Version: "1.0.0", CRC32: "0x2f3da2f4", Size: 370556}
	if st, v := EvaluateAppUpdate(loc, &oldVer, true); st != "update_available" || v != "1.0.0" {
		t.Fatalf("old version failed: %s %s", st, v)
	}
	diffCRC := AppPkgManifest{Slug: "bambu_panel", Version: "1.1.0", CRC32: "0xdeadbeef", Size: 370556}
	if st, _ := EvaluateAppUpdate(loc, &diffCRC, true); st != "update_available" {
		t.Fatalf("different CRC should be update_available, got %s", st)
	}
	same := AppPkgManifest{Slug: "bambu_panel", Version: "1.1.0", CRC32: "0x2F3DA2F4", Size: 370556}
	if st, v := EvaluateAppUpdate(loc, &same, true); st != "up_to_date" || v != "1.1.0" {
		t.Fatalf("same manifest failed: %s %s", st, v)
	}
}

func TestParseBambuConfigText(t *testing.T) {
	txt := []byte(`# comment
ip=192.168.1.55
access_code=12345678
serial=01P00A000001
camera_host=192.168.1.10:6001
cloud_only=0
`)
	cfg := ParseBambuConfigText(txt, "assets/bambulab.txt")
	if !cfg.Found || cfg.IP != "192.168.1.55" || cfg.AccessCode != "12345678" || cfg.Serial != "01P00A000001" {
		t.Fatalf("unexpected basic fields: %+v", cfg)
	}
	if cfg.CameraHost != "192.168.1.10" || cfg.CameraPort != 6001 || cfg.CloudOnly {
		t.Fatalf("unexpected camera/cloud fields: %+v", cfg)
	}
}

func TestInspectSDImageZipBytes(t *testing.T) {
	headLen := int(sdFatStartLba+1) * 512
	raw := make([]byte, headLen)
	raw[510], raw[511] = 0x55, 0xAA
	copy(raw[sdSplOffset+4:sdSplOffset+12], "eGON.BT0")
	binary.LittleEndian.PutUint32(raw[sdFwOffset:sdFwOffset+4], epfwMagic)
	copy(raw[sdFwOffset+32:sdFwOffset+64], "v1.1.0-test")
	binary.LittleEndian.PutUint32(raw[sdBlOffset:sdBlOffset+4], epfwMagic)
	raw[sdFatStartLba*512+510] = 0x55
	raw[sdFatStartLba*512+511] = 0xAA

	var zbuf bytes.Buffer
	zw := zip.NewWriter(&zbuf)
	w, err := zw.Create("epass-sdcard.img")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(raw); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}

	info, err := InspectSDImageZipBytes("内置/test/epass-sdcard.img.zip", zbuf.Bytes())
	if err != nil {
		t.Fatalf("InspectSDImageZipBytes failed: %v", err)
	}
	if !info.HasBL || info.FWTag != "v1.1.0-test" || len(info.EmbeddedZip) == 0 {
		t.Fatalf("unexpected SDImageInfo: %+v", info)
	}
}

func TestParseAppListAndBootAppOutput(t *testing.T) {
	rawApps := `Available native apps (3):
  [0] bambu_panel (拓竹副屏) [builtin]
  [1] usb_cast (电脑投屏) [builtin]
  [2] system_maintenance (系统维护) [builtin]
`
	got := ParseAppListOutput(rawApps)
	want := []string{"bambu_panel", "usb_cast", "system_maintenance"}
	if len(got) != len(want) {
		t.Fatalf("ParseAppListOutput len=%d want=%d (%v)", len(got), len(want), got)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("ParseAppListOutput[%d]=%q want=%q", i, got[i], want[i])
		}
	}

	if ba := ParseBootAppOutput("boot_app=bambu_panel (saved rc=0)\n"); ba != "bambu_panel" {
		t.Fatalf("ParseBootAppOutput got %q, want bambu_panel", ba)
	}
	if ba := ParseBootAppOutput("Current boot_app=none (valid: none|bambu_panel|usb_cast)\n"); ba != "none" {
		t.Fatalf("ParseBootAppOutput got %q, want none", ba)
	}
}
