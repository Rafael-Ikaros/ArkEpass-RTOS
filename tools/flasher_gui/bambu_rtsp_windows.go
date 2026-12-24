//go:build windows

package main

import (
	"bufio"
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/md5"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Transparent Bambu X2D / H2D / X1C RTSPS (:322 H.264) -> Bambu (:6000 JPEG) Bridge.
//
// When bambu_panel.epapp connects via our Reverse Tunnel to `<printer_ip>:6000`,
// if `<printer_ip>:322` is open (X2D/H2D/X1C), we terminate the local `:6000` TLS
// session with an ephemeral self-signed certificate, read the 80-byte Bambu auth
// packet (extracting access_code), connect to `rtsps://bblp:<access_code>@<ip>:322/streaming/live/1`,
// decode H.264 via Windows Media Foundation, and stream 640x360 JPEGs back in standard
// Bambu :6000 framing — ZERO device firmware rebuild and ZERO extra device RAM!

var (
	bridgeCertOnce sync.Once
	bridgeTLSCert  tls.Certificate
	bridgeCertErr  error
)

func getBridgeTLSCert() (tls.Certificate, error) {
	bridgeCertOnce.Do(func() {
		key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		if err != nil {
			bridgeCertErr = err
			return
		}
		tmpl := &x509.Certificate{
			SerialNumber: big.NewInt(1),
			Subject:      pkix.Name{CommonName: "ArkEPass-Bambu-Bridge"},
			NotBefore:    time.Now().Add(-time.Hour),
			NotAfter:     time.Now().Add(365 * 24 * time.Hour),
			KeyUsage:     x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
			ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		}
		der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &key.PublicKey, key)
		if err != nil {
			bridgeCertErr = err
			return
		}
		bridgeTLSCert = tls.Certificate{
			Certificate: [][]byte{der},
			PrivateKey:  key,
		}
	})
	return bridgeTLSCert, bridgeCertErr
}

// isRTSPSPrinter checks quickly if the printer exposes Bambu RTSPS on TCP :322 (X1/X2D/H2D).
// Results are cached briefly to avoid rapid double-dials to LIVE555 right before TLS connect.
var (
	rtspProbeMu    sync.Mutex
	rtspProbeCache = map[string]struct {
		ok bool
		at time.Time
	}{}
)

func isRTSPSPrinter(host string) bool {
	rtspProbeMu.Lock()
	if e, ok := rtspProbeCache[host]; ok && time.Since(e.at) < 60*time.Second {
		rtspProbeMu.Unlock()
		return e.ok
	}
	rtspProbeMu.Unlock()

	c, err := dialDirectLAN("tcp", net.JoinHostPort(host, "322"), 1200*time.Millisecond)
	ok := err == nil
	if ok {
		_ = c.Close()
	}
	rtspProbeMu.Lock()
	rtspProbeCache[host] = struct {
		ok bool
		at time.Time
	}{ok: ok, at: time.Now()}
	rtspProbeMu.Unlock()
	return ok
}

func bridgeLog(onLog func(string), msg string) {
	line := time.Now().Format("15:04:05.000") + " " + msg
	if onLog != nil {
		onLog(msg)
	}
	if f, err := os.OpenFile(filepath.Join(os.TempDir(), "arkepass_bambu_bridge.log"),
		os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0644); err == nil {
		_, _ = f.WriteString(line + "\n")
		_ = f.Close()
	}
}

type bufferedConn struct {
	net.Conn
	r io.Reader
}

func (c *bufferedConn) Read(p []byte) (int, error) { return c.r.Read(p) }

// tryServeBambu6000Bridge intercepts `CONNECT <printer_ip>:6000` for RTSPS-only models (X2D/H2D/X1C).
// Returns true if handled as RTSPS bridge, false to fall through to direct TCP passthrough (A1/P1).
func tryServeBambu6000Bridge(devConn net.Conn, br *bufio.Reader, target string, stopCh chan struct{}, onLog func(string)) bool {
	host, port, err := net.SplitHostPort(target)
	if err != nil || port != "6000" {
		return false
	}
	if !isRTSPSPrinter(host) {
		return false
	}

	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] 检测到 %s 开放 RTSPS :322（X2D/H2D/X1C），自动启用 H.264→JPEG 桥接", host))

	_, _ = devConn.Write([]byte("HTTP/1.1 200 Connection Established\r\n\r\n"))

	cert, err := getBridgeTLSCert()
	if err != nil {
		bridgeLog(onLog, "[拓竹相机桥] 生成临时证书失败: "+err.Error())
		return true
	}
	wrapped := &bufferedConn{Conn: devConn, r: br}
	tlsDev := tls.Server(wrapped, &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	})
	_ = tlsDev.SetDeadline(time.Now().Add(10 * time.Second))
	if err := tlsDev.Handshake(); err != nil {
		bridgeLog(onLog, "[拓竹相机桥] 与设备 TLS 握手失败: "+err.Error())
		return true
	}

	// Read 80-byte Bambu :6000 auth packet to extract access_code (bytes 48..79)
	authPkt := make([]byte, 80)
	if _, err := io.ReadFull(tlsDev, authPkt); err != nil {
		bridgeLog(onLog, "[拓竹相机桥] 读取设备 80B 认证包失败: "+err.Error())
		return true
	}
	_ = tlsDev.SetDeadline(time.Time{})

	accessCode := strings.TrimRight(string(authPkt[48:80]), "\x00")
	if accessCode == "" {
		bridgeLog(onLog, "[拓竹相机桥] 认证包缺少 access_code")
		return true
	}
	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] 已收到设备认证包 (code_len=%d)，正在连接 rtsps://%s:322/streaming/live/1", len(accessCode), host))

	if err := streamRTSPSToBambu6000(tlsDev, host, accessCode, stopCh, onLog); err != nil {
		bridgeLog(onLog, "[拓竹相机桥] 结束: "+err.Error())
	}
	return true
}

