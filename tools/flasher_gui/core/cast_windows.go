package core

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

var (
	procGetDC                  = modUser32.NewProc("GetDC")
	procReleaseDC              = modUser32.NewProc("ReleaseDC")
	procGetWindowRect          = modUser32.NewProc("GetWindowRect")
	procEnumWindows            = modUser32.NewProc("EnumWindows")
	procEnumDisplayMonitors    = modUser32.NewProc("EnumDisplayMonitors")
	procGetMonitorInfoW        = modUser32.NewProc("GetMonitorInfoW")
	procGetCursorInfo          = modUser32.NewProc("GetCursorInfo")
	procGetIconInfo            = modUser32.NewProc("GetIconInfo")
	procDrawIconEx             = modUser32.NewProc("DrawIconEx")
	procIsWindowVisible        = modUser32.NewProc("IsWindowVisible")
	procGetWindowTextW         = modUser32.NewProc("GetWindowTextW")
	procGetWindowTextLengthW   = modUser32.NewProc("GetWindowTextLengthW")
	procIsIconic               = modUser32.NewProc("IsIconic")
	procSetStretchBltMode      = modGdi32.NewProc("SetStretchBltMode")
	procSetBrushOrgEx          = modGdi32.NewProc("SetBrushOrgEx")
	procStretchBlt             = modGdi32.NewProc("StretchBlt")
	procGetObjectW             = modGdi32.NewProc("GetObjectW")
	procCreateDIBSection       = modGdi32.NewProc("CreateDIBSection")
)

type monitorInfoWin struct {
	Size      uint32
	Monitor   rect
	Work      rect
	Flags     uint32
}

type cursorInfoWin struct {
	Size    uint32
	Flags   uint32
	HCursor uintptr
	X       int32
	Y       int32
}

type iconInfoWin struct {
	FIcon    uint32
	XHotspot uint32
	YHotspot uint32
	HbmMask  uintptr
	HbmColor uintptr
}

type gdiBitmapWin struct {
	Type       int32
	Width      int32
	Height     int32
	WidthBytes int32
	Planes     uint16
	BitsPixel  uint16
	Bits       uintptr
}

type bitmapInfoHeader struct {
	Size          uint32
	Width         int32
	Height        int32
	Planes        uint16
	BitCount      uint16
	Compression   uint32
	SizeImage     uint32
	XPelsPerMeter int32
	YPelsPerMeter int32
	ClrUsed       uint32
	ClrImportant  uint32
}

type bitmapInfo struct {
	Header bitmapInfoHeader
	Colors [3]uint32
}

type CastSource struct {
	Label     string
	Hwnd      uintptr // 0 = monitor rect
	IsMonitor bool
	IsPrimary bool
	Is1to1    bool // exact 640x360 or 360x640 panel match (zero-scale BitBlt!)
	MonRect   rect
}

func ListCastSources() []CastSource {
	var monitors []CastSource
	monIdx := 0
	monCb := syscall.NewCallback(func(hMon, hdcMon, lprcMon, dwData uintptr) uintptr {
		var mi monitorInfoWin
		mi.Size = uint32(unsafe.Sizeof(mi))
		if ok, _, _ := procGetMonitorInfoW.Call(hMon, uintptr(unsafe.Pointer(&mi))); ok != 0 {
			monIdx++
			w := mi.Monitor.Right - mi.Monitor.Left
			h := mi.Monitor.Bottom - mi.Monitor.Top
			isPri := (mi.Flags & 1) != 0
			is1to1 := (w == 640 && h == 360) || (w == 360 && h == 640)
			tag := ""
			if is1to1 {
				tag = " [1:1 虚拟副屏]"
			} else if isPri {
				tag = " [主屏]"
			} else {
				tag = " [扩展屏]"
			}
			monitors = append(monitors, CastSource{
				Label:     fmt.Sprintf("显示器 %d (%dx%d)%s", monIdx, w, h, tag),
				IsMonitor: true,
				IsPrimary: isPri,
				Is1to1:    is1to1,
				MonRect:   mi.Monitor,
			})
		}
		return 1
	})
	procEnumDisplayMonitors.Call(0, 0, monCb, 0)

	// Sort so 1:1 virtual monitor appears first if present, then primary monitor, then others
	var sources []CastSource
	for _, m := range monitors {
		if m.Is1to1 {
			sources = append(sources, m)
		}
	}
	for _, m := range monitors {
		if !m.Is1to1 && m.IsPrimary {
			sources = append(sources, m)
		}
	}
	for _, m := range monitors {
		if !m.Is1to1 && !m.IsPrimary {
			sources = append(sources, m)
		}
	}
	if len(sources) == 0 {
		w0, _, _ := procGetSystemMetrics.Call(0)
		h0, _, _ := procGetSystemMetrics.Call(1)
		sources = append(sources, CastSource{
			Label:     fmt.Sprintf("主显示器 (%dx%d)", w0, h0),
			IsMonitor: true,
			IsPrimary: true,
			MonRect:   rect{0, 0, int32(w0), int32(h0)},
		})
	}

	cb := syscall.NewCallback(func(hwnd uintptr, lparam uintptr) uintptr {
		vis, _, _ := procIsWindowVisible.Call(hwnd)
		if vis == 0 {
			return 1
		}
		ico, _, _ := procIsIconic.Call(hwnd)
		if ico != 0 {
			return 1
		}
		ln, _, _ := procGetWindowTextLengthW.Call(hwnd)
		if ln <= 0 || ln > 200 {
			return 1
		}
		buf := make([]uint16, ln+1)
		procGetWindowTextW.Call(hwnd, uintptr(unsafe.Pointer(&buf[0])), ln+1)
		title := strings.TrimSpace(syscall.UTF16ToString(buf))
		if title == "" || title == "Program Manager" || strings.HasPrefix(title, "ArkEPass") {
			return 1
		}
		var r rect
		procGetWindowRect.Call(hwnd, uintptr(unsafe.Pointer(&r)))
		if r.Right-r.Left < 160 || r.Bottom-r.Top < 120 {
			return 1
		}
		sources = append(sources, CastSource{Label: "窗口: " + title, Hwnd: hwnd})
		return 1
	})
	procEnumWindows.Call(cb, 0)
	if len(sources) > 24 {
		sources = sources[:24]
	}
	return sources
}

