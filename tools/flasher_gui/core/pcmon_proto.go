package core

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// Constants mirroring port/epass_apps/pcmon_proto.h and cast_proto.h
const (
	DefaultDeviceIP = "192.168.7.1"
	CastTCPPort     = 9000
	PCMonUDPPort    = 9001
	TunnelTCPPort   = 9002

	PCMonPktSize      = 128
	PCMonProtoVer     = 1
	PCMonFlagCPUTemp  = 1 << 0
	PCMonFlagGPU      = 1 << 1
	PCMonFlagGPUTemp  = 1 << 2
	PCMonFlagVRAM     = 1 << 3
	PCMonFlagGPUPower = 1 << 4

	CastHdrSize        = 16
	CastFmtH264        = 1
	CastFmtRGB565Tile  = 2
	CastFmtPing        = 0xFE
	CastFlagKeyframe   = 1 << 0
	CastFlagLandscape  = 1 << 1
	CastTileCodecRaw   = 0
	CastTileCodecRLE   = 1

	CastCtrlSize         = 8
	CastActToggleOrient  = 1
	CastActNextSource    = 2
	CastActTogglePause   = 3
	CastActExit          = 4
	CastActDecodeAck     = 65
)

type PCMonPacket struct {
	Flags         uint8
	Seq           uint16
	CPUPctX10     uint16
	CPUFreqMHz    uint16
	CPUTempX10    int16
	GPUPctX10     uint16
	GPUTempX10    int16
	GPUPowerX10   uint16
	VRAMUsedMB    uint32
	VRAMTotalMB   uint32
	RAMUsedMB     uint32
	RAMTotalMB    uint32
	NetRxKBps     uint32
	NetTxKBps     uint32
	DiskReadKBps  uint32
	DiskWriteKBps uint32
	UptimeSec     uint32
	HH, MM, SS    uint8
	HostName      string
	GPUName       string
}

