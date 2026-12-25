package core

import (
	"bytes"
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	bambuBaseCN     = "https://api.bambulab.cn"
	bambuBaseGlobal = "https://api.bambulab.com"
	bambuUserAgent  = "BambuStudio/01.10.01.50"
	bambuClientVer  = "01.10.01.50"
)

type BambuSession struct {
	Region  string `json:"region"` // "cn" or "global"
	BaseURL string `json:"base_url"`
	Account string `json:"account"`
	Token   string `json:"token"`
	UID     string `json:"uid"`
}

type BambuDevice struct {
	Serial     string `json:"dev_id"`
	Name       string `json:"name"`
	ModelName  string `json:"dev_model_name"`
	ProdName   string `json:"dev_product_name"`
	AccessCode string `json:"dev_access_code"`
	Online     bool   `json:"online"`
	LANIP      string `json:"lan_ip"` // populated via SSDP discovery
}

func (d BambuDevice) ModelCode() string {
	raw := d.ProdName
	if raw == "" {
		raw = d.ModelName
	}
	s := strings.ToUpper(strings.ReplaceAll(strings.ReplaceAll(raw, " ", ""), "-", ""))
	switch {
	case strings.Contains(s, "A1MINI"):
		return "A1MINI"
	case strings.Contains(s, "A1"):
		return "A1"
	case strings.Contains(s, "P1S"):
		return "P1S"
	case strings.Contains(s, "P1P"):
		return "P1P"
	case strings.Contains(s, "X1"):
		return "X1C"
	case strings.Contains(s, "H2D"):
		return "H2D"
	case strings.Contains(s, "X2D"):
		return "X2D"
	case s != "":
		return s
	default:
		return "A1"
	}
}

func (d BambuDevice) DisplayLabel() string {
	name := d.Name
	if name == "" {
		name = d.Serial
	}
	st := "离线"
	if d.Online {
		st = "在线"
	}
	ipTag := "仅云端"
	if d.LANIP != "" {
		ipTag = "局域网 " + d.LANIP
	}
	return fmt.Sprintf("%s [%s] · %s · %s · SN:%s", name, d.ModelCode(), st, ipTag, d.Serial)
}

type BambuCloudClient struct {
	HTTP         *http.Client
	OverrideBase string // for unit tests
}

func NewBambuCloudClient() *BambuCloudClient {
	return &BambuCloudClient{
		HTTP: &http.Client{Timeout: 20 * time.Second},
	}
}

func (c *BambuCloudClient) baseForRegion(region string) string {
	if c.OverrideBase != "" {
		return strings.TrimRight(c.OverrideBase, "/")
	}
	if strings.EqualFold(region, "global") {
		return bambuBaseGlobal
	}
	return bambuBaseCN
}

func BambuMQTTHostForRegion(region string) string {
	if strings.EqualFold(region, "global") {
		return "us.mqtt.bambulab.com"
	}
	return "cn.mqtt.bambulab.com"
}

func (c *BambuCloudClient) doJSON(base, path, method string, body any, token string) (int, map[string]any, error) {
	var r io.Reader
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			return 0, nil, err
		}
		r = bytes.NewReader(b)
	}
	req, err := http.NewRequest(method, base+path, r)
	if err != nil {
		return 0, nil, err
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("Accept", "application/json")
	req.Header.Set("User-Agent", bambuUserAgent)
	req.Header.Set("X-BBL-Client-Type", "slicer")
	req.Header.Set("X-BBL-Client-Version", bambuClientVer)
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	hc := c.HTTP
	if hc == nil {
		hc = &http.Client{Timeout: 20 * time.Second}
	}
	resp, err := hc.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	raw, _ := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	out := map[string]any{}
	if len(bytes.TrimSpace(raw)) > 0 {
		if err := json.Unmarshal(raw, &out); err != nil {
			out["raw"] = string(raw)
		}
	}
	return resp.StatusCode, out, nil
}