func FindFFmpeg() string {
	local := filepath.Join(exeDir(), "ffmpeg.exe")
	if _, err := os.Stat(local); err == nil {
		return local
	}
	if p, err := exec.LookPath("ffmpeg.exe"); err == nil {
		return p
	}
	if p, err := exec.LookPath("ffmpeg"); err == nil {
		return p
	}
	return ""
}

type CastConfig struct {
	Landscape     bool // false=360x640, true=640x360
	TargetFPS     int  // 30 or 60
	UseH264       bool // true=Windows MF H.264, false=built-in zero-dep RLE565 tile
	QualityPreset int  // 0=流畅 4M, 1=清晰 8M (default), 2=极清 14M
	BitrateK      int  // derived from QualityPreset (4000 / 8000 / 14000 kbps)
	ShowCursor    bool // composite Windows cursor into captured frame
	AutoVDD       bool // auto-enable MttVDD virtual display on Start & disable on Stop
	SourceIdx     int
}

func BitrateForPreset(preset int) int {
	switch preset {
	case 0:
		return 4000
	case 2:
		return 14000
	default:
		return 8000
	}
}

type CastService struct {
	mu           sync.Mutex
	running      bool
	stopCh       chan struct{}
	cfg          CastConfig
	sources      []CastSource
	ffmpeg       string
	targetIP     string
	lastDecode   time.Time
	decodeFailed bool

	status  string
	modeStr string
	fps     float64
	kbps    uint32
	frames  uint64
}

var errCastDeviceDecodeFailed = errors.New("device H.264 decode unconfirmed")

func checkH264DecodeHealth(started, lastAck time.Time, decodeFailed bool, now time.Time, timeout time.Duration) error {
	if decodeFailed {
		return fmt.Errorf("%w: 设备端回报硬解失败 (CK 65=0)", errCastDeviceDecodeFailed)
	}
	ref := lastAck
	if ref.IsZero() {
		ref = started
	}
	if now.Sub(ref) > timeout {
		return fmt.Errorf("%w: %.1fs 未收到设备端硬解出画回执 (CK 65)", errCastDeviceDecodeFailed, timeout.Seconds())
	}
	return nil
}

func NewCastService() *CastService {
	return &CastService{
		cfg: CastConfig{
			Landscape:     true,
			TargetFPS:     60,
			UseH264:       true,
			QualityPreset: 1,    // 清晰 8 Mbps
			BitrateK:      8000, // 3.3x sharper than 2.4M
			ShowCursor:    true,
			AutoVDD:       true,
			SourceIdx:     0,
		},
		sources:  ListCastSources(),
		ffmpeg:   FindFFmpeg(),
		targetIP: DefaultDeviceIP,
		status:   "待机：请在通行证打开「USB 副屏投屏」，再点击下方开始 60FPS 高清投屏",
	}
}

func (c *CastService) SetTargetIP(ip string) {
	if ip == "" {
		ip = DefaultDeviceIP
	}
	c.mu.Lock()
	c.targetIP = ip
	c.mu.Unlock()
}

func (c *CastService) TargetAddr() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	ip := c.targetIP
	if ip == "" {
		ip = DefaultDeviceIP
	}
	return fmt.Sprintf("%s:%d", ip, CastTCPPort)
}