// ---------- Pure-Go RTSPS (:322) Client with Digest + Basic Auth & RFC 6184 H.264 Depacketizer ----------

type rtspAuthState struct {
	user  string
	pass  string
	realm string
	nonce string
	isDig bool
}

func md5Hex(s string) string {
	h := md5.Sum([]byte(s))
	return hex.EncodeToString(h[:])
}

func (a *rtspAuthState) header(method, uri string) string {
	if a.isDig && a.realm != "" && a.nonce != "" {
		ha1 := md5Hex(a.user + ":" + a.realm + ":" + a.pass)
		ha2 := md5Hex(method + ":" + uri)
		resp := md5Hex(ha1 + ":" + a.nonce + ":" + ha2)
		return fmt.Sprintf("Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"\r\n",
			a.user, a.realm, a.nonce, uri, resp)
	}
	b64 := base64.StdEncoding.EncodeToString([]byte(a.user + ":" + a.pass))
	return "Authorization: Basic " + b64 + "\r\n"
}

var (
	reRealm = regexp.MustCompile(`realm="([^"]+)"`)
	reNonce = regexp.MustCompile(`nonce="([^"]+)"`)
)

func (a *rtspAuthState) parseChallenge(hdr string) bool {
	rm := reRealm.FindStringSubmatch(hdr)
	nm := reNonce.FindStringSubmatch(hdr)
	if len(rm) == 2 && len(nm) == 2 {
		a.realm = rm[1]
		a.nonce = nm[1]
		a.isDig = true
		return true
	}
	return false
}

func rtspRoundtrip(conn net.Conn, br *bufio.Reader, method, uri string, cseq int, auth *rtspAuthState, extra string) (status int, hdr, body string, err error) {
	req := fmt.Sprintf("%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: BambuPanel/1.1\r\n%s%s\r\n",
		method, uri, cseq, auth.header(method, uri), extra)
	_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if _, err = conn.Write([]byte(req)); err != nil {
		return 0, "", "", err
	}
	_ = conn.SetReadDeadline(time.Now().Add(6 * time.Second))

	// Skip any interleaved '$' RTP/RTCP packets or stray blank lines that arrive
	// before the RTSP/1.0 response status line (common on LIVE555 after SETUP/PLAY).
	for skipped := 0; skipped < 64; skipped++ {
		pb, perr := br.Peek(1)
		if perr != nil {
			return 0, "", "", perr
		}
		if pb[0] == '$' {
			var ihdr [4]byte
			if _, rerr := io.ReadFull(br, ihdr[:]); rerr != nil {
				return 0, "", "", rerr
			}
			plen := int(binary.BigEndian.Uint16(ihdr[2:4]))
			if plen > 0 {
				if _, rerr := io.CopyN(io.Discard, br, int64(plen)); rerr != nil {
					return 0, "", "", rerr
				}
			}
			continue
		}
		if pb[0] == '\r' || pb[0] == '\n' {
			_, _ = br.ReadByte()
			continue
		}
		break
	}

	var hbuf strings.Builder
	clen := 0
	for {
		line, rerr := br.ReadString('\n')
		if rerr != nil {
			return 0, "", "", rerr
		}
		hbuf.WriteString(line)
		tr := strings.TrimSpace(line)
		if tr == "" {
			if status == 0 && hbuf.Len() < 32 {
				continue
			}
			break
		}
		if status == 0 && strings.HasPrefix(tr, "RTSP/") {
			parts := strings.Fields(tr)
			if len(parts) >= 2 {
				status, _ = strconv.Atoi(parts[1])
			}
		} else if strings.HasPrefix(strings.ToLower(tr), "content-length:") {
			clen, _ = strconv.Atoi(strings.TrimSpace(tr[len("content-length:"):]))
		}
	}
	if clen > 0 && clen < 256*1024 {
		b := make([]byte, clen)
		if _, err = io.ReadFull(br, b); err != nil {
			return status, hbuf.String(), "", err
		}
		body = string(b)
	}
	return status, hbuf.String(), body, nil
}