// SendCode sends a passwordless login verification code to an email address or phone number.
func (c *BambuCloudClient) SendCode(region, account string) error {
	account = strings.TrimSpace(account)
	if account == "" {
		return errors.New("请先输入拓竹账号（邮箱或手机号）")
	}
	base := c.baseForRegion(region)
	path := "/v1/user-service/user/sendsmscode"
	field := "phone"
	if strings.Contains(account, "@") {
		path = "/v1/user-service/user/sendemail/code"
		field = "email"
	}
	status, reply, err := c.doJSON(base, path, http.MethodPost, map[string]any{
		field:  account,
		"type": "codeLogin",
	}, "")
	if err != nil {
		return fmt.Errorf("发送验证码网络失败: %w", err)
	}
	if status != http.StatusOK && status != http.StatusNoContent {
		return fmt.Errorf("发送验证码失败 (HTTP %d): %v", status, reply)
	}
	return nil
}

// Login authenticates with email/phone + 6-digit verification code and resolves numeric UID.
func (c *BambuCloudClient) Login(region, account, code string) (*BambuSession, error) {
	account = strings.TrimSpace(account)
	code = strings.TrimSpace(code)
	if account == "" || code == "" {
		return nil, errors.New("请输入账号和 6 位验证码")
	}
	if region != "global" {
		region = "cn"
	}
	base := c.baseForRegion(region)
	status, reply, err := c.doJSON(base, "/v1/user-service/user/login", http.MethodPost, map[string]any{
		"account": account,
		"code":    code,
	}, "")
	if err != nil {
		return nil, fmt.Errorf("登录网络失败: %w", err)
	}
	token, _ := reply["accessToken"].(string)
	if status != http.StatusOK || token == "" {
		return nil, fmt.Errorf("登录失败 (HTTP %d): %v", status, reply)
	}

	uid, err := c.fetchUID(base, token)
	if err != nil {
		return nil, err
	}
	return &BambuSession{
		Region:  region,
		BaseURL: base,
		Account: account,
		Token:   token,
		UID:     uid,
	}, nil
}

func (c *BambuCloudClient) fetchUID(base, token string) (string, error) {
	status, reply, err := c.doJSON(base, "/v1/design-user-service/my/preference", http.MethodGet, nil, token)
	if err != nil {
		return "", fmt.Errorf("获取用户 UID 失败: %w", err)
	}
	if status != http.StatusOK {
		return "", fmt.Errorf("获取用户 UID 失败 (HTTP %d): %v", status, reply)
	}
	switch v := reply["uid"].(type) {
	case float64:
		return strconv.FormatInt(int64(v), 10), nil
	case string:
		if v != "" {
			return v, nil
		}
	}
	return "", errors.New("拓竹账号接口未返回有效 UID")
}

// FetchDevices retrieves all Bambu Lab printers bound to the logged-in account.
func (c *BambuCloudClient) FetchDevices(sess *BambuSession) ([]BambuDevice, error) {
	if sess == nil || sess.Token == "" {
		return nil, errors.New("尚未登录拓竹账号")
	}
	base := sess.BaseURL
	if base == "" {
		base = c.baseForRegion(sess.Region)
	}
	status, reply, err := c.doJSON(base, "/v1/iot-service/api/user/bind", http.MethodGet, nil, sess.Token)
	if err != nil {
		return nil, fmt.Errorf("拉取打印机列表失败: %w", err)
	}
	if status != http.StatusOK {
		return nil, fmt.Errorf("拉取打印机列表失败 (HTTP %d): %v", status, reply)
	}
	rawList, _ := reply["devices"].([]any)
	b, _ := json.Marshal(rawList)
	var devs []BambuDevice
	if err := json.Unmarshal(b, &devs); err != nil {
		return nil, err
	}
	return devs, nil
}