func (c *CastService) RefreshSources() {
	srcs := ListCastSources()
	c.mu.Lock()
	c.sources = srcs
	if c.cfg.SourceIdx >= len(srcs) {
		c.cfg.SourceIdx = 0
	}
	c.ffmpeg = FindFFmpeg()
	c.mu.Unlock()
}

func (c *CastService) Snapshot() (running bool, cfg CastConfig, sources []CastSource, ffmpegPath, status, modeStr string, fps float64, kbps uint32, frames uint64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.running, c.cfg, append([]CastSource(nil), c.sources...), c.ffmpeg, c.status, c.modeStr, c.fps, c.kbps, c.frames
}

func (c *CastService) UpdateCfg(fn func(*CastConfig)) {
	c.mu.Lock()
	fn(&c.cfg)
	if len(c.sources) > 0 && c.cfg.SourceIdx >= len(c.sources) {
		c.cfg.SourceIdx = 0
	}
	c.mu.Unlock()
}

// Reusable GDI capture surface (zero allocation per frame)
type gdiCapturer struct {
	memDC  uintptr
	dib    uintptr
	oldObj uintptr
	bits   []byte
	w, h   int
}

func newGDICapturer(w, h int) (*gdiCapturer, error) {
	scrDC, _, _ := procGetDC.Call(0)
	if scrDC == 0 {
		return nil, fmt.Errorf("GetDC(0) failed")
	}
	defer procReleaseDC.Call(0, scrDC)

	memDC, _, _ := procCreateCompatDC.Call(scrDC)
	if memDC == 0 {
		return nil, fmt.Errorf("CreateCompatibleDC failed")
	}

	var bi bitmapInfo
	bi.Header.Size = uint32(unsafe.Sizeof(bi.Header))
	bi.Header.Width = int32(w)
	bi.Header.Height = int32(-h) // top-down DIB
	bi.Header.Planes = 1
	bi.Header.BitCount = 32
	bi.Header.Compression = 0 // BI_RGB (BGRA)

	var ppv unsafe.Pointer
	dib, _, _ := procCreateDIBSection.Call(memDC, uintptr(unsafe.Pointer(&bi)), 0, uintptr(unsafe.Pointer(&ppv)), 0, 0)
	if dib == 0 || ppv == nil {
		procDeleteDC.Call(memDC)
		return nil, fmt.Errorf("CreateDIBSection failed")
	}
	oldObj, _, _ := procSelectObject.Call(memDC, dib)
	// HALFTONE (4) + SetBrushOrgEx gives crisp anti-aliased text when downscaling 2K/4K desktops;
	// when source matches 640x360/360x640 (MttVDD 1:1), Grab() uses zero-scale BitBlt instead!
	procSetStretchBltMode.Call(memDC, 4)
	procSetBrushOrgEx.Call(memDC, 0, 0, 0)

	sz := w * h * 4
	slice := unsafe.Slice((*byte)(ppv), sz)
	return &gdiCapturer{memDC: memDC, dib: dib, oldObj: oldObj, bits: slice, w: w, h: h}, nil
}

func (g *gdiCapturer) Close() {
	if g.memDC != 0 {
		procSelectObject.Call(g.memDC, g.oldObj)
		procDeleteObject.Call(g.dib)
		procDeleteDC.Call(g.memDC)
		g.memDC = 0
	}
}

func drawCursorOnDC(dc uintptr, sx, sy, sw, sh int32, dstW, dstH int) {
	if sw <= 0 || sh <= 0 || dstW <= 0 || dstH <= 0 {
		return
	}
	var ci cursorInfoWin
	ci.Size = uint32(unsafe.Sizeof(ci))
	ok, _, _ := procGetCursorInfo.Call(uintptr(unsafe.Pointer(&ci)))
	if ok == 0 || (ci.Flags&1) == 0 || ci.HCursor == 0 {
		return
	}
	var ii iconInfoWin
	ok, _, _ = procGetIconInfo.Call(ci.HCursor, uintptr(unsafe.Pointer(&ii)))
	if ok == 0 {
		return
	}
	defer func() {
		if ii.HbmColor != 0 {
			procDeleteObject.Call(ii.HbmColor)
		}
		if ii.HbmMask != 0 {
			procDeleteObject.Call(ii.HbmMask)
		}
	}()
	hBmp := ii.HbmColor
	if hBmp == 0 {
		hBmp = ii.HbmMask
	}
	var bm gdiBitmapWin
	if r, _, _ := procGetObjectW.Call(hBmp, unsafe.Sizeof(bm), uintptr(unsafe.Pointer(&bm))); r == 0 {
		return
	}
	cw := bm.Width
	ch := bm.Height
	if ii.HbmColor == 0 {
		ch /= 2 // monochrome mask holds both AND + XOR vertically
	}
	if cw <= 0 || ch <= 0 {
		return
	}
	left := ci.X - int32(ii.XHotspot) - sx
	top := ci.Y - int32(ii.YHotspot) - sy
	if left >= sw || top >= sh || left+cw <= 0 || top+ch <= 0 {
		return
	}
	dx := int32((int64(left)*int64(dstW) + int64(sw)/2) / int64(sw))
	dy := int32((int64(top)*int64(dstH) + int64(sh)/2) / int64(sh))
	dw := int32((int64(cw)*int64(dstW) + int64(sw)/2) / int64(sw))
	dh := int32((int64(ch)*int64(dstH) + int64(sh)/2) / int64(sh))
	if dw < 12 {
		dw = 12
	}
	if dh < 12 {
		dh = 12
	}
	// DI_NORMAL = 3 (draw image + mask with alpha)
	procDrawIconEx.Call(dc, uintptr(dx), uintptr(dy), ci.HCursor, uintptr(dw), uintptr(dh), 0, 0, 3)
}

