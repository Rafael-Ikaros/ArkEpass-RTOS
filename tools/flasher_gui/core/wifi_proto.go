package core

import (
	"fmt"
	"net"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

// WifiAP represents a single 2.4 GHz access point reported by `wifi scan`.
type WifiAP struct {
	Index   int    `json:"index"`
	Channel int    `json:"channel"`
	RSSI    int    `json:"rssi"`
	Sec     string `json:"sec"`
	BSSID   string `json:"bssid"`
	SSID    string `json:"ssid"`
	Hidden  bool   `json:"hidden"`
}

// WifiStatus represents parsed output of `wifi status`.
type WifiStatus struct {
	State     string `json:"state"`
	HWReady   bool   `json:"hw_ready"`
	MAC       string `json:"mac"`
	SSID      string `json:"ssid"`
	Channel   int    `json:"channel"`
	RSSI      int    `json:"rssi"`
	Sec       string `json:"sec"`
	AID       int    `json:"aid"`
	IP        string `json:"ip"`
	GW        string `json:"gw"`
	DataRX    uint64 `json:"data_rx"`
	DataTX    uint64 `json:"data_tx"`
	EapolRX   uint64 `json:"eapol_rx"`
	EapolTX   uint64 `json:"eapol_tx"`
	BhTX      uint64 `json:"bh_tx"`
	BhTXCnf   uint64 `json:"bh_tx_cnf"`
	BhRX         uint64 `json:"bh_rx"`
	BhErr        uint64 `json:"bh_err"`
	SavedSSID    string `json:"saved_ssid"`
	SavedAuto    bool   `json:"saved_auto"`
	SavedHasPass bool   `json:"saved_has_pass"`
	Raw          string `json:"raw"`
	UpdatedAt    string `json:"updated_at"`
}

// HasBoundIP returns true when wl0 holds a valid non-zero IPv4 address.
func (s WifiStatus) HasBoundIP() bool {
	if s.IP == "" || s.IP == "0.0.0.0" {
		return false
	}
	ip := net.ParseIP(s.IP)
	return ip != nil && ip.To4() != nil && !ip.IsUnspecified()
}

// ValidateDeviceIP normalizes and validates a user-supplied device IPv4 address.
// An empty string resets to DefaultDeviceIP (192.168.7.1).
func ValidateDeviceIP(raw string) (string, error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return DefaultDeviceIP, nil
	}
	s = strings.TrimPrefix(s, "http://")
	s = strings.TrimPrefix(s, "https://")
	if idx := strings.IndexByte(s, '/'); idx >= 0 {
		s = s[:idx]
	}
	s = strings.TrimSpace(s)
	ip := net.ParseIP(s)
	if ip == nil {
		return "", fmt.Errorf("无效的 IPv4 地址: %q", raw)
	}
	v4 := ip.To4()
	if v4 == nil || v4.IsUnspecified() {
		return "", fmt.Errorf("仅支持有效的非零 IPv4 地址: %q", raw)
	}
	return v4.String(), nil
}

func quoteCLIToken(tok string) (string, error) {
	for i := 0; i < len(tok); i++ {
		if tok[i] < 0x20 || tok[i] == 0x7f {
			return "", fmt.Errorf("参数包含非法控制字符")
		}
	}
	needQuote := strings.ContainsAny(tok, " \t\"'")
	if !needQuote {
		return tok, nil
	}
	if !strings.ContainsRune(tok, '"') {
		return `"` + tok + `"`, nil
	}
	if !strings.ContainsRune(tok, '\'') {
		return "'" + tok + "'", nil
	}
	return "", fmt.Errorf("参数不能同时包含单引号和双引号")
}