// ParseBambuSSDP extracts (serial, ip) from a Bambu Lab SSDP broadcast packet.
func ParseBambuSSDP(pkt []byte, fallbackIP string) (serial, ip string, ok bool) {
	lines := strings.Split(string(pkt), "\n")
	for _, raw := range lines {
		ln := strings.TrimSpace(raw)
		if idx := strings.IndexByte(ln, ':'); idx > 0 {
			k := strings.ToLower(strings.TrimSpace(ln[:idx]))
			v := strings.TrimSpace(ln[idx+1:])
			switch k {
			case "usn":
				serial = v
			case "location":
				if net.ParseIP(v) != nil {
					ip = v
				}
			}
		}
	}
	if serial == "" {
		return "", "", false
	}
	if ip == "" {
		ip = fallbackIP
	}
	if net.ParseIP(ip) == nil {
		return "", "", false
	}
	return serial, ip, true
}

// DiscoverLANPrinters listens briefly for Bambu Lab SSDP announcements on UDP :2021
// to automatically match printer serial numbers to their LAN IP addresses.
func DiscoverLANPrinters(timeout time.Duration) map[string]string {
	found := map[string]string{}
	if timeout <= 0 {
		timeout = 3 * time.Second
	}
	mcastAddr, err := net.ResolveUDPAddr("udp4", "239.255.255.250:2021")
	if err != nil {
		return found
	}
	conn, err := net.ListenMulticastUDP("udp4", nil, mcastAddr)
	if err != nil {
		// Fallback to plain UDP :2021 bind if multicast join fails on some adapters
		conn, err = net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: 2021})
		if err != nil {
			return found
		}
	}
	defer conn.Close()

	// Send an optional M-SEARCH nudge (printers also broadcast passively every ~5s)
	msearch := "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1990\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: urn:bambulab-com:device:3dprinter:1\r\n\r\n"
	_, _ = conn.WriteToUDP([]byte(msearch), &net.UDPAddr{IP: net.IPv4(239, 255, 255, 250), Port: 1990})

	_ = conn.SetReadDeadline(time.Now().Add(timeout))
	buf := make([]byte, 2048)
	for {
		n, src, err := conn.ReadFromUDP(buf)
		if err != nil {
			break
		}
		fbIP := ""
		if src != nil && src.IP != nil {
			fbIP = src.IP.String()
		}
		if ser, ip, ok := ParseBambuSSDP(buf[:n], fbIP); ok {
			found[ser] = ip
		}
	}
	return found
}