func (g *gdiCapturer) Grab(src CastSource, showCursor bool) {
	scrDC, _, _ := procGetDC.Call(0)
	if scrDC == 0 {
		return
	}
	defer procReleaseDC.Call(0, scrDC)

	var sx, sy, sw, sh int32
	if src.IsMonitor && src.MonRect.Right > src.MonRect.Left && src.MonRect.Bottom > src.MonRect.Top {
		sx, sy = src.MonRect.Left, src.MonRect.Top
		sw, sh = src.MonRect.Right-src.MonRect.Left, src.MonRect.Bottom-src.MonRect.Top
	} else if src.Hwnd != 0 {
		var r rect
		if ok, _, _ := procGetWindowRect.Call(src.Hwnd, uintptr(unsafe.Pointer(&r))); ok != 0 && r.Right > r.Left && r.Bottom > r.Top {
			sx, sy, sw, sh = r.Left, r.Top, r.Right-r.Left, r.Bottom-r.Top
		}
	}
	if sw <= 0 || sh <= 0 {
		w0, _, _ := procGetSystemMetrics.Call(0)
		h0, _, _ := procGetSystemMetrics.Call(1)
		sx, sy, sw, sh = 0, 0, int32(w0), int32(h0)
	}
	if sw == int32(g.w) && sh == int32(g.h) {
		// Exact 1:1 pixel-perfect capture (e.g. MttVDD 640x360 or 360x640 virtual monitor!)
		procBitBlt.Call(
			g.memDC, 0, 0, uintptr(g.w), uintptr(g.h),
			scrDC, uintptr(sx), uintptr(sy),
			srcCopy,
		)
	} else {
		procStretchBlt.Call(
			g.memDC, 0, 0, uintptr(g.w), uintptr(g.h),
			scrDC, uintptr(sx), uintptr(sy), uintptr(sw), uintptr(sh),
			srcCopy,
		)
	}
	if showCursor {
		drawCursorOnDC(g.memDC, sx, sy, sw, sh, g.w, g.h)
	}
}

func bgraToRGB565Portrait(bgra []byte, srcW, srcH int, landscape bool, out []uint16) {
	// Panel native buffer is always 360x640 (portrait).
	// If landscape (src 640x360), rotate 90 deg CW into 360x640 so it fills the entire screen.
	if !landscape {
		for y := 0; y < 640; y++ {
			rowOff := y * 360
			for x := 0; x < 360; x++ {
				idx := (rowOff + x) * 4
				b := uint16(bgra[idx]) >> 3
				g := uint16(bgra[idx+1]) >> 2
				r := uint16(bgra[idx+2]) >> 3
				out[rowOff+x] = (r << 11) | (g << 5) | b
			}
		}
	} else {
		// src is 640x360 -> dst (360x640): dst(dx, dy) = src(dy, 359 - dx)
		for dy := 0; dy < 640; dy++ {
			dstRow := dy * 360
			for dx := 0; dx < 360; dx++ {
				sy := 359 - dx
				sx := dy
				idx := (sy*srcW + sx) * 4
				b := uint16(bgra[idx]) >> 3
				g := uint16(bgra[idx+1]) >> 2
				r := uint16(bgra[idx+2]) >> 3
				out[dstRow+dx] = (r << 11) | (g << 5) | b
			}
		}
	}
}