// ParseSDPH264 extracts the H.264 video track control URL and SPS/PPS NALUs from an RTSP SDP.
func ParseSDPH264(sdp, baseURL string) (trackURL string, spsPps [][]byte) {
	inVideo := false
	control := ""
	for _, raw := range strings.Split(sdp, "\n") {
		ln := strings.TrimSpace(raw)
		if strings.HasPrefix(ln, "m=") {
			inVideo = strings.HasPrefix(ln, "m=video")
			continue
		}
		if !inVideo {
			continue
		}
		if strings.HasPrefix(ln, "a=control:") {
			control = strings.TrimSpace(ln[len("a=control:"):])
		} else if strings.Contains(ln, "sprop-parameter-sets=") {
			idx := strings.Index(ln, "sprop-parameter-sets=")
			val := ln[idx+len("sprop-parameter-sets="):]
			if sc := strings.IndexByte(val, ';'); sc >= 0 {
				val = val[:sc]
			}
			for _, part := range strings.Split(val, ",") {
				if dec, err := base64.StdEncoding.DecodeString(strings.TrimSpace(part)); err == nil && len(dec) > 0 {
					spsPps = append(spsPps, dec)
				}
			}
		}
	}
	if control == "" || control == "*" {
		trackURL = baseURL
	} else if strings.Contains(control, "://") {
		trackURL = control
	} else {
		trackURL = strings.TrimRight(baseURL, "/") + "/" + strings.TrimLeft(control, "/")
	}
	return trackURL, spsPps
}

type rtpH264Depack struct {
	fuBuf    []byte
	fuActive bool
	auBuf    bytes.Buffer
	lastTS   uint32
	hasTS    bool
}

func (d *rtpH264Depack) pushRTP(pkt []byte) (readyAU []byte) {
	if len(pkt) < 12 || (pkt[0]>>6) != 2 {
		return nil
	}
	csrc := int(pkt[0] & 0x0F)
	off := 12 + csrc*4
	if len(pkt) < off {
		return nil
	}
	if (pkt[0] & 0x10) != 0 {
		if len(pkt) < off+4 {
			return nil
		}
		extWords := int(binary.BigEndian.Uint16(pkt[off+2 : off+4]))
		off += 4 + extWords*4
	}
	if off >= len(pkt) {
		return nil
	}
	marker := (pkt[1] & 0x80) != 0
	ts := binary.BigEndian.Uint32(pkt[4:8])

	if d.hasTS && ts != d.lastTS && d.auBuf.Len() > 0 {
		readyAU = append([]byte(nil), d.auBuf.Bytes()...)
		d.auBuf.Reset()
	}
	d.lastTS = ts
	d.hasTS = true

	end := len(pkt)
	if (pkt[0] & 0x20) != 0 && end > off {
		pad := int(pkt[end-1])
		if pad > 0 && end-pad >= off {
			end -= pad
		}
	}
	p := pkt[off:end]
	if len(p) == 0 {
		return readyAU
	}
	nalType := p[0] & 0x1F
	appendNAL := func(nal []byte) {
		if len(nal) == 0 {
			return
		}
		d.auBuf.Write([]byte{0, 0, 0, 1})
		d.auBuf.Write(nal)
	}

	switch {
	case nalType >= 1 && nalType <= 23:
		appendNAL(p)
	case nalType == 24: // STAP-A
		i := 1
		for i+2 <= len(p) {
			nlen := int(binary.BigEndian.Uint16(p[i : i+2]))
			i += 2
			if nlen <= 0 || i+nlen > len(p) {
				break
			}
			appendNAL(p[i : i+nlen])
			i += nlen
		}
	case nalType == 28: // FU-A
		if len(p) >= 2 {
			fu := p[1]
			start := (fu & 0x80) != 0
			end := (fu & 0x40) != 0
			origType := fu & 0x1F
			if start {
				d.fuBuf = append(d.fuBuf[:0], (p[0]&0xE0)|origType)
				d.fuActive = true
			}
			if d.fuActive {
				d.fuBuf = append(d.fuBuf, p[2:]...)
				if end {
					appendNAL(d.fuBuf)
					d.fuBuf = d.fuBuf[:0]
					d.fuActive = false
				}
			}
		}
	}

	if marker && d.auBuf.Len() > 0 && readyAU == nil {
		readyAU = append([]byte(nil), d.auBuf.Bytes()...)
		d.auBuf.Reset()
	}
	return readyAU
}

