//go:build windows

package main

import (
	"encoding/binary"
	"errors"
	"os"
	"testing"
	"time"
)

func TestADBEncodeHeader(t *testing.T) {
	payload := []byte("host::\x00")
	hdr := adbEncodeHeader(adbCmdCNXN, adbVersion, adbMaxData, payload)
	if got := binary.LittleEndian.Uint32(hdr[0:4]); got != adbCmdCNXN {
		t.Fatalf("cmd=0x%08X want 0x%08X", got, adbCmdCNXN)
	}
	if got := binary.LittleEndian.Uint32(hdr[12:16]); got != uint32(len(payload)) {
		t.Fatalf("len=%d want %d", got, len(payload))
	}
	if got := binary.LittleEndian.Uint32(hdr[16:20]); got != adbChecksum(payload) {
		t.Fatalf("crc=0x%08X want 0x%08X", got, adbChecksum(payload))
	}
	if got := binary.LittleEndian.Uint32(hdr[20:24]); got != (adbCmdCNXN ^ 0xFFFFFFFF) {
		t.Fatalf("magic=0x%08X want 0x%08X", got, adbCmdCNXN^0xFFFFFFFF)
	}
}

func TestIsADBDisconnectErr(t *testing.T) {
	if !isADBDisconnectErr(errors.New("ADB ReadPipe 失败: A device attached to the system is not functioning.")) {
		t.Fatalf("expected Win32 GEN_FAILURE disconnect error to be recognized")
	}
	if !isADBDisconnectErr(errors.New("ADB ReadPipe 读到 0 字节")) {
		t.Fatalf("expected zero-byte read to be recognized as disconnect")
	}
	if isADBDisconnectErr(errors.New("ADB CNXN 握手超时")) {
		t.Fatalf("unexpected disconnect match for timeout")
	}
}

func TestLiveADBProbe(t *testing.T) {
	if os.Getenv("EPASS_LIVE_ADB_PROBE") != "1" {
		t.Skip("set EPASS_LIVE_ADB_PROBE=1 to probe live ADB device")
	}
	st := ProbeADBDevice()
	t.Logf("ProbeADBDevice: %+v", st)
	if !st.Connected || st.Error != "" {
		t.Fatalf("ADB probe failed: %+v", st)
	}

	cli, err := OpenADBClient(3000)
	if err != nil {
		t.Fatalf("OpenADBClient: %v", err)
	}
	defer cli.Close()
	banner, err := cli.Connect()
	if err != nil {
		t.Fatalf("Connect: %v", err)
	}
	t.Logf("Banner: %q", banner)

	cmd := "uname -a; echo '---CMDLINE---'; cat /proc/cmdline; echo '---TOOLS---'; which reboot devmem fw_setenv sunxi-fel 2>&1; ls -la /sbin/reboot /usr/sbin/reboot /dev/mem 2>&1; echo '---PROC---'; ls /proc/mtd /sys/class/rtc 2>&1; cat /proc/mtd 2>&1"
	out, err := cli.Shell(cmd, 4*time.Second)
	if err != nil {
		t.Fatalf("Shell: %v", err)
	}
	t.Logf("Shell output:\n%s", out)
}

func TestLiveADBKickFEL(t *testing.T) {
	if os.Getenv("EPASS_LIVE_ADB_FEL") != "1" {
		t.Skip("set EPASS_LIVE_ADB_FEL=1 to kick live ADB device into FEL")
	}
	msg, err := KickADBToFEL()
	if err != nil {
		t.Fatalf("KickADBToFEL: %v", err)
	}
	t.Logf("KickADBToFEL ok: %s", msg)
}