func (c *CastService) Start(onUpdate func(), onLog func(string)) {
	c.mu.Lock()
	if c.running {
		c.mu.Unlock()
		return
	}
	c.running = true
	c.stopCh = make(chan struct{})
	stopCh := c.stopCh
	targetIP := c.targetIP
	if targetIP == "" {
		targetIP = DefaultDeviceIP
	}
	target := fmt.Sprintf("%s:%d", targetIP, CastTCPPort)
	c.status = "正在连接通行证 " + target + " ..."
	c.fps = 0
	c.kbps = 0
	c.frames = 0
	c.mu.Unlock()
	if onUpdate != nil {
		onUpdate()
	}

	go func() {
		defer func() {
			c.mu.Lock()
			c.running = false
			c.fps = 0
			c.kbps = 0
			if !strings.HasPrefix(c.status, "连接失败") {
				c.status = "已停止投屏。"
			}
			c.mu.Unlock()
			if onUpdate != nil {
				onUpdate()
			}
		}()

		conn, err := net.DialTimeout("tcp", target, 4*time.Second)
		if err != nil {
			c.mu.Lock()
			c.status = "连接失败：请确认通行证已打开「副屏投屏」且 " + targetIP + " 网络可达 (" + err.Error() + ")"
			c.mu.Unlock()
			if onLog != nil {
				onLog("[投屏] 连接 " + target + " 失败: " + err.Error())
			}
			return
		}
		defer conn.Close()
		if tc, ok := conn.(*net.TCPConn); ok {
			_ = tc.SetNoDelay(true)
		}

		// Background reader for reverse control packets ("CK") from device keys
		go func() {
			var rbuf [CastCtrlSize]byte
			for {
				if _, err := io.ReadFull(conn, rbuf[:]); err != nil {
					return
				}
				if rbuf[0] == 'C' && rbuf[1] == 'K' {
					act := rbuf[2]
					switch act {
					case CastActDecodeAck:
						c.mu.Lock()
						if rbuf[3] == 1 {
							c.lastDecode = time.Now()
							c.decodeFailed = false
						} else {
							c.decodeFailed = true
						}
						c.mu.Unlock()
					case CastActNextSource:
						c.mu.Lock()
						if len(c.sources) > 1 {
							c.cfg.SourceIdx = (c.cfg.SourceIdx + 1) % len(c.sources)
							lbl := c.sources[c.cfg.SourceIdx].Label
							c.mu.Unlock()
							if onLog != nil {
								onLog("[投屏] 设备按键切换源 -> " + lbl)
							}
						} else {
							c.mu.Unlock()
						}
					case CastActExit:
						if onLog != nil {
							onLog("[投屏] 设备端主动退出投屏。")
						}
						c.Stop(nil)
						return
					}
				}
			}
		}()

		c.mu.Lock()
		cfg := c.cfg
		ff := c.ffmpeg
		c.mu.Unlock()

		winmm := syscall.NewLazyDLL("winmm.dll")
		if res, _, _ := winmm.NewProc("timeBeginPeriod").Call(1); res == 0 {
			defer winmm.NewProc("timeEndPeriod").Call(1)
		}

		if cfg.UseH264 {
			// Priority 1: Built-in zero-dependency Windows Media Foundation H.264 60FPS encoder!
			err := c.runMFH264Loop(conn, stopCh, onUpdate, onLog)
			if err == nil {
				return
			}
			if errors.Is(err, errCastDeviceDecodeFailed) {
				if onLog != nil {
					onLog("[投屏] " + err.Error() + " -> 自动降级至 RLE565 兼容引擎")
				}
				c.runTileLoop(conn, stopCh, onUpdate, onLog)
				return
			}
			if onLog != nil {
				onLog("[投屏] Windows 内置 MF H.264 回退: " + err.Error())
			}
			// Priority 2: External ffmpeg H.264 if installed
			if ff != "" {
				if err := c.runH264Loop(conn, ff, stopCh, onUpdate, onLog); err == nil {
					return
				} else if onLog != nil {
					onLog("[投屏] ffmpeg H.264 回退至 RLE565 瓦片引擎: " + err.Error())
				}
			}
		}
		c.runTileLoop(conn, stopCh, onUpdate, onLog)
	}()
}

func (c *CastService) Stop(onLog func(string)) {
	c.mu.Lock()
	if !c.running {
		c.mu.Unlock()
		return
	}
	c.running = false
	close(c.stopCh)
	c.mu.Unlock()
	if onLog != nil {
		onLog("[投屏] 正在停止 USB 副屏投屏...")
	}
}