// FetchPrinterLANInfoViaCloud queries Bambu Cloud MQTT `pushall` once (~1s) to
// read the printer's self-reported LAN IP (`print.net.info[].ip`) and RTSP URL
// (`print.ipcam.rtsp_url`). Works even across VLANs/routers where SSDP multicast cannot cross!
func FetchPrinterLANInfoViaCloud(sess *BambuSession, serial string) (lanIP, rtspURL string) {
	if sess == nil || sess.Token == "" || sess.UID == "" || serial == "" {
		return "", ""
	}
	host := BambuMQTTHostForRegion(sess.Region)
	dialer := &net.Dialer{Timeout: 5 * time.Second}
	conn, err := tls.DialWithDialer(dialer, "tcp", net.JoinHostPort(host, "8883"), &tls.Config{
		ServerName: host,
	})
	if err != nil {
		return "", ""
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(6 * time.Second))

	encStr := func(s string) []byte {
		b := make([]byte, 2+len(s))
		binary.BigEndian.PutUint16(b[:2], uint16(len(s)))
		copy(b[2:], s)
		return b
	}
	encPkt := func(pktType byte, body []byte) []byte {
		var out bytes.Buffer
		out.WriteByte(pktType)
		n := len(body)
		for {
			b := byte(n & 0x7F)
			n >>= 7
			if n > 0 {
				b |= 0x80
			}
			out.WriteByte(b)
			if n == 0 {
				break
			}
		}
		out.Write(body)
		return out.Bytes()
	}

	var connBody bytes.Buffer
	connBody.Write(encStr("MQTT"))
	connBody.Write([]byte{0x04, 0xC2, 0x00, 0x3C})
	connBody.Write(encStr(fmt.Sprintf("epass_ip_%d", time.Now().UnixNano()&0xFFFFFF)))
	connBody.Write(encStr("u_" + sess.UID))
	connBody.Write(encStr(sess.Token))
	if _, err := conn.Write(encPkt(0x10, connBody.Bytes())); err != nil {
		return "", ""
	}
	ack := make([]byte, 4)
	if _, err := io.ReadFull(conn, ack); err != nil || ack[0] != 0x20 || ack[3] != 0x00 {
		return "", ""
	}

	var subBody bytes.Buffer
	subBody.Write([]byte{0x00, 0x01})
	subBody.Write(encStr("device/" + serial + "/report"))
	subBody.WriteByte(0x00)
	if _, err := conn.Write(encPkt(0x82, subBody.Bytes())); err != nil {
		return "", ""
	}

	pushPayload := `{"pushing":{"sequence_id":"1","command":"pushall","version":1,"push_target":1}}`
	var pubBody bytes.Buffer
	pubBody.Write(encStr("device/" + serial + "/request"))
	pubBody.WriteString(pushPayload)
	if _, err := conn.Write(encPkt(0x30, pubBody.Bytes())); err != nil {
		return "", ""
	}

	deadline := time.Now().Add(4500 * time.Millisecond)
	for time.Now().Before(deadline) {
		var b0 [1]byte
		if _, err := io.ReadFull(conn, b0[:]); err != nil {
			break
		}
		rem, mult := 0, 1
		for i := 0; i < 4; i++ {
			var vb [1]byte
			if _, err := io.ReadFull(conn, vb[:]); err != nil {
				return lanIP, rtspURL
			}
			rem += int(vb[0]&0x7F) * mult
			if (vb[0] & 0x80) == 0 {
				break
			}
			mult *= 128
		}
		if rem <= 0 || rem > 256*1024 {
			if rem > 0 {
				_, _ = io.CopyN(io.Discard, conn, int64(rem))
			}
			continue
		}
		body := make([]byte, rem)
		if _, err := io.ReadFull(conn, body); err != nil {
			break
		}
		if (b0[0] >> 4) != 3 {
			continue
		}
		if len(body) < 2 {
			continue
		}
		tlen := int(binary.BigEndian.Uint16(body[:2]))
		off := 2 + tlen
		if ((b0[0] >> 1) & 3) > 0 {
			off += 2
		}
		if off >= len(body) {
			continue
		}
		var doc struct {
			Print struct {
				IPCam struct {
					RTSPURL string `json:"rtsp_url"`
				} `json:"ipcam"`
				Net struct {
					Info []struct {
						IP uint32 `json:"ip"`
					} `json:"info"`
				} `json:"net"`
			} `json:"print"`
		}
		if json.Unmarshal(body[off:], &doc) != nil {
			continue
		}
		for _, ni := range doc.Print.Net.Info {
			if ni.IP != 0 {
				var ipb [4]byte
				binary.LittleEndian.PutUint32(ipb[:], ni.IP)
				lanIP = net.IP(ipb[:]).String()
				break
			}
		}
		if doc.Print.IPCam.RTSPURL != "" && doc.Print.IPCam.RTSPURL != "disable" {
			rtspURL = doc.Print.IPCam.RTSPURL
		}
		if lanIP != "" || rtspURL != "" {
			break
		}
	}
	return lanIP, rtspURL
}

// BuildBambuConfigText generates a bambulab.txt compatible with both ArkEPass FreeRTOS
// (bambu_panel.epapp) and buildroot-epass-b01 Linux firmware.
func BuildBambuConfigText(sess *BambuSession, dev BambuDevice, lanIP string, cloudOnly bool) string {
	return BuildBambuConfigTextWithCamera(sess, dev, lanIP, cloudOnly, "", 0)
}