type rtspActiveSession struct {
	cancelOnce sync.Once
	cancelCh   chan struct{}
	doneCh     chan struct{}
}

func (s *rtspActiveSession) cancel() {
	s.cancelOnce.Do(func() { close(s.cancelCh) })
}

var (
	rtspSessMu    sync.Mutex
	rtspActiveMap = map[string]*rtspActiveSession{}
)

func acquireRTSPSSession(host string, onLog func(string)) *rtspActiveSession {
	cur := &rtspActiveSession{
		cancelCh: make(chan struct{}),
		doneCh:   make(chan struct{}),
	}
	rtspSessMu.Lock()
	prev := rtspActiveMap[host]
	rtspActiveMap[host] = cur
	rtspSessMu.Unlock()

	if prev != nil {
		bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] 正在回收旧的 %s RTSPS 会话（避免 LIVE555 并发冲突）...", host))
		prev.cancel()
		select {
		case <-prev.doneCh:
		case <-time.After(1800 * time.Millisecond):
		}
	}
	return cur
}

func releaseRTSPSSession(host string, cur *rtspActiveSession) {
	rtspSessMu.Lock()
	if rtspActiveMap[host] == cur {
		delete(rtspActiveMap, host)
	}
	rtspSessMu.Unlock()
	close(cur.doneCh)
}