func formatWifiCredCmd(subcmd, ssid, password string) (string, error) {
	if ssid == "" {
		return "", fmt.Errorf("SSID 不能为空")
	}
	if len(ssid) > 32 {
		return "", fmt.Errorf("SSID 长度不能超过 32 字节")
	}
	qSSID, err := quoteCLIToken(ssid)
	if err != nil {
		return "", fmt.Errorf("SSID 无效: %w", err)
	}
	cmd := "wifi " + subcmd + " " + qSSID
	if password != "" {
		if len(password) > 64 {
			return "", fmt.Errorf("密码长度不能超过 64 字节")
		}
		qPass, err := quoteCLIToken(password)
		if err != nil {
			return "", fmt.Errorf("密码无效: %w", err)
		}
		cmd += " " + qPass
	}
	// net_service.c decodes /api/cmd?c= into char cmd[128]
	if len(cmd) >= 127 {
		return "", fmt.Errorf("SSID 与密码组合超过板端 HTTP 命令长度上限 (126 字节)")
	}
	return cmd, nil
}

// FormatWifiJoinCmd builds a safe `wifi join <ssid> [pass]` CLI line for cli_shell_tokenize.
func FormatWifiJoinCmd(ssid, password string) (string, error) {
	return formatWifiCredCmd("join", ssid, password)
}

// FormatWifiSaveCmd builds a safe `wifi save <ssid> [pass]` CLI line for syscfg persistence.
func FormatWifiSaveCmd(ssid, password string) (string, error) {
	return formatWifiCredCmd("save", ssid, password)
}

var (
	reWifiScanLine = regexp.MustCompile(`^\s*\[\s*(\d+)\]\s+ch=\s*(\d+)\s+rssi=\s*(-?\d+)\s+(\S+)\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})(?:\s+(.*))?$`)
	reWifiStatL1   = regexp.MustCompile(`Wi-Fi:\s+state=(\S+)\s+hw=(\d+)\s+mac=([0-9A-Fa-f:]+)`)
	reWifiStatL2   = regexp.MustCompile(`SSID=(.+?)\s+ch=(\d+)\s+rssi=(-?\d+)\s+sec=(\S+)\s+aid=(\d+)`)
	reWifiStatL3   = regexp.MustCompile(`wl0\s+IP=(\S+)\s+GW=(\S+)\s+\|\s+data\s+RX=(\d+)\s+TX=(\d+)\s+eapol=(\d+)/(\d+)\s+\|\s+bh\s+tx=(\d+)/(\d+)\s+rx=(\d+)\s+err=(\d+)`)
	reWifiStatL4   = regexp.MustCompile(`saved=(.+?)\s+auto=(\d+)\s+pass=(\S+)`)
	reWifiJoinOK   = regexp.MustCompile(`wifi joined '.*?' -> IP=(\S+)\s+GW=(\S+)`)
	reWifiJoinFail = regexp.MustCompile(`wifi join '.*?' failed \(rc=(-?\d+)\)`)
)

// ParseWifiScanOutput parses the CLI output of `wifi scan` and sorts APs by RSSI descending.
func ParseWifiScanOutput(out string) ([]WifiAP, error) {
	trimmed := strings.TrimSpace(out)
	if strings.Contains(trimmed, "wifi scan failed") {
		return nil, fmt.Errorf("%s", trimmed)
	}
	if trimmed == "OOM" {
		return nil, fmt.Errorf("设备内存不足 (OOM)")
	}
	if strings.Contains(trimmed, "Unknown command") {
		return nil, fmt.Errorf("当前固件不支持 wifi 命令，请先升级至 XR819 Wi-Fi 固件")
	}

	var aps []WifiAP
	for _, rawLine := range strings.Split(out, "\n") {
		line := strings.TrimRight(rawLine, "\r")
		m := reWifiScanLine.FindStringSubmatch(line)
		if m == nil {
			continue
		}
		idx, _ := strconv.Atoi(m[1])
		ch, _ := strconv.Atoi(m[2])
		rssi, _ := strconv.Atoi(m[3])
		ssid := strings.TrimSpace(m[6])
		hidden := ssid == "" || ssid == "<hidden>"
		if hidden {
			ssid = ""
		}
		aps = append(aps, WifiAP{
			Index:   idx,
			Channel: ch,
			RSSI:    rssi,
			Sec:     m[4],
			BSSID:   strings.ToUpper(m[5]),
			SSID:    ssid,
			Hidden:  hidden,
		})
	}

	sort.SliceStable(aps, func(i, j int) bool {
		if aps[i].RSSI != aps[j].RSSI {
			return aps[i].RSSI > aps[j].RSSI
		}
		return aps[i].Index < aps[j].Index
	})
	return aps, nil
}

