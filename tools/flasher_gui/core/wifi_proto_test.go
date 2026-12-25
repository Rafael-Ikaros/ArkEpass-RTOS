package core

import (
	"net"
	"strings"
	"testing"
)

func TestValidateDeviceIP(t *testing.T) {
	cases := []struct {
		in      string
		want    string
		wantErr bool
	}{
		{"", DefaultDeviceIP, false},
		{"  192.168.7.1  ", "192.168.7.1", false},
		{"http://192.168.31.88/", "192.168.31.88", false},
		{"https://10.0.0.15/api/info", "10.0.0.15", false},
		{"0.0.0.0", "", true},
		{"::1", "", true},
		{"192.168.1.999", "", true},
		{"not-an-ip", "", true},
		{"192.168.1.10:80", "", true},
	}
	for _, tc := range cases {
		got, err := ValidateDeviceIP(tc.in)
		if tc.wantErr {
			if err == nil {
				t.Errorf("ValidateDeviceIP(%q): expected error, got %q", tc.in, got)
			}
			continue
		}
		if err != nil {
			t.Errorf("ValidateDeviceIP(%q): unexpected error: %v", tc.in, err)
		}
		if got != tc.want {
			t.Errorf("ValidateDeviceIP(%q) = %q, want %q", tc.in, got, tc.want)
		}
	}
}

func TestFormatWifiJoinCmd(t *testing.T) {
	cmd, err := FormatWifiJoinCmd("Studio24G", "pass12345")
	if err != nil || cmd != "wifi join Studio24G pass12345" {
		t.Fatalf("basic join cmd = %q, err=%v", cmd, err)
	}
	cmd, err = FormatWifiJoinCmd("My Home Wi-Fi", "p@ss word")
	if err != nil || cmd != `wifi join "My Home Wi-Fi" "p@ss word"` {
		t.Fatalf("spaced join cmd = %q, err=%v", cmd, err)
	}
	cmd, err = FormatWifiJoinCmd("OpenNet", "")
	if err != nil || cmd != "wifi join OpenNet" {
		t.Fatalf("open join cmd = %q, err=%v", cmd, err)
	}
	if _, err := FormatWifiJoinCmd("", "12345678"); err == nil {
		t.Fatalf("expected error on empty SSID")
	}
	if _, err := FormatWifiJoinCmd("Bad\nSSID", "1234"); err == nil {
		t.Fatalf("expected error on control char")
	}
	if _, err := FormatWifiJoinCmd(`both"'quotes`, "1234"); err == nil {
		t.Fatalf("expected error on mixed quotes")
	}
	scmd, err := FormatWifiSaveCmd("My Home Wi-Fi", "p@ss word")
	if err != nil || scmd != `wifi save "My Home Wi-Fi" "p@ss word"` {
		t.Fatalf("save cmd = %q, err=%v", scmd, err)
	}
}

func TestParseWifiScanOutput(t *testing.T) {
	sample := `Found 3 APs:
  [ 0] ch= 6 rssi= -72 WPA2-PSK AA:BB:CC:DD:EE:01  WeakNet
  [ 1] ch= 1 rssi= -41 WPA2-PSK 11:22:33:44:55:66  Rhodes Island 2.4G
  [ 2] ch=11 rssi= -55 OPEN     DE:AD:BE:EF:00:01  <hidden>
`
	aps, err := ParseWifiScanOutput(sample)
	if err != nil {
		t.Fatalf("ParseWifiScanOutput failed: %v", err)
	}
	if len(aps) != 3 {
		t.Fatalf("got %d APs, want 3", len(aps))
	}
	// Sorted by RSSI descending: -41, -55, -72
	if aps[0].SSID != "Rhodes Island 2.4G" || aps[0].RSSI != -41 || aps[0].Channel != 1 || aps[0].Sec != "WPA2-PSK" {
		t.Fatalf("unexpected aps[0]: %+v", aps[0])
	}
	if !aps[1].Hidden || aps[1].SSID != "" || aps[1].BSSID != "DE:AD:BE:EF:00:01" {
		t.Fatalf("unexpected hidden aps[1]: %+v", aps[1])
	}
	if aps[2].SSID != "WeakNet" || aps[2].RSSI != -72 {
		t.Fatalf("unexpected aps[2]: %+v", aps[2])
	}

	if _, err := ParseWifiScanOutput("wifi scan failed (rc=-5)\n"); err == nil {
		t.Fatalf("expected error on scan failure")
	}
}