func streamRTSPSToBambu6000(devConn net.Conn, host, accessCode string, stopCh chan struct{}, onLog func(string)) error {
	sess := acquireRTSPSSession(host, onLog)
	defer releaseRTSPSSession(host, sess)

	rawConn, err := dialDirectLAN("tcp", net.JoinHostPort(host, "322"), 5*time.Second)
	if err != nil {
		return fmt.Errorf("RTSPS TCP 直连失败: %w", err)
	}
	rtspConn := tls.Client(rawConn, &tls.Config{
		InsecureSkipVerify: true,
	})
	_ = rtspConn.SetDeadline(time.Now().Add(5 * time.Second))
	if err := rtspConn.Handshake(); err != nil {
		_ = rtspConn.Close()
		return fmt.Errorf("RTSPS TLS 握手失败: %w", err)
	}
	_ = rtspConn.SetDeadline(time.Time{})

	// Watch device disconnect (device sends nothing after 80B auth until close/abort)
	doneCh := make(chan struct{})
	defer close(doneCh)
	go func() {
		var b [1]byte
		_, _ = devConn.Read(b[:])
		sess.cancel()
	}()
	// Unblock rtspConn reads promptly without hard-closing first so TEARDOWN can flush on the wire
	go func() {
		select {
		case <-stopCh:
			sess.cancel()
		case <-sess.cancelCh:
		case <-doneCh:
			return
		}
		_ = rtspConn.SetReadDeadline(time.Now())
		select {
		case <-doneCh:
		case <-time.After(1200 * time.Millisecond):
			_ = rtspConn.Close()
		}
	}()

	br := bufio.NewReaderSize(rtspConn, 64*1024)
	baseURL := fmt.Sprintf("rtsps://%s:322/streaming/live/1", host)
	contentBase := baseURL
	auth := &rtspAuthState{user: "bblp", pass: accessCode}
	cseq := 1
	session := ""

	defer func() {
		if session != "" {
			td := fmt.Sprintf("TEARDOWN %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: BambuPanel/1.1\r\n%sSession: %s\r\n\r\n",
				contentBase, cseq, auth.header("TEARDOWN", contentBase), session)
			_ = rtspConn.SetWriteDeadline(time.Now().Add(800 * time.Millisecond))
			_, _ = rtspConn.Write([]byte(td))
			bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] 已发送 RTSP TEARDOWN (%s, Session=%s)", host, session))
		}
		_ = rtspConn.Close()
	}()

	doAuthReq := func(method, uri, extra string) (int, string, string, error) {
		st, hdr, body, err := rtspRoundtrip(rtspConn, br, method, uri, cseq, auth, extra)
		cseq++
		if err == nil && st == 401 && auth.parseChallenge(hdr) {
			st, hdr, body, err = rtspRoundtrip(rtspConn, br, method, uri, cseq, auth, extra)
			cseq++
		}
		return st, hdr, body, err
	}

	st, _, _, err := doAuthReq("OPTIONS", baseURL, "")
	if err != nil {
		return fmt.Errorf("RTSP OPTIONS 失败: %w", err)
	}
	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] RTSP OPTIONS -> %d", st))

	st, hdr, sdp, err := doAuthReq("DESCRIBE", baseURL, "Accept: application/sdp\r\n")
	if err != nil {
		return fmt.Errorf("RTSP DESCRIBE 失败: %w", err)
	}
	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] RTSP DESCRIBE -> %d (sdp=%d B)", st, len(sdp)))
	if st != 200 {
		return fmt.Errorf("RTSP DESCRIBE 被拒绝 (RTSP %d) — 请核对打印机屏幕上的 8 位访问码并确认已开启「局域网实时画面」", st)
	}

	contentBase = baseURL
	for _, ln := range strings.Split(hdr, "\n") {
		tr := strings.TrimSpace(ln)
		if strings.HasPrefix(strings.ToLower(tr), "content-base:") {
			if v := strings.TrimSpace(tr[len("content-base:"):]); v != "" {
				contentBase = v
			}
		}
	}

	trackURL, spsPps := ParseSDPH264(sdp, contentBase)
	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] SDP track=%s spsPps=%d", trackURL, len(spsPps)))
	st, hdr, _, err = doAuthReq("SETUP", trackURL, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n")
	if err != nil || st != 200 {
		return fmt.Errorf("RTSP SETUP 失败 (status=%d, err=%v)", st, err)
	}
	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] RTSP SETUP -> %d", st))

	session = ""
	for _, ln := range strings.Split(hdr, "\n") {
		tr := strings.TrimSpace(ln)
		if strings.HasPrefix(strings.ToLower(tr), "session:") {
			val := strings.TrimSpace(tr[len("session:"):])
			if sc := strings.IndexByte(val, ';'); sc >= 0 {
				val = val[:sc]
			}
			session = strings.TrimSpace(val)
		}
	}
	sessHdr := ""
	if session != "" {
		sessHdr = "Session: " + session + "\r\n"
	}

	st, hdrPlay, _, err := doAuthReq("PLAY", contentBase, sessHdr+"Range: npt=0.000-\r\n")
	if err != nil || st != 200 {
		preview := strings.ReplaceAll(strings.TrimSpace(hdrPlay), "\r\n", " | ")
		if len(preview) > 160 {
			preview = preview[:160]
		}
		return fmt.Errorf("RTSP PLAY 失败 (status=%d, err=%v, hdr=%q)", st, err, preview)
	}

	dec, err := NewMFH264Decoder()
	if err != nil {
		return fmt.Errorf("初始化 MF H.264 解码器失败: %w", err)
	}
	defer dec.Close()

	bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] RTSPS :322 PLAY 200 (%s)，开始解码并推送 JPEG 到通行证", host))

	// Prime decoder with SDP SPS/PPS if provided
	if len(spsPps) > 0 {
		var initAU bytes.Buffer
		for _, nal := range spsPps {
			initAU.Write([]byte{0, 0, 0, 1})
			initAU.Write(nal)
		}
		_, _, _, _, _ = dec.DecodeAU(initAU.Bytes())
	}

	var depack rtpH264Depack
	lastSent := time.Time{}
	lastKeepalive := time.Now()
	var frameCnt, decErrCnt int
	var hdr16 [16]byte
	const minFrameInterval = 180 * time.Millisecond // ~5.5 FPS smooth & light on F1C200s CPU/USB

	for {
		// Periodic RTSP OPTIONS keepalive so LIVE555 doesn't expire the session after ~65s
		if session != "" && time.Since(lastKeepalive) >= 25*time.Second {
			ka := fmt.Sprintf("OPTIONS %s RTSP/1.0\r\nCSeq: %d\r\n%s%s\r\n",
				contentBase, cseq, auth.header("OPTIONS", contentBase), sessHdr)
			cseq++
			_ = rtspConn.SetWriteDeadline(time.Now().Add(3 * time.Second))
			_, _ = rtspConn.Write([]byte(ka))
			lastKeepalive = time.Now()
		}

		_ = rtspConn.SetReadDeadline(time.Now().Add(8 * time.Second))
		b, err := br.ReadByte()
		if err != nil {
			return err
		}
		if b != '$' {
			// Skip any interleaved RTSP control line (e.g. response to keepalive OPTIONS)
			_, _ = br.ReadString('\n')
			continue
		}
		ch, err := br.ReadByte()
		if err != nil {
			return err
		}
		var lenBuf [2]byte
		if _, err := io.ReadFull(br, lenBuf[:]); err != nil {
			return err
		}
		plen := int(binary.BigEndian.Uint16(lenBuf[:]))
		if plen <= 0 || plen > 65535 {
			continue
		}
		pkt := make([]byte, plen)
		if _, err := io.ReadFull(br, pkt); err != nil {
			return err
		}
		if ch != 0 {
			continue // Ignore RTCP on channel 1
		}

		au := depack.pushRTP(pkt)
		if len(au) == 0 {
			continue
		}
		nv12, w, h, stride, derr := dec.DecodeAU(au)
		if derr != nil {
			decErrCnt++
			if decErrCnt <= 3 {
				bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] H.264 解码警告 #%d: %v (au=%d B)", decErrCnt, derr, len(au)))
			}
			continue
		}
		if len(nv12) == 0 {
			continue
		}
		if time.Since(lastSent) < minFrameInterval {
			continue
		}
		jpg, jerr := NV12ToResizedJPEG(nv12, w, h, stride, 640, 360, 74)
		if jerr != nil {
			bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] JPEG 编码失败: %v", jerr))
			continue
		}
		if len(jpg) == 0 || len(jpg) > 240*1024 {
			continue
		}

		// Emit standard Bambu :6000 [16-byte LE length header + JPEG] frame
		binary.LittleEndian.PutUint32(hdr16[0:4], uint32(len(jpg)))
		_ = devConn.SetWriteDeadline(time.Now().Add(5 * time.Second))
		if _, err := devConn.Write(hdr16[:]); err != nil {
			return errors.New("设备已断开相机通道")
		}
		if _, err := devConn.Write(jpg); err != nil {
			return errors.New("设备已断开相机通道")
		}
		lastSent = time.Now()
		frameCnt++
		if frameCnt == 1 {
			bridgeLog(onLog, fmt.Sprintf("[拓竹相机桥] 首帧解码成功 (%dx%d → JPEG %d B) 并已推至副屏！", w, h, len(jpg)))
		}
	}
}