func (c *CastService) runTileLoop(conn net.Conn, stopCh chan struct{}, onUpdate func(), onLog func(string)) {
	c.mu.Lock()
	landscape := c.cfg.Landscape
	fpsTarget := c.cfg.TargetFPS
	targetIP := c.targetIP
	if targetIP == "" {
		targetIP = DefaultDeviceIP
	}
	c.modeStr = "内置 RLE565 增量瓦片 (零依赖)"
	c.status = fmt.Sprintf("正在推流 -> %s:%d（内置 RLE565 引擎）", targetIP, CastTCPPort)
	c.mu.Unlock()
	if onLog != nil {
		onLog("[投屏] 已连接设备，使用内置零依赖 RLE565 增量瓦片引擎推流。")
	}
	if onUpdate != nil {
		onUpdate()
	}

	capW, capH := 360, 640
	if landscape {
		capW, capH = 640, 360
	}
	capObj, err := newGDICapturer(capW, capH)
	if err != nil {
		return
	}
	defer capObj.Close()

	cur := make([]uint16, 360*640)
	prev := make([]uint16, 360*640)
	tileBuf := make([]uint16, 60*64)
	payload := make([]byte, 0, 128*1024)
	havePrev := false
	var seq uint16

	statT0 := time.Now()
	var statFrames uint32
	var statBytes uint64

	if fpsTarget < 10 {
		fpsTarget = 25
	}
	frameDur := time.Second / time.Duration(fpsTarget)

	for {
		t0 := time.Now()
		select {
		case <-stopCh:
			return
		default:
		}

		c.mu.Lock()
		src := CastSource{Label: "Desktop", Hwnd: 0}
		if len(c.sources) > 0 && c.cfg.SourceIdx < len(c.sources) {
			src = c.sources[c.cfg.SourceIdx]
		}
		showCur := c.cfg.ShowCursor
		c.mu.Unlock()

		capObj.Grab(src, showCur)
		bgraToRGB565Portrait(capObj.bits, capW, capH, landscape, cur)

		payload = payload[:0]
		const tw, th = 60, 64
		changedTiles := 0
		for ty := 0; ty < 640; ty += th {
			for tx := 0; tx < 360; tx += tw {
				dirty := !havePrev
				for row := 0; row < th; row++ {
					srcOff := (ty+row)*360 + tx
					dstOff := row * tw
					for col := 0; col < tw; col++ {
						px := cur[srcOff+col]
						tileBuf[dstOff+col] = px
						if !dirty && px != prev[srcOff+col] {
							dirty = true
						}
					}
				}
				if dirty {
					changedTiles++
					payload = AppendTileRecord(payload, uint16(tx), uint16(ty), tw, th, tileBuf)
				}
			}
		}
		copy(prev, cur)
		havePrev = true

		if changedTiles == 0 {
			// Send lightweight keepalive ping occasionally
			if seq%30 == 0 {
				hdr := EncodeCastHeader(CastFmtPing, 0, 360, 640, seq, 0)
				if _, err := conn.Write(hdr[:]); err != nil {
					return
				}
			}
			seq++
		} else {
			flags := uint8(0)
			if changedTiles == 60 {
				flags |= CastFlagKeyframe
			}
			if landscape {
				flags |= CastFlagLandscape
			}
			hdr := EncodeCastHeader(CastFmtRGB565Tile, flags, 360, 640, seq, uint32(len(payload)))
			seq++
			if _, err := conn.Write(hdr[:]); err != nil {
				return
			}
			if _, err := conn.Write(payload); err != nil {
				return
			}
			statBytes += uint64(CastHdrSize + len(payload))
		}

		statFrames++
		c.mu.Lock()
		c.frames++
		c.mu.Unlock()

		if dt := time.Since(statT0); dt >= time.Second {
			c.mu.Lock()
			c.fps = float64(statFrames) / dt.Seconds()
			c.kbps = uint32(float64(statBytes) / 1024.0 / dt.Seconds())
			c.mu.Unlock()
			statFrames = 0
			statBytes = 0
			statT0 = time.Now()
			if onUpdate != nil {
				onUpdate()
			}
		}

		if elapsed := time.Since(t0); elapsed < frameDur {
			time.Sleep(frameDur - elapsed)
		}
	}
}