// BuildBambuConfigTextWithCamera optionally writes camera_host/camera_port for the
// USB-independent LAN :6000 camera bridge (X2D/H2D/X1C over onboard Wi-Fi).
func BuildBambuConfigTextWithCamera(sess *BambuSession, dev BambuDevice, lanIP string, cloudOnly bool, camHost string, camPort int) string {
	lanIP = strings.TrimSpace(lanIP)
	camHost = strings.TrimSpace(camHost)
	useLAN := !cloudOnly && lanIP != "" && len(dev.AccessCode) == 8

	var sb strings.Builder
	sb.WriteString("# ArkEPass 拓竹副屏配置（由桌面工具箱自动登录生成）\n")
	if useLAN {
		sb.WriteString("mode=lan\n")
		sb.WriteString("printer_ip=" + lanIP + "\n")
		sb.WriteString("access_code=" + dev.AccessCode + "\n")
		sb.WriteString("camera=1\n")
		if camHost != "" {
			sb.WriteString("camera_host=" + camHost + "\n")
			if camPort > 0 && camPort != 6000 {
				sb.WriteString(fmt.Sprintf("camera_port=%d\n", camPort))
			} else {
				sb.WriteString("camera_port=6000\n")
			}
		}
	} else {
		sb.WriteString("mode=cloud\n")
		sb.WriteString("camera=0\n")
	}
	sb.WriteString("printer_serial=" + dev.Serial + "\n")
	name := dev.Name
	if name == "" {
		name = "Bambu " + dev.ModelCode()
	}
	sb.WriteString("printer_name=" + name + "\n")
	sb.WriteString("printer_model=" + dev.ModelCode() + "\n")
	sb.WriteString("tls_verify=0\n")
	sb.WriteString("rotation=0\n")
	sb.WriteString("window_corner=tr\n")

	if sess != nil && sess.UID != "" && sess.Token != "" {
		sb.WriteString("cloud_host=" + BambuMQTTHostForRegion(sess.Region) + "\n")
		sb.WriteString("cloud_account=u_" + sess.UID + "\n")
		sb.WriteString("cloud_token=" + sess.Token + "\n")
		sb.WriteString("cloud_serial=" + dev.Serial + "\n")
	}
	return sb.String()
}

var (
	bambuSessionDirMu sync.RWMutex
	bambuSessionDir   string
)

// SetBambuSessionDir overrides the directory where bambu_cloud.json is stored.
// Passing an empty string restores the default os.UserConfigDir()/ArkEPass path.
func SetBambuSessionDir(dir string) {
	bambuSessionDirMu.Lock()
	bambuSessionDir = strings.TrimSpace(dir)
	bambuSessionDirMu.Unlock()
}

func bambuSessionPath() string {
	bambuSessionDirMu.RLock()
	customDir := bambuSessionDir
	bambuSessionDirMu.RUnlock()
	if customDir != "" {
		return filepath.Join(customDir, "bambu_cloud.json")
	}
	dir, err := os.UserConfigDir()
	if err != nil || dir == "" {
		dir = exeDir()
	}
	return filepath.Join(dir, "ArkEPass", "bambu_cloud.json")
}

func SaveBambuSession(sess *BambuSession) error {
	if sess == nil {
		return nil
	}
	p := bambuSessionPath()
	if err := os.MkdirAll(filepath.Dir(p), 0700); err != nil {
		return err
	}
	raw, err := json.MarshalIndent(sess, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(p, raw, 0600)
}

func LoadBambuSession() (*BambuSession, error) {
	raw, err := os.ReadFile(bambuSessionPath())
	if err != nil {
		return nil, err
	}
	var sess BambuSession
	if err := json.Unmarshal(raw, &sess); err != nil {
		return nil, err
	}
	if sess.Token == "" || sess.UID == "" {
		return nil, errors.New("saved session incomplete")
	}
	return &sess, nil
}

func ClearBambuSession() {
	_ = os.Remove(bambuSessionPath())
}