func TestParseWifiStatusOutput(t *testing.T) {
	sample := `Wi-Fi: state=CONNECTED hw=1 mac=02:E5:50:B0:01:01
  SSID=Rhodes Island 2.4G ch=6 rssi=-48 sec=WPA2-PSK aid=3
  wl0 IP=192.168.31.142 GW=192.168.31.1 | data RX=120 TX=95 eapol=2/2 | bh tx=150/150 rx=180 err=0
  saved=Rhodes Island 2.4G auto=1 pass=set
`
	st, err := ParseWifiStatusOutput(sample)
	if err != nil {
		t.Fatalf("ParseWifiStatusOutput failed: %v", err)
	}
	if st.State != "CONNECTED" || !st.HWReady || st.MAC != "02:E5:50:B0:01:01" {
		t.Fatalf("bad header fields: %+v", st)
	}
	if st.SSID != "Rhodes Island 2.4G" || st.Channel != 6 || st.RSSI != -48 || st.Sec != "WPA2-PSK" || st.AID != 3 {
		t.Fatalf("bad link fields: %+v", st)
	}
	if st.IP != "192.168.31.142" || st.GW != "192.168.31.1" || !st.HasBoundIP() {
		t.Fatalf("bad ip fields: %+v", st)
	}
	if st.DataRX != 120 || st.DataTX != 95 || st.EapolRX != 2 || st.EapolTX != 2 || st.BhTX != 150 || st.BhTXCnf != 150 || st.BhRX != 180 || st.BhErr != 0 {
		t.Fatalf("bad counters: %+v", st)
	}
	if st.SavedSSID != "Rhodes Island 2.4G" || !st.SavedAuto || !st.SavedHasPass {
		t.Fatalf("bad saved wifi fields: %+v", st)
	}

	idle := `Wi-Fi: state=IDLE hw=1 mac=02:E5:50:B0:01:01
  SSID=- ch=0 rssi=0 sec=OPEN aid=0
  wl0 IP=0.0.0.0 GW=0.0.0.0 | data RX=0 TX=0 eapol=0/0 | bh tx=2/2 rx=5 err=0
`
	st2, err := ParseWifiStatusOutput(idle)
	if err != nil {
		t.Fatalf("ParseWifiStatusOutput idle failed: %v", err)
	}
	if st2.SSID != "" || st2.HasBoundIP() {
		t.Fatalf("expected empty SSID and unbound IP for idle: %+v", st2)
	}
}

func TestParseWifiJoinOutput(t *testing.T) {
	ip, gw, pend, err := ParseWifiJoinOutput("wifi joined 'Studio' -> IP=192.168.1.55 GW=192.168.1.1\n")
	if err != nil || pend || ip != "192.168.1.55" || gw != "192.168.1.1" {
		t.Fatalf("unexpected join ok: ip=%q gw=%q pend=%v err=%v", ip, gw, pend, err)
	}
	_, _, pend, err = ParseWifiJoinOutput("wifi joined 'Studio' (DHCP still pending, check 'wifi status')\n")
	if err != nil || !pend {
		t.Fatalf("expected dhcp pending: pend=%v err=%v", pend, err)
	}
	_, _, _, err = ParseWifiJoinOutput("wifi join 'Studio' failed (rc=-110)\n")
	if err == nil || !strings.Contains(err.Error(), "-110") {
		t.Fatalf("expected rc=-110 error, got %v", err)
	}
}

func TestIsPrivateLANIPv4(t *testing.T) {
	if !isPrivateLANIPv4(net.ParseIP("192.168.31.188")) || !isPrivateLANIPv4(net.ParseIP("10.0.0.5")) || !isPrivateLANIPv4(net.ParseIP("172.16.1.2")) {
		t.Fatalf("expected RFC1918 IPs to be private LAN")
	}
	if isPrivateLANIPv4(net.ParseIP("198.18.0.1")) || isPrivateLANIPv4(net.ParseIP("8.8.8.8")) {
		t.Fatalf("expected TUN 198.18.0.1 and public IP not to be private LAN")
	}
}