// Built-in Zero-Dependency Windows Media Foundation H.264 60FPS encoder loop!
func (c *CastService) runMFH264Loop(conn net.Conn, stopCh chan struct{}, onUpdate func(), onLog func(string)) error {
	c.mu.Lock()
	landscape := c.cfg.Landscape
	fpsTarget := c.cfg.TargetFPS
	bitrateK := BitrateForPreset(c.cfg.QualityPreset)
	c.cfg.BitrateK = bitrateK
	c.mu.Unlock()

	capW, capH := 360, 640
	if landscape {
		capW, capH = 640, 360
	}
	if fpsTarget < 15 {
		fpsTarget = 60
	}
	if bitrateK < 800 {
		bitrateK = 2400
	}

	enc, err := NewMFH264Encoder(capW, capH, fpsTarget, bitrateK)
	if err != nil {
		return err
	}
	defer enc.Close()

	capObj, err := newGDICapturer(capW, capH)
	if err != nil {
		return err
	}
	defer capObj.Close()

	c.mu.Lock()
	targetIP := c.targetIP
	if targetIP == "" {
		targetIP = DefaultDeviceIP
	}
	c.modeStr = fmt.Sprintf("Windows 内置 H.264 → Cedrus 硬解 (%dx%d)", capW, capH)
	c.status = fmt.Sprintf("推流中 -> %s:%d（内置 H.264 零依赖 %dFPS）", targetIP, CastTCPPort, fpsTarget)
	c.mu.Unlock()
	if onLog != nil {
		onLog(fmt.Sprintf("[投屏] 已启用 Windows 内置 Media Foundation H.264 引擎 (%dx%d @ %dfps %dkbps，免 ffmpeg)", capW, capH, fpsTarget, bitrateK))
	}
	if onUpdate != nil {
		onUpdate()
	}

	frameDur := time.Second / time.Duration(fpsTarget)
	var seq uint16
	var statFrames uint32
	var statBytes uint64
	var sentTotal uint64
	packet := make([]byte, 0, 64*1024)
	statT0 := time.Now()
	started := statT0
	nextTick := time.Now()

	c.mu.Lock()
	c.lastDecode = time.Time{}
	c.decodeFailed = false
	c.mu.Unlock()

	for {
		select {
		case <-stopCh:
			return nil
		default:
		}

		c.mu.Lock()
		src := CastSource{Label: "Desktop", Hwnd: 0}
		if len(c.sources) > 0 && c.cfg.SourceIdx < len(c.sources) {
			src = c.sources[c.cfg.SourceIdx]
		}
		showCur := c.cfg.ShowCursor
		lastAck := c.lastDecode
		decFail := c.decodeFailed
		c.mu.Unlock()

		if sentTotal > 0 {
			if err := checkH264DecodeHealth(started, lastAck, decFail, time.Now(), 1500*time.Millisecond); err != nil {
				return err
			}
		}

		capObj.Grab(src, showCur)
		au, err := enc.EncodeBGRA(capObj.bits)
		if err != nil {
			return err
		}
		if len(au) >= 5 {
			flags := uint8(0)
			if landscape {
				flags |= CastFlagLandscape
			}
			hdr := EncodeCastHeader(CastFmtH264, flags, uint16(capW), uint16(capH), seq, uint32(len(au)))
			seq++
			packet = append(packet[:0], hdr[:]...)
			packet = append(packet, au...)
			if _, err := conn.Write(packet); err != nil {
				return nil // peer closed cleanly
			}
			sentTotal++
			statFrames++
			statBytes += uint64(len(packet))
			c.mu.Lock()
			c.frames++
			c.mu.Unlock()
		}

		if dt := time.Since(statT0); dt >= time.Second {
			c.mu.Lock()
			c.fps = float64(statFrames) / dt.Seconds()
			c.kbps = uint32(float64(statBytes) / 1024.0 / dt.Seconds())
			c.mu.Unlock()
			statFrames = 0
			statBytes = 0
			statT0 = time.Now()
			if onUpdate != nil {
				onUpdate()
			}
		}

		nextTick = nextTick.Add(frameDur)
		if sleep := time.Until(nextTick); sleep > 0 {
			time.Sleep(sleep)
		} else if sleep < -frameDur*3 {
			nextTick = time.Now()
		}
	}
}