// ---------- Standalone LAN :6000 Camera Bridge (USB-Independent Wi-Fi Direct) ----------

type BambuBridgeConfig struct {
	Enabled    bool   `json:"enabled"`
	ListenPort int    `json:"listen_port"`
	PrinterIP  string `json:"printer_ip"`
}

type BambuBridgeSnapshot struct {
	Running     bool   `json:"running"`
	ListenPort  int    `json:"listen_port"`
	ListenAddr  string `json:"listen_addr"`
	PrinterIP   string `json:"printer_ip"`
	HostIP      string `json:"host_ip"`
	Status      string `json:"status"`
	ActiveConns int    `json:"active_conns"`
	LastClient  string `json:"last_client"`
	LastErr     string `json:"last_err"`
}

type BambuLANBridge struct {
	mu          sync.Mutex
	running     bool
	autoStart   bool
	listenPort  int
	listenAddr  string
	printerIP   string
	status      string
	activeConns int
	lastClient  string
	lastErr     string
	ln          net.Listener
	stopCh      chan struct{}
	// Optional hook used by unit tests to intercept authenticated sessions without a real printer.
	testHandler func(devConn net.Conn, printerIP, accessCode string) error
}

func bambuBridgeConfigPath() string {
	dir, err := os.UserConfigDir()
	if err != nil || dir == "" {
		dir = exeDir()
	}
	return filepath.Join(dir, "ArkEPass", "bambu_bridge.json")
}

func loadBambuBridgeConfig() BambuBridgeConfig {
	cfg := BambuBridgeConfig{ListenPort: 6000}
	raw, err := os.ReadFile(bambuBridgeConfigPath())
	if err != nil {
		return cfg
	}
	_ = json.Unmarshal(raw, &cfg)
	if cfg.ListenPort <= 0 || cfg.ListenPort > 65535 {
		cfg.ListenPort = 6000
	}
	cfg.PrinterIP = strings.TrimSpace(cfg.PrinterIP)
	return cfg
}

func saveBambuBridgeConfig(cfg BambuBridgeConfig) {
	if cfg.ListenPort <= 0 || cfg.ListenPort > 65535 {
		cfg.ListenPort = 6000
	}
	p := bambuBridgeConfigPath()
	_ = os.MkdirAll(filepath.Dir(p), 0700)
	if raw, err := json.MarshalIndent(cfg, "", "  "); err == nil {
		_ = os.WriteFile(p, raw, 0600)
	}
}

func NewBambuLANBridge() *BambuLANBridge {
	cfg := loadBambuBridgeConfig()
	return &BambuLANBridge{
		autoStart:  cfg.Enabled && cfg.PrinterIP != "",
		listenPort: cfg.ListenPort,
		printerIP:  cfg.PrinterIP,
		status:     "未启动（开启后通行证脱离 USB 走板载 Wi-Fi 也可看 X2D 画面）",
	}
}

func (b *BambuLANBridge) AutoStartConfig() (bool, string, int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.autoStart, b.printerIP, b.listenPort
}

func (b *BambuLANBridge) SetDefaultPrinterIP(ip string) {
	ip = strings.TrimSpace(ip)
	if ip == "" {
		return
	}
	b.mu.Lock()
	if b.printerIP == "" {
		b.printerIP = ip
	}
	b.mu.Unlock()
}