func crc16CCITT(data []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, b := range data {
		crc ^= uint16(b) << 8
		for i := 0; i < 8; i++ {
			if crc&0x8000 != 0 {
				crc = (crc << 1) ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func EncodePCMonPacket(p *PCMonPacket) [PCMonPktSize]byte {
	var buf [PCMonPktSize]byte
	copy(buf[0:4], "PCM1")
	buf[4] = PCMonProtoVer
	buf[5] = p.Flags
	binary.LittleEndian.PutUint16(buf[6:8], p.Seq)
	binary.LittleEndian.PutUint16(buf[8:10], p.CPUPctX10)
	binary.LittleEndian.PutUint16(buf[10:12], p.CPUFreqMHz)
	binary.LittleEndian.PutUint16(buf[12:14], uint16(p.CPUTempX10))
	binary.LittleEndian.PutUint16(buf[14:16], p.GPUPctX10)
	binary.LittleEndian.PutUint16(buf[16:18], uint16(p.GPUTempX10))
	binary.LittleEndian.PutUint16(buf[18:20], p.GPUPowerX10)
	binary.LittleEndian.PutUint32(buf[20:24], p.VRAMUsedMB)
	binary.LittleEndian.PutUint32(buf[24:28], p.VRAMTotalMB)
	binary.LittleEndian.PutUint32(buf[28:32], p.RAMUsedMB)
	binary.LittleEndian.PutUint32(buf[32:36], p.RAMTotalMB)
	binary.LittleEndian.PutUint32(buf[36:40], p.NetRxKBps)
	binary.LittleEndian.PutUint32(buf[40:44], p.NetTxKBps)
	binary.LittleEndian.PutUint32(buf[44:48], p.DiskReadKBps)
	binary.LittleEndian.PutUint32(buf[48:52], p.DiskWriteKBps)
	binary.LittleEndian.PutUint32(buf[52:56], p.UptimeSec)
	buf[56] = p.HH
	buf[57] = p.MM
	buf[58] = p.SS

	hn := []byte(p.HostName)
	if len(hn) > 23 {
		hn = hn[:23]
	}
	copy(buf[60:84], hn)

	gn := []byte(p.GPUName)
	if len(gn) > 35 {
		gn = gn[:35]
	}
	copy(buf[84:120], gn)

	crc := crc16CCITT(buf[:124])
	binary.LittleEndian.PutUint16(buf[124:126], crc)
	return buf
}

func EncodeCastHeader(format, flags uint8, width, height, seq uint16, payloadLen uint32) [CastHdrSize]byte {
	var h [CastHdrSize]byte
	copy(h[0:4], "CAST")
	h[4] = format
	h[5] = flags
	binary.LittleEndian.PutUint16(h[6:8], width)
	binary.LittleEndian.PutUint16(h[8:10], height)
	binary.LittleEndian.PutUint16(h[10:12], seq)
	binary.LittleEndian.PutUint32(h[12:16], payloadLen)
	return h
}

// EncodeRLE565 encodes RGB565 pixels using the RLE565 token format defined in cast_proto.h.
func EncodeRLE565(pixels []uint16) []byte {
	n := len(pixels)
	out := make([]byte, 0, n)
	i := 0
	for i < n {
		// Check for repeat run of >= 3 identical pixels
		runLen := 1
		for i+runLen < n && runLen < 128 && pixels[i+runLen] == pixels[i] {
			runLen++
		}
		if runLen >= 3 {
			out = append(out, byte(0x80|(runLen-1)))
			out = append(out, byte(pixels[i]&0xFF), byte(pixels[i]>>8))
			i += runLen
			continue
		}
		// Literal run up to 128 pixels until a repeat run of >= 3 begins
		litStart := i
		for i < n && (i-litStart) < 128 {
			if i+2 < n && pixels[i] == pixels[i+1] && pixels[i] == pixels[i+2] {
				break
			}
			i++
		}
		litLen := i - litStart
		if litLen == 0 {
			litLen = 1
			i++
		}
		out = append(out, byte(litLen-1))
		for k := litStart; k < litStart+litLen; k++ {
			out = append(out, byte(pixels[k]&0xFF), byte(pixels[k]>>8))
		}
	}
	return out
}

func AppendTileRecord(dst []byte, x, y, w, h uint16, pixels []uint16) []byte {
	rle := EncodeRLE565(pixels)
	rawBytes := len(pixels) * 2
	codec := uint8(CastTileCodecRLE)
	data := rle
	if len(rle) >= rawBytes {
		codec = CastTileCodecRaw
		data = make([]byte, rawBytes)
		for i, px := range pixels {
			data[i*2] = byte(px & 0xFF)
			data[i*2+1] = byte(px >> 8)
		}
	}
	var hdr [12]byte
	binary.LittleEndian.PutUint16(hdr[0:2], x)
	binary.LittleEndian.PutUint16(hdr[2:4], y)
	binary.LittleEndian.PutUint16(hdr[4:6], w)
	binary.LittleEndian.PutUint16(hdr[6:8], h)
	hdr[8] = codec
	hdr[9] = 0
	binary.LittleEndian.PutUint16(hdr[10:12], uint16(len(data)))
	dst = append(dst, hdr[:]...)
	dst = append(dst, data...)
	return dst
}

// ---------- Zero-Config, Zero-Firewall REVERSE Outbound TCP Tunnel ----------
// PC dials OUTBOUND to 192.168.7.1:9002 so Windows Defender Firewall NEVER
// blocks inbound connections, NEVER prompts UAC, and NEVER needs ICS!

type BiliTunnel struct {
	mu          sync.Mutex
	running     bool
	stopCh      chan struct{}
	targetAddr  string
	readyConns  atomic.Int32
	activeConns atomic.Int32
	totalConns  atomic.Uint64
	onLog       func(string)
}

func (t *BiliTunnel) IsRunning() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.running
}

func (t *BiliTunnel) TargetAddr() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.targetAddr == "" {
		return fmt.Sprintf("%s:%d", DefaultDeviceIP, TunnelTCPPort)
	}
	return t.targetAddr
}

func (t *BiliTunnel) Stats() (running bool, ready int32, active int32, total uint64) {
	t.mu.Lock()
	running = t.running
	t.mu.Unlock()
	return running, t.readyConns.Load(), t.activeConns.Load(), t.totalConns.Load()
}

func (t *BiliTunnel) Start(deviceAddr string, onLog func(string)) error {
	t.mu.Lock()
	if t.running {
		t.mu.Unlock()
		return nil
	}
	t.running = true
	t.targetAddr = deviceAddr
	t.stopCh = make(chan struct{})
	stopCh := t.stopCh
	t.onLog = onLog
	t.mu.Unlock()

	if onLog != nil {
		onLog("已启动免防火墙反向网络隧道 -> 自动外连通行证 " + deviceAddr + "（免 Windows 防火墙 / 免 ICS）")
	}

	// Keep 4 warm outbound standby sockets dialed to the device so concurrent
	// Bambu MQTT (:8883) + Camera (:6000) + Bilibili channels never starve.
	for w := 0; w < 4; w++ {
		go t.workerLoop(deviceAddr, stopCh)
	}
	return nil
}

func (t *BiliTunnel) Stop() {
	t.mu.Lock()
	if !t.running {
		t.mu.Unlock()
		return
	}
	t.running = false
	close(t.stopCh)
	t.mu.Unlock()
}

// isPrivateLANIPv4 returns true for RFC1918 and link-local IPv4 addresses (excluding 198.18.0.0/15 TUN proxy).
func isPrivateLANIPv4(ip net.IP) bool {
	v4 := ip.To4()
	if v4 == nil {
		return false
	}
	if v4[0] == 10 {
		return true
	}
	if v4[0] == 172 && v4[1] >= 16 && v4[1] <= 31 {
		return true
	}
	if v4[0] == 192 && v4[1] == 168 {
		return true
	}
	if v4[0] == 169 && v4[1] == 254 {
		return true
	}
	return false
}

// findLocalLANIP locates a local non-TUN physical/RNDIS interface IPv4 on the same subnet as targetIP.
func findLocalLANIP(targetIP net.IP) net.IP {
	v4 := targetIP.To4()
	if v4 == nil || !isPrivateLANIPv4(v4) {
		return nil
	}
	ifaces, err := net.Interfaces()
	if err != nil {
		return nil
	}
	var bestIP net.IP
	bestOnes := -1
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
			localV4 := ipNet.IP.To4()
			if localV4 == nil {
				continue
			}
			// Never bind to Clash/Mihomo/v2ray fake-ip TUN adapters (198.18.0.0/15)
			if localV4[0] == 198 && (localV4[1] == 18 || localV4[1] == 19) {
				continue
			}
			if ipNet.Contains(v4) {
				ones, _ := ipNet.Mask.Size()
				if ones > bestOnes {
					bestOnes = ones
					bestIP = append(net.IP(nil), localV4...)
				}
			}
		}
	}
	return bestIP
}