// H.264 60FPS low-latency pipeline via ffmpeg (hardware or ultrafast baseline -> Cedrus VE)
func (c *CastService) runH264Loop(conn net.Conn, ffmpegPath string, stopCh chan struct{}, onUpdate func(), onLog func(string)) error {
	c.mu.Lock()
	landscape := c.cfg.Landscape
	fpsTarget := c.cfg.TargetFPS
	bitrateK := BitrateForPreset(c.cfg.QualityPreset)
	c.cfg.BitrateK = bitrateK
	c.mu.Unlock()

	capW, capH := 360, 640
	if landscape {
		capW, capH = 640, 360
	}
	if fpsTarget < 15 {
		fpsTarget = 30
	}
	if bitrateK < 500 {
		bitrateK = 2000
	}

	capObj, err := newGDICapturer(capW, capH)
	if err != nil {
		return err
	}
	defer capObj.Close()

	args := []string{
		"-hide_banner", "-loglevel", "error",
		"-f", "rawvideo", "-pix_fmt", "bgra",
		"-s", fmt.Sprintf("%dx%d", capW, capH),
		"-r", fmt.Sprintf("%d", fpsTarget),
		"-i", "pipe:0",
		"-an",
		"-c:v", "libx264",
		"-preset", "ultrafast",
		"-tune", "zerolatency",
		"-profile:v", "baseline",
		"-level", "3.1",
		"-pix_fmt", "yuv420p",
		"-bf", "0", "-refs", "1",
		"-g", fmt.Sprintf("%d", fpsTarget),
		"-b:v", fmt.Sprintf("%dk", bitrateK),
		"-maxrate", fmt.Sprintf("%dk", bitrateK),
		"-bufsize", fmt.Sprintf("%dk", bitrateK/2),
		"-f", "h264", "pipe:1",
	}
	cmd := exec.Command(ffmpegPath, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return err
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	if err := cmd.Start(); err != nil {
		return err
	}
	defer func() {
		_ = stdin.Close()
		_ = cmd.Process.Kill()
		_ = cmd.Wait()
	}()

	c.mu.Lock()
	targetIP := c.targetIP
	if targetIP == "" {
		targetIP = DefaultDeviceIP
	}
	c.modeStr = fmt.Sprintf("H.264 Cedrus 硬解 (%dx%d @ %dfps)", capW, capH, fpsTarget)
	c.status = fmt.Sprintf("正在推流 -> %s:%d（H.264 低延迟硬解模式）", targetIP, CastTCPPort)
	c.mu.Unlock()
	if onLog != nil {
		onLog(fmt.Sprintf("[投屏] 已启用 H.264 低延迟硬件解码推流：%dx%d @ %dfps %dkbps", capW, capH, fpsTarget, bitrateK))
	}
	if onUpdate != nil {
		onUpdate()
	}

	// Reader goroutine: splits Annex-B access units from ffmpeg stdout and ships CAST_FMT_H264 packets
	errCh := make(chan error, 1)
	go func() {
		br := bufio.NewReaderSize(stdout, 128*1024)
		var au bytes.Buffer
		var seq uint16
		var statFrames uint32
		var statBytes uint64
		statT0 := time.Now()
		buf := make([]byte, 32*1024)
		var pending []byte

		flushAU := func(data []byte) error {
			if len(data) < 5 {
				return nil
			}
			flags := uint8(0)
			if landscape {
				flags |= CastFlagLandscape
			}
			hdr := EncodeCastHeader(CastFmtH264, flags, uint16(capW), uint16(capH), seq, uint32(len(data)))
			seq++
			if _, err := conn.Write(hdr[:]); err != nil {
				return err
			}
			if _, err := conn.Write(data); err != nil {
				return err
			}
			statFrames++
			statBytes += uint64(CastHdrSize + len(data))
			c.mu.Lock()
			c.frames++
			c.mu.Unlock()
			if dt := time.Since(statT0); dt >= time.Second {
				c.mu.Lock()
				c.fps = float64(statFrames) / dt.Seconds()
				c.kbps = uint32(float64(statBytes) / 1024.0 / dt.Seconds())
				c.mu.Unlock()
				statFrames = 0
				statBytes = 0
				statT0 = time.Now()
				if onUpdate != nil {
					onUpdate()
				}
			}
			return nil
		}

		// Accumulate NALUs until a new VCL NAL (type 1 or 5) starts the next AU
		hasVCL := false
		for {
			n, rerr := br.Read(buf)
			if n > 0 {
				pending = append(pending, buf[:n]...)
				// Split on 4-byte Annex-B start codes 00 00 00 01
				for {
					idx := bytes.Index(pending, []byte{0, 0, 0, 1})
					if idx < 0 {
						break
					}
					next := bytes.Index(pending[idx+4:], []byte{0, 0, 0, 1})
					if next < 0 {
						if idx > 0 {
							pending = pending[idx:]
						}
						break
					}
					nalu := pending[idx : idx+4+next]
					pending = pending[idx+4+next:]
					nalType := nalu[4] & 0x1F
					isVCL := (nalType == 1 || nalType == 5)
					if hasVCL && (isVCL || nalType == 7 || nalType == 9) {
						if err := flushAU(au.Bytes()); err != nil {
							errCh <- err
							return
						}
						au.Reset()
						hasVCL = false
					}
					au.Write(nalu)
					if isVCL {
						hasVCL = true
					}
				}
			}
			if rerr != nil {
				errCh <- rerr
				return
			}
		}
	}()

	frameDur := time.Second / time.Duration(fpsTarget)
	for {
		t0 := time.Now()
		select {
		case <-stopCh:
			return nil
		case e := <-errCh:
			return e
		default:
		}

		c.mu.Lock()
		src := CastSource{Label: "Desktop", Hwnd: 0}
		if len(c.sources) > 0 && c.cfg.SourceIdx < len(c.sources) {
			src = c.sources[c.cfg.SourceIdx]
		}
		showCur := c.cfg.ShowCursor
		c.mu.Unlock()

		capObj.Grab(src, showCur)
		if _, err := stdin.Write(capObj.bits); err != nil {
			return err
		}

		if elapsed := time.Since(t0); elapsed < frameDur {
			time.Sleep(frameDur - elapsed)
		}
	}
}

// Keep binary import used cleanly
var _ = binary.LittleEndian