// detectHostLANIP picks the PC's physical LAN IPv4 reachable by the Wi-Fi device.
func detectHostLANIP(preferPeerIP string) string {
	preferPeerIP = strings.TrimSpace(preferPeerIP)
	if preferPeerIP != "" && !strings.HasPrefix(preferPeerIP, "192.168.7.") {
		if ip := net.ParseIP(preferPeerIP); ip != nil {
			if local := findLocalLANIP(ip); local != nil {
				return local.String()
			}
		}
	}
	ifaces, err := net.Interfaces()
	if err != nil {
		return ""
	}
	var fallback string
	for _, iface := range ifaces {
		if (iface.Flags&net.FlagUp) == 0 || (iface.Flags&net.FlagLoopback) != 0 {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			ipNet, ok := a.(*net.IPNet)
			if !ok {
				continue
			}
			v4 := ipNet.IP.To4()
			if v4 == nil || !isPrivateLANIPv4(v4) {
				continue
			}
			// Skip proxy TUN (198.18.0.0/15), link-local (169.254.x.x), and USB RNDIS (192.168.7.x)
			if v4[0] == 198 && (v4[1] == 18 || v4[1] == 19) {
				continue
			}
			if v4[0] == 169 && v4[1] == 254 {
				continue
			}
			if v4[0] == 192 && v4[1] == 168 && v4[2] == 7 {
				continue
			}
			if v4[0] == 192 && v4[1] == 168 {
				return v4.String()
			}
			if fallback == "" {
				fallback = v4.String()
			}
		}
	}
	return fallback
}

func (b *BambuLANBridge) Start(printerIP string, listenPort int, persist bool, onLog func(string)) error {
	if listenPort <= 0 || listenPort > 65535 {
		listenPort = 6000
	}
	return b.StartOnAddr(fmt.Sprintf("0.0.0.0:%d", listenPort), printerIP, persist, onLog)
}

func (b *BambuLANBridge) StartOnAddr(bindAddr, printerIP string, persist bool, onLog func(string)) error {
	printerIP = strings.TrimSpace(printerIP)
	if printerIP == "" {
		return errors.New("请先填写目标打印机局域网 IP（例如 192.168.1.20）")
	}

	b.Stop(false, nil)

	if _, err := getBridgeTLSCert(); err != nil {
		return fmt.Errorf("生成桥接 TLS 证书失败: %w", err)
	}

	ln, err := net.Listen("tcp", bindAddr)
	if err != nil {
		b.mu.Lock()
		b.lastErr = err.Error()
		b.status = "监听失败: " + err.Error()
		b.mu.Unlock()
		return err
	}

	actualPort := 6000
	if ta, ok := ln.Addr().(*net.TCPAddr); ok && ta.Port > 0 {
		actualPort = ta.Port
	}
	stopCh := make(chan struct{})

	b.mu.Lock()
	b.running = true
	b.listenPort = actualPort
	b.listenAddr = ln.Addr().String()
	b.printerIP = printerIP
	b.lastErr = ""
	b.activeConns = 0
	b.status = fmt.Sprintf("监听 :%d → 等待副屏 Wi-Fi 连接（目标 %s:322）", actualPort, printerIP)
	b.ln = ln
	b.stopCh = stopCh
	b.mu.Unlock()

	if persist {
		saveBambuBridgeConfig(BambuBridgeConfig{
			Enabled:    true,
			ListenPort: actualPort,
			PrinterIP:  printerIP,
		})
	}

	hostIP := detectHostLANIP(printerIP)
	hint := fmt.Sprintf("camera_host=%s", hostIP)
	if actualPort != 6000 {
		hint = fmt.Sprintf("camera_host=%s:%d", hostIP, actualPort)
	}
	bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 已监听 %s → 目标打印机 %s（bambulab.txt 可填 %s；若副屏连不上请放行 Windows 防火墙 TCP %d 入站）",
		ln.Addr().String(), printerIP, hint, actualPort))

	go b.acceptLoop(ln, stopCh, onLog)
	return nil
}

func (b *BambuLANBridge) Stop(persist bool, onLog func(string)) {
	b.mu.Lock()
	ln := b.ln
	stopCh := b.stopCh
	wasRunning := b.running
	port := b.listenPort
	printerIP := b.printerIP
	b.running = false
	b.ln = nil
	b.stopCh = nil
	b.activeConns = 0
	b.status = "已停止"
	b.mu.Unlock()

	if stopCh != nil {
		close(stopCh)
	}
	if ln != nil {
		_ = ln.Close()
	}
	if persist {
		saveBambuBridgeConfig(BambuBridgeConfig{
			Enabled:    false,
			ListenPort: port,
			PrinterIP:  printerIP,
		})
	}
	if wasRunning && onLog != nil {
		bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 已停止监听 :%d", port))
	}
}