// dialDirectLAN dials addr directly through the matching local LAN NIC when target is a private IPv4,
// preventing Windows proxy TUN default routes (e.g. 198.18.0.1) from hijacking LAN device/printer traffic.
func dialDirectLAN(network, addr string, timeout time.Duration) (net.Conn, error) {
	host, _, err := net.SplitHostPort(addr)
	if err == nil {
		if targetIP := net.ParseIP(host); targetIP != nil {
			if localIP := findLocalLANIP(targetIP); localIP != nil {
				d := &net.Dialer{
					Timeout:   timeout,
					LocalAddr: &net.TCPAddr{IP: localIP},
				}
				if conn, derr := d.Dial(network, addr); derr == nil {
					return conn, nil
				}
			}
		}
	}
	return net.DialTimeout(network, addr, timeout)
}

func (t *BiliTunnel) workerLoop(deviceAddr string, stopCh chan struct{}) {
	for {
		select {
		case <-stopCh:
			return
		default:
		}
		conn, err := dialDirectLAN("tcp", deviceAddr, 1200*time.Millisecond)
		if err != nil {
			select {
			case <-stopCh:
				return
			case <-time.After(900 * time.Millisecond):
			}
			continue
		}
		if tc, ok := conn.(*net.TCPConn); ok {
			_ = tc.SetNoDelay(true)
		}
		t.readyConns.Add(1)
		t.serveReverseConn(conn, stopCh)
	}
}

func (t *BiliTunnel) serveReverseConn(devConn net.Conn, stopCh chan struct{}) {
	defer devConn.Close()
	br := bufio.NewReader(devConn)

	// Wait for CONNECT request from device (poll read deadline so Stop() exits promptly)
	var line string
	for {
		select {
		case <-stopCh:
			t.readyConns.Add(-1)
			return
		default:
		}
		_ = devConn.SetReadDeadline(time.Now().Add(1500 * time.Millisecond))
		l, err := br.ReadString('\n')
		if err != nil {
			if ne, ok := err.(net.Error); ok && ne.Timeout() {
				continue
			}
			t.readyConns.Add(-1)
			return
		}
		line = l
		break
	}
	t.readyConns.Add(-1)

	t.activeConns.Add(1)
	defer t.activeConns.Add(-1)
	t.totalConns.Add(1)

	parts := strings.Fields(line)
	if len(parts) < 2 || strings.ToUpper(parts[0]) != "CONNECT" {
		_, _ = devConn.Write([]byte("HTTP/1.1 405 Method Not Allowed\r\n\r\n"))
		return
	}
	target := parts[1]
	_ = devConn.SetReadDeadline(time.Now().Add(4 * time.Second))
	for {
		hl, err := br.ReadString('\n')
		if err != nil {
			return
		}
		if hl == "\r\n" || hl == "\n" {
			break
		}
	}
	_ = devConn.SetReadDeadline(time.Time{})

	// Transparent X2D / H2D / X1C RTSPS (:322 H.264) -> Bambu (:6000 JPEG) bridge
	if tryServeBambu6000Bridge(devConn, br, target, stopCh, t.onLog) {
		return
	}

	remote, err := dialDirectLAN("tcp", target, 8*time.Second)
	if err != nil {
		_, _ = devConn.Write([]byte("HTTP/1.1 502 Bad Gateway\r\n\r\n"))
		return
	}
	defer remote.Close()

	_, _ = devConn.Write([]byte("HTTP/1.1 200 Connection Established\r\n\r\n"))

	done := make(chan struct{}, 2)
	go func() {
		_, _ = io.Copy(remote, br)
		done <- struct{}{}
	}()
	go func() {
		_, _ = io.Copy(devConn, remote)
		done <- struct{}{}
	}()
	select {
	case <-done:
	case <-stopCh:
	}
}

func FormatRateKBps(kbps uint32) string {
	if kbps >= 1024 {
		return fmt.Sprintf("%.1f MB/s", float64(kbps)/1024.0)
	}
	return fmt.Sprintf("%d KB/s", kbps)
}