// ParseWifiStatusOutput parses the multi-line CLI output of `wifi status`.
func ParseWifiStatusOutput(out string) (WifiStatus, error) {
	st := WifiStatus{Raw: strings.TrimSpace(out)}
	if strings.Contains(st.Raw, "Unknown command") {
		return st, fmt.Errorf("当前固件不支持 wifi 命令")
	}

	m1 := reWifiStatL1.FindStringSubmatch(out)
	if m1 == nil {
		return st, fmt.Errorf("无法解析 wifi status 输出: %s", st.Raw)
	}
	st.State = m1[1]
	st.HWReady = m1[2] == "1"
	st.MAC = strings.ToUpper(m1[3])

	if m2 := reWifiStatL2.FindStringSubmatch(out); m2 != nil {
		ssid := strings.TrimSpace(m2[1])
		if ssid != "-" {
			st.SSID = ssid
		}
		st.Channel, _ = strconv.Atoi(m2[2])
		st.RSSI, _ = strconv.Atoi(m2[3])
		st.Sec = m2[4]
		st.AID, _ = strconv.Atoi(m2[5])
	}

	if m3 := reWifiStatL3.FindStringSubmatch(out); m3 != nil {
		st.IP = m3[1]
		st.GW = m3[2]
		st.DataRX, _ = strconv.ParseUint(m3[3], 10, 64)
		st.DataTX, _ = strconv.ParseUint(m3[4], 10, 64)
		st.EapolRX, _ = strconv.ParseUint(m3[5], 10, 64)
		st.EapolTX, _ = strconv.ParseUint(m3[6], 10, 64)
		st.BhTX, _ = strconv.ParseUint(m3[7], 10, 64)
		st.BhTXCnf, _ = strconv.ParseUint(m3[8], 10, 64)
		st.BhRX, _ = strconv.ParseUint(m3[9], 10, 64)
		st.BhErr, _ = strconv.ParseUint(m3[10], 10, 64)
	}
	if m4 := reWifiStatL4.FindStringSubmatch(out); m4 != nil {
		saved := strings.TrimSpace(m4[1])
		if saved != "-" {
			st.SavedSSID = saved
		}
		st.SavedAuto = m4[2] == "1"
		st.SavedHasPass = m4[3] == "set"
	}
	return st, nil
}

// ParseWifiJoinOutput extracts DHCP IP/GW or error from `wifi join` CLI output.
func ParseWifiJoinOutput(out string) (ip, gw string, dhcpPending bool, err error) {
	trimmed := strings.TrimSpace(out)
	if strings.Contains(trimmed, "Unknown command") {
		return "", "", false, fmt.Errorf("当前固件不支持 wifi 命令")
	}
	if m := reWifiJoinFail.FindStringSubmatch(trimmed); m != nil {
		return "", "", false, fmt.Errorf("Wi-Fi 连接失败 (rc=%s)", m[1])
	}
	if m := reWifiJoinOK.FindStringSubmatch(trimmed); m != nil {
		return m[1], m[2], false, nil
	}
	if strings.Contains(trimmed, "DHCP still pending") {
		return "", "", true, nil
	}
	if strings.Contains(trimmed, "Usage: wifi") {
		return "", "", false, fmt.Errorf("命令参数错误: %s", trimmed)
	}
	return "", "", false, fmt.Errorf("未识别的 wifi join 返回: %s", trimmed)
}