func (b *BambuLANBridge) Snapshot(deviceIP string) BambuBridgeSnapshot {
	b.mu.Lock()
	snap := BambuBridgeSnapshot{
		Running:     b.running,
		ListenPort:  b.listenPort,
		ListenAddr:  b.listenAddr,
		PrinterIP:   b.printerIP,
		Status:      b.status,
		ActiveConns: b.activeConns,
		LastClient:  b.lastClient,
		LastErr:     b.lastErr,
	}
	b.mu.Unlock()
	if snap.ListenPort <= 0 {
		snap.ListenPort = 6000
	}
	peer := deviceIP
	if peer == "" || strings.HasPrefix(peer, "192.168.7.") {
		peer = snap.PrinterIP
	}
	snap.HostIP = detectHostLANIP(peer)
	return snap
}

func (b *BambuLANBridge) acceptLoop(ln net.Listener, stopCh chan struct{}, onLog func(string)) {
	for {
		conn, err := ln.Accept()
		if err != nil {
			select {
			case <-stopCh:
				return
			default:
			}
			time.Sleep(100 * time.Millisecond)
			continue
		}
		go b.serveLANClient(conn, stopCh, onLog)
	}
}

func (b *BambuLANBridge) serveLANClient(rawConn net.Conn, stopCh chan struct{}, onLog func(string)) {
	defer rawConn.Close()
	if tc, ok := rawConn.(*net.TCPConn); ok {
		_ = tc.SetNoDelay(true)
	}
	remote := rawConn.RemoteAddr().String()
	if h, _, err := net.SplitHostPort(remote); err == nil {
		remote = h
	}

	cert, err := getBridgeTLSCert()
	if err != nil {
		bridgeLog(onLog, "[拓竹局域网桥] 获取证书失败: "+err.Error())
		return
	}
	tlsDev := tls.Server(rawConn, &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	})
	_ = tlsDev.SetDeadline(time.Now().Add(10 * time.Second))
	if err := tlsDev.Handshake(); err != nil {
		bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 来自 %s 的 TLS 握手失败: %v", remote, err))
		return
	}

	authPkt := make([]byte, 80)
	if _, err := io.ReadFull(tlsDev, authPkt); err != nil {
		bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 读取 %s 80B 认证包失败: %v", remote, err))
		return
	}
	_ = tlsDev.SetDeadline(time.Time{})

	accessCode := strings.TrimRight(string(authPkt[48:80]), "\x00")
	if accessCode == "" {
		bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] %s 认证包缺少 access_code", remote))
		return
	}

	b.mu.Lock()
	printerIP := b.printerIP
	port := b.listenPort
	handler := b.testHandler
	b.activeConns++
	b.lastClient = remote
	b.status = fmt.Sprintf("推流中：%s ← %s", remote, printerIP)
	b.mu.Unlock()

	defer func() {
		b.mu.Lock()
		if b.activeConns > 0 {
			b.activeConns--
		}
		if b.running && b.activeConns == 0 {
			b.status = fmt.Sprintf("监听 :%d → 等待副屏 Wi-Fi 连接（目标 %s:322）", port, printerIP)
		}
		b.mu.Unlock()
	}()

	if handler != nil {
		_ = handler(tlsDev, printerIP, accessCode)
		return
	}

	bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 副屏 %s 已接入 (code_len=%d) → 桥接目标 %s", remote, len(accessCode), printerIP))

	if isRTSPSPrinter(printerIP) {
		if err := streamRTSPSToBambu6000(tlsDev, printerIP, accessCode, stopCh, onLog); err != nil {
			b.mu.Lock()
			b.lastErr = err.Error()
			b.mu.Unlock()
			bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] %s 会话结束: %v", remote, err))
		}
		return
	}

	// Fallback for A1/P1 models that natively serve JPEG on TLS :6000
	if err := passthroughBambu6000(tlsDev, printerIP, authPkt, stopCh); err != nil {
		bridgeLog(onLog, fmt.Sprintf("[拓竹局域网桥] 直通 %s:6000 结束: %v", printerIP, err))
	}
}

func passthroughBambu6000(devConn net.Conn, printerIP string, authPkt []byte, stopCh chan struct{}) error {
	rawUp, err := dialDirectLAN("tcp", net.JoinHostPort(printerIP, "6000"), 5*time.Second)
	if err != nil {
		return err
	}
	up := tls.Client(rawUp, &tls.Config{InsecureSkipVerify: true})
	_ = up.SetDeadline(time.Now().Add(6 * time.Second))
	if err := up.Handshake(); err != nil {
		_ = up.Close()
		return err
	}
	if _, err := up.Write(authPkt); err != nil {
		_ = up.Close()
		return err
	}
	_ = up.SetDeadline(time.Time{})

	done := make(chan struct{})
	defer close(done)
	go func() {
		select {
		case <-stopCh:
			_ = up.Close()
			_ = devConn.Close()
		case <-done:
		}
	}()
	defer up.Close()
	_, err = io.Copy(devConn, up)
	return err
}
