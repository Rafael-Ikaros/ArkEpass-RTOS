package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

const (
	wmDestroy        = 0x0002
	wmSize           = 0x0005
	wmPaint          = 0x000F
	wmClose          = 0x0010
	wmEraseBkgnd     = 0x0014
	wmSetFont        = 0x0030
	wmGetMinMaxInfo  = 0x0024
	wmCommand        = 0x0111
	wmTimer          = 0x0113
	wmCtlColorEdit   = 0x0133
	wmCtlColorStatic = 0x0138
	wmMouseMove      = 0x0200
	wmLButtonDown    = 0x0201
	wmLButtonUp      = 0x0202
	wmDpiChanged     = 0x02E0
	wmAppUpdate      = 0x8001

	wsOverlappedWindow = 0x00CF0000
	wsVisible          = 0x10000000
	wsChild            = 0x40000000
	wsVScroll          = 0x00200000
	wsBorder           = 0x00800000
	wsClipChildren     = 0x02000000

	esMultiline   = 0x0004
	esAutoVScroll = 0x0040
	esReadOnly    = 0x0800
	emSetSel      = 0x00B1
	emReplaceSel  = 0x00C2
	emScrollCaret = 0x00B7

	csHRedraw = 0x0002
	csVRedraw = 0x0001

	swShow        = 5
	idcArrow      = 32512
	idcHand       = 32649
	dtLeft        = 0x00000000
	dtCenter      = 0x00000001
	dtRight       = 0x00000002
	dtVCenter     = 0x00000004
	dtWordBreak   = 0x00000010
	dtSingleLine  = 0x00000020
	dtEndEllipsis = 0x00008000
	transparent   = 1
	psSolid       = 0
	srcCopy       = 0x00CC0020

	mbOK          = 0x00000000
	mbYesNo       = 0x00000004
	mbIconWarning = 0x00000030
	mbIconInfo    = 0x00000040
	mbIconError   = 0x00000010
	idYes         = 6

	ofnFileMustExist = 0x00001000
	ofnPathMustExist = 0x00000800
	ofnNoChangeDir   = 0x00000008

	dwmwaDarkMode = 20
)

var (
	modUser32   = syscall.NewLazyDLL("user32.dll")
	modGdi32    = syscall.NewLazyDLL("gdi32.dll")
	modComdlg32 = syscall.NewLazyDLL("comdlg32.dll")
	modDwmapi   = syscall.NewLazyDLL("dwmapi.dll")

	procSetProcessDpiCtx = modUser32.NewProc("SetProcessDpiAwarenessContext")
	procGetDpiForWindow  = modUser32.NewProc("GetDpiForWindow")
	procRegisterClassExW = modUser32.NewProc("RegisterClassExW")
	procCreateWindowExW  = modUser32.NewProc("CreateWindowExW")
	procDefWindowProcW   = modUser32.NewProc("DefWindowProcW")
	procShowWindow       = modUser32.NewProc("ShowWindow")
	procUpdateWindow     = modUser32.NewProc("UpdateWindow")
	procGetMessageW      = modUser32.NewProc("GetMessageW")
	procTranslateMessage = modUser32.NewProc("TranslateMessage")
	procDispatchMessageW = modUser32.NewProc("DispatchMessageW")
	procPostQuitMessage  = modUser32.NewProc("PostQuitMessage")
	procPostMessageW     = modUser32.NewProc("PostMessageW")
	procSendMessageW     = modUser32.NewProc("SendMessageW")
	procInvalidateRect   = modUser32.NewProc("InvalidateRect")
	procBeginPaint       = modUser32.NewProc("BeginPaint")
	procEndPaint         = modUser32.NewProc("EndPaint")
	procGetClientRect    = modUser32.NewProc("GetClientRect")
	procMoveWindow       = modUser32.NewProc("MoveWindow")
	procSetWindowTextW   = modUser32.NewProc("SetWindowTextW")
	procLoadCursorW      = modUser32.NewProc("LoadCursorW")
	procSetCursor        = modUser32.NewProc("SetCursor")
	procDrawTextW        = modUser32.NewProc("DrawTextW")
	procFillRect         = modUser32.NewProc("FillRect")
	procMessageBoxW      = modUser32.NewProc("MessageBoxW")
	procSetTimer         = modUser32.NewProc("SetTimer")
	procGetSystemMetrics = modUser32.NewProc("GetSystemMetrics")
	procAdjustWindowRect = modUser32.NewProc("AdjustWindowRectExForDpi")

	procCreateCompatDC   = modGdi32.NewProc("CreateCompatibleDC")
	procCreateCompatBmp  = modGdi32.NewProc("CreateCompatibleBitmap")
	procDeleteDC         = modGdi32.NewProc("DeleteDC")
	procSelectObject     = modGdi32.NewProc("SelectObject")
	procDeleteObject     = modGdi32.NewProc("DeleteObject")
	procBitBlt           = modGdi32.NewProc("BitBlt")
	procCreateSolidBrush = modGdi32.NewProc("CreateSolidBrush")
	procCreatePen        = modGdi32.NewProc("CreatePen")
	procRoundRect        = modGdi32.NewProc("RoundRect")
	procCreateFontW      = modGdi32.NewProc("CreateFontW")
	procSetBkMode        = modGdi32.NewProc("SetBkMode")
	procSetBkColor       = modGdi32.NewProc("SetBkColor")
	procSetTextColor     = modGdi32.NewProc("SetTextColor")

	procGetOpenFileNameW = modComdlg32.NewProc("GetOpenFileNameW")
	procDwmSetAttr       = modDwmapi.NewProc("DwmSetWindowAttribute")
)

type wndClassExW struct {
	Size       uint32
	Style      uint32
	WndProc    uintptr
	ClsExtra   int32
	WndExtra   int32
	Instance   uintptr
	Icon       uintptr
	Cursor     uintptr
	Background uintptr
	MenuName   *uint16
	ClassName  *uint16
	IconSm     uintptr
}

type rect struct {
	Left, Top, Right, Bottom int32
}

type paintStruct struct {
	Hdc        uintptr
	Erase      int32
	RcPaint    rect
	Restore    int32
	IncUpdate  int32
	RgbReserve [32]byte
}

type msgStruct struct {
	Hwnd    uintptr
	Message uint32
	WParam  uintptr
	LParam  uintptr
	Time    uint32
	PtX     int32
	PtY     int32
}

type openFileNameW struct {
	StructSize      uint32
	HwndOwner       uintptr
	Instance        uintptr
	Filter          *uint16
	CustomFilter    *uint16
	MaxCustFilter   uint32
	FilterIndex     uint32
	File            *uint16
	MaxFile         uint32
	FileTitle       *uint16
	MaxFileTitle    uint32
	InitialDir      *uint16
	Title           *uint16
	Flags           uint32
	FileOffset      uint16
	FileExtension   uint16
	DefExt          *uint16
	CustData        uintptr
	Hook            uintptr
	TemplateName    *uint16
	PvReserved      uintptr
	DwReserved      uint32
	FlagsEx         uint32
}

func rgb(r, g, b byte) uint32 {
	return uint32(r) | uint32(g)<<8 | uint32(b)<<16
}

// Sable Ops Tactical Dark Palette (RGB -> COLORREF BGR)
var (
	colBg         = rgb(11, 17, 28)    // #0B111C
	colHeader     = rgb(17, 26, 43)    // #111A2B
	colCard       = rgb(19, 29, 46)    // #131D2E
	colCardHover  = rgb(26, 41, 64)    // #1A2940
	colCardSel    = rgb(20, 44, 66)    // #142C42
	colBorder     = rgb(40, 58, 84)    // #283A54
	colCyan       = rgb(56, 189, 248)  // #38BDF8
	colCyanHover  = rgb(96, 206, 252)  // #60CEFC
	colAmber      = rgb(255, 161, 31)  // #FFA11F
	colGreen      = rgb(34, 197, 94)   // #22C55E
	colGreenBg    = rgb(18, 56, 38)    // #123826
	colAmberBg    = rgb(62, 42, 16)    // #3E2A10
	colRed        = rgb(248, 113, 113) // #F87171
	colWhite      = rgb(248, 250, 252) // #F8FAFC
	colTextSec    = rgb(148, 163, 184) // #94A3B8
	colDarkText   = rgb(10, 16, 26)    // #0A101A
	colLogBg      = rgb(7, 11, 18)     // #070B12
	colLogText    = rgb(203, 213, 225) // #CBD5E1
	colBtnSec     = rgb(30, 44, 66)    // #1E2C42
	colBtnSecHov  = rgb(42, 60, 88)    // #2A3C58
	colDisabled   = rgb(51, 65, 85)    // #334155
)

type hitRegion struct {
	id   string
	r    rect
	hand bool
}

type AppState struct {
	mu           sync.Mutex
	hwnd         uintptr
	logHwnd      uintptr
	dpi          int32
	logBrush     uintptr
	fontTitle    uintptr
	fontSub      uintptr
	fontBold     uintptr
	fontBody     uintptr
	fontSmall    uintptr
	fontMono     uintptr

	activeTab    int // 0=NAND, 1=Batch, 2=SD, 3=Tools
	hoverID      string
	hits         []hitRegion
	busy         bool

	// NAND tab state
	felStatus    FelDeviceStatus
	fwPkg        *FirmwarePackage
	fwErr        string
	factoryClean bool
	turboRAM     bool

	// Batch preconfig tab state
	preBoardRev  uint8 // 0=v0.2, 1=v0.3, 2=v0.5, 3=v0.6
	preScreen    uint8 // 0..5
	preSwapBR    bool
	preBootMode  uint8 // 0=hw_wizard, 1=quick_start, 2=main_screen
	batchActive  bool
	batchWaiting bool // true while waiting for previous FEL device to unplug
	batchOK      int
	batchFail    int
	batchStatus  string

	// SD tab state
	isAdmin      bool
	usbDisks     []USBDisk
	selectedDisk int
	sdImg        *SDImageInfo
	sdErr        string

	// Progress & log
	progressPct   int
	progressStage string
	pendingLogs   []string
	clearLogReq   bool
}

var app = &AppState{
	dpi:           96,
	factoryClean:  true,
	turboRAM:      true,
	preBoardRev:   3, // v0.6
	preScreen:     0, // laowu
	preSwapBR:     true,
	preBootMode:   rfjBootQuickStart,
	batchStatus:   "待机：选好上方出厂配置后，点击「启动批量自动连刷」即可插机即刷",
	progressStage: "就绪：等待开始操作",
}

func (a *AppState) sc(px int32) int32 {
	return (px * a.dpi + 48) / 96
}

func (a *AppState) rebuildFonts() {
	for _, f := range []*uintptr{&a.fontTitle, &a.fontSub, &a.fontBold, &a.fontBody, &a.fontSmall, &a.fontMono} {
		if *f != 0 {
			procDeleteObject.Call(*f)
			*f = 0
		}
	}
	mk := func(name string, px int32, weight int32) uintptr {
		p, _ := syscall.UTF16PtrFromString(name)
		h, _, _ := procCreateFontW.Call(
			uintptr(int32(-a.sc(px))), 0, 0, 0,
			uintptr(weight), 0, 0, 0, 1, 0, 0, 5, 0,
			uintptr(unsafe.Pointer(p)),
		)
		return h
	}
	a.fontTitle = mk("Microsoft YaHei UI", 20, 700)
	a.fontSub = mk("Microsoft YaHei UI", 12, 400)
	a.fontBold = mk("Microsoft YaHei UI", 14, 700)
	a.fontBody = mk("Microsoft YaHei UI", 13, 400)
	a.fontSmall = mk("Microsoft YaHei UI", 12, 400)
	a.fontMono = mk("Consolas", 12, 400)
	if a.logHwnd != 0 {
		procSendMessageW.Call(a.logHwnd, wmSetFont, a.fontMono, 1)
	}
}

func (a *AppState) appendLog(line string) {
	if strings.TrimSpace(line) == "" {
		return
	}
	ts := time.Now().Format("15:04:05")
	formatted := fmt.Sprintf("[%s] %s\r\n", ts, strings.ReplaceAll(strings.TrimRight(line, "\r\n"), "\n", "\r\n           "))
	a.mu.Lock()
	a.pendingLogs = append(a.pendingLogs, formatted)
	a.mu.Unlock()
	if a.hwnd != 0 {
		procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
	}
}

func (a *AppState) setProgress(pct int, stage, logLine string) {
	a.mu.Lock()
	if pct >= 0 {
		a.progressPct = pct
	}
	if stage != "" {
		a.progressStage = stage
	}
	if strings.TrimSpace(logLine) != "" {
		ts := time.Now().Format("15:04:05")
		formatted := fmt.Sprintf("[%s] %s\r\n", ts, strings.ReplaceAll(strings.TrimRight(logLine, "\r\n"), "\n", "\r\n           "))
		a.pendingLogs = append(a.pendingLogs, formatted)
	}
	a.mu.Unlock()
	if a.hwnd != 0 {
		procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
	}
}

func (a *AppState) flushUI() {
	a.mu.Lock()
	clearReq := a.clearLogReq
	a.clearLogReq = false
	logs := a.pendingLogs
	a.pendingLogs = nil
	a.mu.Unlock()

	if a.logHwnd != 0 {
		if clearReq {
			empty, _ := syscall.UTF16PtrFromString("")
			procSetWindowTextW.Call(a.logHwnd, uintptr(unsafe.Pointer(empty)))
		}
		if len(logs) > 0 {
			joined := strings.Join(logs, "")
			u16, _ := syscall.UTF16PtrFromString(joined)
			procSendMessageW.Call(a.logHwnd, emSetSel, 0x7FFFFFFF, 0x7FFFFFFF)
			procSendMessageW.Call(a.logHwnd, emReplaceSel, 0, uintptr(unsafe.Pointer(u16)))
			procSendMessageW.Call(a.logHwnd, emScrollCaret, 0, 0)
		}
	}
	procInvalidateRect.Call(a.hwnd, 0, 0)
}

func (a *AppState) autoDiscoverFiles() {
	dir := exeDir()
	// 1. Auto-find .epu / .epfw
	epuCands := []string{
		filepath.Join(dir, "epass-universal.epu"),
		filepath.Join(dir, "epass-fw.epfw"),
	}
	if matches, _ := filepath.Glob(filepath.Join(dir, "*.epu")); len(matches) > 0 {
		epuCands = append(epuCands, matches...)
	}
	for _, c := range epuCands {
		if _, err := os.Stat(c); err == nil {
			pkg, err := LoadFirmwarePackage(c)
			a.mu.Lock()
			if err == nil {
				a.fwPkg = pkg
				a.fwErr = ""
			} else {
				a.fwPkg = nil
				a.fwErr = err.Error()
			}
			a.mu.Unlock()
			if err == nil {
				a.appendLog("已自动加载固件包: " + filepath.Base(c) + " (" + pkg.Summary() + ")")
				break
			}
		}
	}

	// 2. Auto-find SD card image (.img or .img.zip)
	sdCands := []string{
		filepath.Join(dir, "epass-sdcard.img"),
	}
	for _, pat := range []string{"*SDCard*.img.zip", "*.img", "*.img.zip"} {
		if m, _ := filepath.Glob(filepath.Join(dir, pat)); len(m) > 0 {
			sdCands = append(sdCands, m...)
		}
		if m, _ := filepath.Glob(filepath.Join(filepath.Dir(dir), pat)); len(m) > 0 {
			sdCands = append(sdCands, m...)
		}
	}
	for _, c := range sdCands {
		if _, err := os.Stat(c); err == nil {
			info, err := InspectSDImage(c)
			if err == nil {
				a.mu.Lock()
				a.sdImg = info
				a.sdErr = ""
				a.mu.Unlock()
				a.appendLog("已自动发现 TF 卡镜像: " + filepath.Base(c) + " (" + info.Summary() + ")")
				break
			}
		}
	}
}

func (a *AppState) refreshFelAsync(verbose bool) {
	go func() {
		st := ProbeFelDevice()
		a.mu.Lock()
		prev := a.felStatus.Connected
		a.felStatus = st
		a.mu.Unlock()
		if verbose || st.Connected != prev {
			if st.Connected {
				a.appendLog(fmt.Sprintf("已检测到 FEL 设备: %s (0x%08X) · SPI-NAND: %s", st.SocName, st.ChipID, st.NandInfo))
			} else if verbose {
				a.appendLog(st.RawError)
			}
		}
		if a.hwnd != 0 {
			procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
		}
	}()
}

func (a *AppState) refreshDisksAsync(verbose bool) {
	go func() {
		disks, err := ListUSBDisks()
		a.mu.Lock()
		if err == nil {
			a.usbDisks = disks
			if a.selectedDisk >= len(disks) {
				a.selectedDisk = 0
			}
		}
		a.mu.Unlock()
		if err != nil && verbose {
			a.appendLog("枚举 USB 读卡器失败: " + err.Error())
		} else if verbose {
			if len(disks) == 0 {
				a.appendLog("未检测到 USB 读卡器 / 可移动 TF 卡（系统硬盘已被安全过滤）。")
			} else {
				a.appendLog(fmt.Sprintf("检测到 %d 个 USB 读卡器磁盘：%s", len(disks), disks[0].Label()))
			}
		}
		if a.hwnd != 0 {
			procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
		}
	}()
}

func openFileDialog(hwnd uintptr, title, filter string) string {
	buf := make([]uint16, 4096)
	tPtr, _ := syscall.UTF16PtrFromString(title)
	// Filter uses '|' separated segments converted to NUL-delimited pairs
	fRunes := []uint16{}
	for _, r := range filter {
		if r == '|' {
			fRunes = append(fRunes, 0)
		} else {
			fRunes = append(fRunes, uint16(r))
		}
	}
	fRunes = append(fRunes, 0, 0)

	ofn := openFileNameW{
		StructSize: uint32(unsafe.Sizeof(openFileNameW{})),
		HwndOwner:  hwnd,
		Filter:     &fRunes[0],
		File:       &buf[0],
		MaxFile:    uint32(len(buf)),
		Title:      tPtr,
		Flags:      ofnFileMustExist | ofnPathMustExist | ofnNoChangeDir,
	}
	r, _, _ := procGetOpenFileNameW.Call(uintptr(unsafe.Pointer(&ofn)))
	if r == 0 {
		return ""
	}
	return syscall.UTF16ToString(buf)
}

func showMsgBox(hwnd uintptr, title, text string, flags uint32) int {
	t, _ := syscall.UTF16PtrFromString(title)
	m, _ := syscall.UTF16PtrFromString(text)
	r, _, _ := procMessageBoxW.Call(hwnd, uintptr(unsafe.Pointer(m)), uintptr(unsafe.Pointer(t)), uintptr(flags))
	return int(r)
}

func fillSolidRect(hdc uintptr, r rect, col uint32) {
	br, _, _ := procCreateSolidBrush.Call(uintptr(col))
	procFillRect.Call(hdc, uintptr(unsafe.Pointer(&r)), br)
	procDeleteObject.Call(br)
}

func drawRoundCard(hdc uintptr, r rect, fillCol, borderCol uint32, radius int32) {
	br, _, _ := procCreateSolidBrush.Call(uintptr(fillCol))
	pen, _, _ := procCreatePen.Call(psSolid, 1, uintptr(borderCol))
	oldBr, _, _ := procSelectObject.Call(hdc, br)
	oldPen, _, _ := procSelectObject.Call(hdc, pen)
	procRoundRect.Call(hdc, uintptr(r.Left), uintptr(r.Top), uintptr(r.Right), uintptr(r.Bottom), uintptr(radius), uintptr(radius))
	procSelectObject.Call(hdc, oldBr)
	procSelectObject.Call(hdc, oldPen)
	procDeleteObject.Call(br)
	procDeleteObject.Call(pen)
}

func drawTextBox(hdc uintptr, font uintptr, text string, r rect, col uint32, flags uint32) {
	oldFont, _, _ := procSelectObject.Call(hdc, font)
	procSetBkMode.Call(hdc, transparent)
	procSetTextColor.Call(hdc, uintptr(col))
	u16, _ := syscall.UTF16FromString(text)
	n := len(u16) - 1
	if n > 0 {
		procDrawTextW.Call(hdc, uintptr(unsafe.Pointer(&u16[0])), uintptr(n), uintptr(unsafe.Pointer(&r)), uintptr(flags))
	}
	procSelectObject.Call(hdc, oldFont)
}

func (a *AppState) addHit(id string, r rect, hand bool) {
	a.hits = append(a.hits, hitRegion{id: id, r: r, hand: hand})
}

func (a *AppState) drawButton(hdc uintptr, id, label string, r rect, primary, disabled bool) {
	a.addHit(id, r, !disabled)
	hov := !disabled && a.hoverID == id
	bg := colBtnSec
	brd := colBorder
	fg := colWhite
	if disabled {
		bg = colDisabled
		brd = colDisabled
		fg = colTextSec
	} else if primary {
		bg = colCyan
		brd = colCyan
		fg = colDarkText
		if hov {
			bg = colCyanHover
			brd = colCyanHover
		}
	} else if hov {
		bg = colBtnSecHov
		brd = colCyan
	}
	drawRoundCard(hdc, r, bg, brd, a.sc(10))
	drawTextBox(hdc, a.fontBold, label, r, fg, dtCenter|dtVCenter|dtSingleLine)
}

func (a *AppState) paint(hwnd uintptr) {
	var ps paintStruct
	hdc, _, _ := procBeginPaint.Call(hwnd, uintptr(unsafe.Pointer(&ps)))
	defer procEndPaint.Call(hwnd, uintptr(unsafe.Pointer(&ps)))

	var cr rect
	procGetClientRect.Call(hwnd, uintptr(unsafe.Pointer(&cr)))
	w := cr.Right - cr.Left
	h := cr.Bottom - cr.Top
	if w <= 0 || h <= 0 {
		return
	}

	// Double buffer to eliminate flicker completely
	memDC, _, _ := procCreateCompatDC.Call(hdc)
	bmp, _, _ := procCreateCompatBmp.Call(hdc, uintptr(w), uintptr(h))
	oldBmp, _, _ := procSelectObject.Call(memDC, bmp)
	defer func() {
		procSelectObject.Call(memDC, oldBmp)
		procDeleteObject.Call(bmp)
		procDeleteDC.Call(memDC)
	}()

	a.mu.Lock()
	tab := a.activeTab
	busy := a.busy
	fel := a.felStatus
	fwPkg := a.fwPkg
	fwErr := a.fwErr
	factoryClean := a.factoryClean
	turboRAM := a.turboRAM
	preBoardRev := a.preBoardRev
	preScreen := a.preScreen
	preSwapBR := a.preSwapBR
	preBootMode := a.preBootMode
	batchActive := a.batchActive
	batchOK := a.batchOK
	batchFail := a.batchFail
	batchStatus := a.batchStatus
	isAdmin := a.isAdmin
	disks := append([]USBDisk(nil), a.usbDisks...)
	selDisk := a.selectedDisk
	sdImg := a.sdImg
	sdErr := a.sdErr
	pct := a.progressPct
	stage := a.progressStage
	a.mu.Unlock()

	a.hits = a.hits[:0]
	s := a.sc

	// Background
	fillSolidRect(memDC, cr, colBg)

	// 1. Header Bar
	hdrH := s(66)
	fillSolidRect(memDC, rect{0, 0, w, hdrH}, colHeader)
	fillSolidRect(memDC, rect{0, hdrH - s(2), w, hdrH}, colCyan)
	fillSolidRect(memDC, rect{s(16), s(14), s(21), s(52)}, colAmber)
	drawTextBox(memDC, a.fontTitle, "ArkEPass 固件烧录工具", rect{s(30), s(10), w - s(260), s(38)}, colWhite, dtLeft|dtVCenter|dtSingleLine)
	drawTextBox(memDC, a.fontSub, "FreeRTOS Next · 全志 F1C100s / F1C200s 通用烧录与制卡助手", rect{s(30), s(38), w - s(260), s(58)}, colCyan, dtLeft|dtVCenter|dtSingleLine)

	// Live FEL Status Pill (top-right)
	pillW := s(228)
	pillR := rect{w - pillW - s(18), s(17), w - s(18), s(49)}
	if fel.Connected {
		drawRoundCard(memDC, pillR, colGreenBg, colGreen, s(16))
		drawTextBox(memDC, a.fontSmall, "● 已连接 FEL ("+strings.TrimPrefix(fel.SocName, "全志 ")+")", pillR, colGreen, dtCenter|dtVCenter|dtSingleLine|dtEndEllipsis)
	} else {
		drawRoundCard(memDC, pillR, colAmberBg, colAmber, s(16))
		pillTxt := "● 未检测到 FEL 设备"
		if !fel.LibusbOK && fel.XfelPath != "" {
			pillTxt = "● 缺少 libusb-1.0.dll"
		}
		drawTextBox(memDC, a.fontSmall, pillTxt, pillR, colAmber, dtCenter|dtVCenter|dtSingleLine)
	}

	// 2. Navigation Tabs
	tabY := hdrH
	tabH := s(40)
	fillSolidRect(memDC, rect{0, tabY, w, tabY + tabH}, colCard)
	fillSolidRect(memDC, rect{0, tabY + tabH - 1, w, tabY + tabH}, colBorder)
	tabNames := []string{"SPI-NAND 烧录", "批量预配置烧录", "TF / SD 卡制作", "设备与驱动帮助"}
	tabW := s(166)
	for i, name := range tabNames {
		tr := rect{s(16) + int32(i)*tabW, tabY, s(16) + int32(i+1)*tabW, tabY + tabH}
		id := fmt.Sprintf("tab_%d", i)
		a.addHit(id, tr, !busy && !batchActive)
		if i == tab {
			fillSolidRect(memDC, rect{tr.Left, tr.Top, tr.Right, tr.Bottom - s(3)}, colCardSel)
			fillSolidRect(memDC, rect{tr.Left, tr.Bottom - s(3), tr.Right, tr.Bottom}, colCyan)
			drawTextBox(memDC, a.fontBold, name, tr, colCyan, dtCenter|dtVCenter|dtSingleLine)
		} else {
			if a.hoverID == id && !busy && !batchActive {
				fillSolidRect(memDC, rect{tr.Left, tr.Top, tr.Right, tr.Bottom - 1}, colCardHover)
			}
			drawTextBox(memDC, a.fontBody, name, tr, colTextSec, dtCenter|dtVCenter|dtSingleLine)
		}
	}

	pad := s(18)
	cw := w - pad*2
	contentY := tabY + tabH + s(12)

	drawPill := func(id, label string, r rect, selected, disabled bool) {
		a.addHit(id, r, !disabled)
		bg := colBg
		brd := colBorder
		fg := colTextSec
		if selected {
			bg = colCardSel
			brd = colCyan
			fg = colCyan
		} else if !disabled && a.hoverID == id {
			bg = colCardHover
			fg = colWhite
		}
		drawRoundCard(memDC, r, bg, brd, s(7))
		drawTextBox(memDC, a.fontSmall, label, r, fg, dtCenter|dtVCenter|dtSingleLine)
	}

	if tab == 0 {
		// === TAB 0: SPI-NAND 一键烧录 ===
		c1 := rect{pad, contentY, pad + cw, contentY + s(74)}
		drawRoundCard(memDC, c1, colCard, colBorder, s(10))
		drawTextBox(memDC, a.fontBold, "1. 设备连接状态（全志 FEL 刷机模式）", rect{c1.Left + s(14), c1.Top + s(10), c1.Right - s(250), c1.Top + s(32)}, colWhite, dtLeft|dtVCenter|dtSingleLine)
		if fel.Connected {
			infoStr := fmt.Sprintf("主控: %s (0x%08X)   |   闪存: %s", fel.SocName, fel.ChipID, fel.NandInfo)
			drawTextBox(memDC, a.fontBody, infoStr, rect{c1.Left + s(14), c1.Top + s(38), c1.Right - s(250), c1.Bottom - s(10)}, colGreen, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		} else {
			errStr := fel.RawError
			if errStr == "" {
				errStr = "请断电取下 TF 卡，按住电源旁 FEL 键再上电；或在旧版 Bootloader 中选「6. 软件进入 FEL」"
			}
			drawTextBox(memDC, a.fontBody, errStr, rect{c1.Left + s(14), c1.Top + s(38), c1.Right - s(250), c1.Bottom - s(10)}, colAmber, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		}
		a.drawButton(memDC, "btn_probe", "刷新检测", rect{c1.Right - s(238), c1.Top + s(19), c1.Right - s(142), c1.Top + s(55)}, false, busy)
		a.drawButton(memDC, "btn_zadig", "安装驱动", rect{c1.Right - s(132), c1.Top + s(19), c1.Right - s(14), c1.Top + s(55)}, false, busy)

		// Card 2: Firmware & Flash Mode
		c2 := rect{pad, c1.Bottom + s(12), pad + cw, c1.Bottom + s(182)}
		drawRoundCard(memDC, c2, colCard, colBorder, s(10))
		drawTextBox(memDC, a.fontBold, "2. 固件包与烧录模式", rect{c2.Left + s(14), c2.Top + s(10), c2.Left + s(210), c2.Top + s(32)}, colWhite, dtLeft|dtVCenter|dtSingleLine)

		// Engine toggle chip (Turbo RAM 10x vs Classic FEL)
		engR := rect{c2.Right - s(316), c2.Top + s(12), c2.Right - s(132), c2.Top + s(36)}
		a.addHit("btn_toggle_turbo", engR, !busy)
		if turboRAM {
			drawRoundCard(memDC, engR, colGreenBg, colGreen, s(8))
			drawTextBox(memDC, a.fontSmall, "⚡ 极速 RAM 引擎 (~8秒)", engR, colGreen, dtCenter|dtVCenter|dtSingleLine)
		} else {
			drawRoundCard(memDC, engR, colAmberBg, colAmber, s(8))
			drawTextBox(memDC, a.fontSmall, "兼容慢速 FEL 模式 (~90秒)", engR, colAmber, dtCenter|dtVCenter|dtSingleLine)
		}

		if fwPkg != nil {
			drawTextBox(memDC, a.fontBody, "已选固件: "+filepath.Base(fwPkg.Path)+"  —  "+fwPkg.Summary(),
				rect{c2.Left + s(14), c2.Top + s(38), c2.Right - s(134), c2.Top + s(60)}, colCyan, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		} else {
			msg := "未找到固件，请点击右侧选择 epass-universal.epu 或 epass-fw.epfw"
			if fwErr != "" {
				msg = "固件解析失败: " + fwErr
			}
			drawTextBox(memDC, a.fontBody, msg, rect{c2.Left + s(14), c2.Top + s(38), c2.Right - s(134), c2.Top + s(60)}, colRed, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		}
		a.drawButton(memDC, "btn_pick_fw", "选择固件...", rect{c2.Right - s(124), c2.Top + s(16), c2.Right - s(14), c2.Top + s(52)}, false, busy)

		// Two Mode Cards
		gap := s(12)
		mw := (cw - s(28) - gap) / 2
		m1 := rect{c2.Left + s(14), c2.Top + s(68), c2.Left + s(14) + mw, c2.Bottom - s(12)}
		m2 := rect{m1.Right + gap, m1.Top, c2.Right - s(14), m1.Bottom}

		drawModeCard := func(id string, mr rect, selected bool, title, desc string) {
			a.addHit(id, mr, !busy)
			bg := colBg
			brd := colBorder
			tCol := colWhite
			prefix := "○ "
			if selected {
				bg = colCardSel
				brd = colCyan
				tCol = colCyan
				prefix = "● "
			} else if a.hoverID == id && !busy {
				bg = colCardHover
			}
			drawRoundCard(memDC, mr, bg, brd, s(8))
			drawTextBox(memDC, a.fontBold, prefix+title, rect{mr.Left + s(12), mr.Top + s(10), mr.Right - s(10), mr.Top + s(32)}, tCol, dtLeft|dtVCenter|dtSingleLine)
			drawTextBox(memDC, a.fontSmall, desc, rect{mr.Left + s(12), mr.Top + s(34), mr.Right - s(10), mr.Bottom - s(8)}, colTextSec, dtLeft|dtWordBreak)
		}
		drawModeCard("mode_clean", m1, factoryClean, "首次全新烧录（整片擦除整个 Flash）",
			"整片擦除整个 SPI-NAND（自动跳过坏块），写入 SPL A/B + 中文 Bootloader + Slot A，开机进硬件校准向导。")
		drawModeCard("mode_upgrade", m2, !factoryClean, "保留数据升级（保留干员与配置）",
			"仅更新 SPL A/B + 中文 Bootloader + Slot A，保留板载 80 MB 数据区内的干员素材与个人设置。")

		// Action row
		actY := c2.Bottom + s(12)
		startLabel := "开始极速烧录 SPI-NAND（50MHz 全校验）"
		if !turboRAM {
			startLabel = "开始兼容烧录 SPI-NAND（含 SHA-256 校验）"
		}
		if busy {
			startLabel = "正在烧录并校验中，请勿断开 USB..."
		}
		a.drawButton(memDC, "btn_flash_nand", startLabel, rect{pad, actY, pad + cw - s(134), actY + s(40)}, true, busy || fwPkg == nil)
		a.drawButton(memDC, "btn_reset", "复位重启", rect{pad + cw - s(122), actY, pad + cw, actY + s(40)}, false, busy)
	} else if tab == 1 {
		// === TAB 1: 批量预配置烧录 ===
		cfgLock := busy || batchActive
		c1 := rect{pad, contentY, pad + cw, contentY + s(174)}
		drawRoundCard(memDC, c1, colCard, colBorder, s(10))
		drawTextBox(memDC, a.fontBold, "1. 预选出厂硬件配置（整片擦除 + 极速烧录，刷完免盲配直进快速上手）",
			rect{c1.Left + s(14), c1.Top + s(8), c1.Right - s(130), c1.Top + s(30)}, colWhite, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		a.drawButton(memDC, "btn_pick_fw", "选择固件...", rect{c1.Right - s(118), c1.Top + s(8), c1.Right - s(14), c1.Top + s(34)}, false, cfgLock)

		// Row 1: Board Rev + Swap BR
		r1y := c1.Top + s(40)
		drawTextBox(memDC, a.fontSmall, "主板版本:", rect{c1.Left + s(14), r1y, c1.Left + s(82), r1y + s(26)}, colTextSec, dtLeft|dtVCenter|dtSingleLine)
		revs := []string{"v0.2", "v0.3", "v0.5", "v0.6"}
		for i, rv := range revs {
			rx := c1.Left + s(86) + int32(i)*s(80)
			drawPill(fmt.Sprintf("pre_rev_%d", i), rv, rect{rx, r1y, rx + s(72), r1y + s(26)}, preBoardRev == uint8(i), cfgLock)
		}
		drawTextBox(memDC, a.fontSmall, "红蓝通道:", rect{c1.Left + s(426), r1y, c1.Left + s(494), r1y + s(26)}, colTextSec, dtLeft|dtVCenter|dtSingleLine)
		drawPill("pre_swap_1", "反转 (默认)", rect{c1.Left + s(498), r1y, c1.Left + s(592), r1y + s(26)}, preSwapBR, cfgLock)
		drawPill("pre_swap_0", "正常", rect{c1.Left + s(600), r1y, c1.Left + s(676), r1y + s(26)}, !preSwapBR, cfgLock)

		// Row 2: Screen Driver
		r2y := r1y + s(34)
		drawTextBox(memDC, a.fontSmall, "屏幕驱动:", rect{c1.Left + s(14), r2y, c1.Left + s(82), r2y + s(26)}, colTextSec, dtLeft|dtVCenter|dtSingleLine)
		scrs := []string{"laowu", "hsd", "boe", "boe_035", "hsd_nv3052", "hg4274"}
		sx := c1.Left + s(86)
		for i, scName := range scrs {
			sw := s(90)
			if scName == "hsd_nv3052" {
				sw = s(112)
			}
			drawPill(fmt.Sprintf("pre_scr_%d", i), scName, rect{sx, r2y, sx + sw, r2y + s(26)}, preScreen == uint8(i), cfgLock)
			sx += sw + s(8)
		}

		// Row 3: First Boot Target
		r3y := r2y + s(34)
		drawTextBox(memDC, a.fontSmall, "首次开机:", rect{c1.Left + s(14), r3y, c1.Left + s(82), r3y + s(26)}, colTextSec, dtLeft|dtVCenter|dtSingleLine)
		drawPill("pre_boot_1", "直进快速上手 (推荐)", rect{c1.Left + s(86), r3y, c1.Left + s(258), r3y + s(26)}, preBootMode == rfjBootQuickStart, cfgLock)
		drawPill("pre_boot_0", "进首次硬件向导", rect{c1.Left + s(266), r3y, c1.Left + s(412), r3y + s(26)}, preBootMode == rfjBootHwWizard, cfgLock)
		drawPill("pre_boot_2", "跳过全部向导直进主屏", rect{c1.Left + s(420), r3y, c1.Left + s(596), r3y + s(26)}, preBootMode == rfjBootMainScreen, cfgLock)

		// Row 4: Active firmware & preconfig summary
		r4y := r3y + s(34)
		fwName := "未选择固件包"
		fwCol := colRed
		if fwPkg != nil {
			fwName = fmt.Sprintf("固件: %s  ·  预置: %s / %s / %s / %s",
				filepath.Base(fwPkg.Path), BoardRevName(preBoardRev), ScreenName(preScreen),
				func() string {
					if preSwapBR {
						return "红蓝反转"
					}
					return "红蓝正常"
				}(), BootModeName(preBootMode))
			fwCol = colCyan
		}
		drawTextBox(memDC, a.fontSmall, fwName, rect{c1.Left + s(14), r4y, c1.Right - s(14), c1.Bottom - s(6)}, fwCol, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)

		// Card 2: Batch Pipeline Status & Counters
		c2 := rect{pad, c1.Bottom + s(10), pad + cw, c1.Bottom + s(78)}
		drawRoundCard(memDC, c2, colCard, colBorder, s(10))
		statLine := fmt.Sprintf("批量产测计数：   已成功 %d 台   |   失败 %d 台   |   单台约 8 秒（整片擦除 + 50MHz 全校验）", batchOK, batchFail)
		drawTextBox(memDC, a.fontBold, statLine, rect{c2.Left + s(14), c2.Top + s(10), c2.Right - s(116), c2.Top + s(32)}, colGreen, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		stCol := colTextSec
		if batchActive {
			stCol = colAmber
		}
		drawTextBox(memDC, a.fontSmall, batchStatus, rect{c2.Left + s(14), c2.Top + s(36), c2.Right - s(116), c2.Bottom - s(8)}, stCol, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		a.drawButton(memDC, "btn_batch_reset_cnt", "计数清零", rect{c2.Right - s(104), c2.Top + s(17), c2.Right - s(14), c2.Top + s(51)}, false, busy)

		// Action Row
		actY := c2.Bottom + s(10)
		batchBtnW := cw - s(296)
		if batchActive {
			// Highlight active stop button in amber/red style
			br := rect{pad, actY, pad + batchBtnW, actY + s(40)}
			a.addHit("btn_batch_toggle", br, true)
			drawRoundCard(memDC, br, colAmberBg, colAmber, s(10))
			drawTextBox(memDC, a.fontBold, "■ 停止批量自动连刷（当前自动监听 FEL 设备中...）", br, colAmber, dtCenter|dtVCenter|dtSingleLine)
		} else {
			a.drawButton(memDC, "btn_batch_toggle", "▶ 启动批量自动连刷（插入 FEL 即刷，完事换下台）",
				rect{pad, actY, pad + batchBtnW, actY + s(40)}, true, busy || fwPkg == nil)
		}
		a.drawButton(memDC, "btn_batch_single", "单台预配置极速烧录",
			rect{pad + batchBtnW + s(12), actY, pad + cw, actY + s(40)}, false, busy || batchActive || fwPkg == nil)
	} else if tab == 2 {
		// === TAB 2: TF / SD 卡系统制作 ===
		c1 := rect{pad, contentY, pad + cw, contentY + s(84)}
		drawRoundCard(memDC, c1, colCard, colBorder, s(10))
		permStr := "管理员权限已就绪（可直接写卡）"
		permCol := colGreen
		if !isAdmin {
			permStr = "当前为普通权限，写入物理 TF 卡需点击下方提权重启"
			permCol = colAmber
		}
		drawTextBox(memDC, a.fontBold, "1. 选择目标 TF 卡（严格仅显示 USB 读卡器，防误刷系统盘）", rect{c1.Left + s(14), c1.Top + s(10), c1.Right - s(240), c1.Top + s(32)}, colWhite, dtLeft|dtVCenter|dtSingleLine)
		drawTextBox(memDC, a.fontSmall, permStr, rect{c1.Left + s(14), c1.Top + s(32), c1.Right - s(240), c1.Top + s(50)}, permCol, dtLeft|dtVCenter|dtSingleLine)
		if len(disks) > 0 {
			d := disks[selDisk%len(disks)]
			diskTxt := d.Label()
			if len(disks) > 1 {
				diskTxt += fmt.Sprintf("  （共 %d 个，可点右侧切换）", len(disks))
			}
			drawTextBox(memDC, a.fontBody, diskTxt, rect{c1.Left + s(14), c1.Top + s(52), c1.Right - s(240), c1.Bottom - s(8)}, colCyan, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		} else {
			drawTextBox(memDC, a.fontBody, "未检测到 USB 读卡器，请插入 TF 卡读卡器后点击「刷新磁盘」", rect{c1.Left + s(14), c1.Top + s(52), c1.Right - s(240), c1.Bottom - s(8)}, colAmber, dtLeft|dtVCenter|dtSingleLine)
		}
		if len(disks) > 1 {
			a.drawButton(memDC, "btn_next_disk", "切换磁盘", rect{c1.Right - s(230), c1.Top + s(24), c1.Right - s(130), c1.Top + s(60)}, false, busy)
		}
		a.drawButton(memDC, "btn_refresh_disk", "刷新磁盘", rect{c1.Right - s(120), c1.Top + s(24), c1.Right - s(14), c1.Top + s(60)}, false, busy)

		c2 := rect{pad, c1.Bottom + s(12), pad + cw, c1.Bottom + s(172)}
		drawRoundCard(memDC, c2, colCard, colBorder, s(10))
		drawTextBox(memDC, a.fontBold, "2. 选择 TF 卡冷启镜像（支持 .img 与 .img.zip 免解压直写）", rect{c2.Left + s(14), c2.Top + s(12), c2.Right - s(140), c2.Top + s(34)}, colWhite, dtLeft|dtVCenter|dtSingleLine)
		if sdImg != nil {
			drawTextBox(memDC, a.fontBody, "已选镜像: "+filepath.Base(sdImg.Path)+"  —  "+sdImg.Summary(),
				rect{c2.Left + s(14), c2.Top + s(42), c2.Right - s(134), c2.Top + s(66)}, colCyan, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		} else {
			msg := "尚未选择镜像，请点击右侧选择 epass-sdcard.img 或 ArkEPass-RTOS-SDCard-*.img.zip"
			if sdErr != "" {
				msg = "镜像校验失败: " + sdErr
			}
			drawTextBox(memDC, a.fontBody, msg, rect{c2.Left + s(14), c2.Top + s(42), c2.Right - s(134), c2.Top + s(66)}, colAmber, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
		}
		a.drawButton(memDC, "btn_pick_sd", "选择镜像...", rect{c2.Right - s(124), c2.Top + s(18), c2.Right - s(14), c2.Top + s(54)}, false, busy)

		tipR := rect{c2.Left + s(14), c2.Top + s(78), c2.Right - s(14), c2.Bottom - s(14)}
		drawRoundCard(memDC, tipR, colCardSel, colBorder, s(8))
		drawTextBox(memDC, a.fontSmall,
			"全容量自适应说明：写入完成后将 TF 卡插入通行证首次上电，系统会自动保留前 12 MB 引导区（SPL + 中文 Bootloader + RTOS），并在约 2 秒内将 FAT32 数据区自动扩容至整张 TF 卡容量（支持 32 GB ~ 2 TB，自动换算 GB 显示）。",
			rect{tipR.Left + s(12), tipR.Top + s(10), tipR.Right - s(12), tipR.Bottom - s(8)}, colWhite, dtLeft|dtWordBreak)

		actY := c2.Bottom + s(12)
		if !isAdmin {
			a.drawButton(memDC, "btn_elevate", "以管理员身份重启并解锁 TF 卡写入", rect{pad, actY, pad + cw, actY + s(40)}, true, busy)
		} else {
			lbl := "开始写入 TF 卡并全量 SHA-256 校验"
			if busy {
				lbl = "正在写入并校验 TF 卡，请勿拔出读卡器..."
			}
			a.drawButton(memDC, "btn_write_sd", lbl, rect{pad, actY, pad + cw, actY + s(40)}, true, busy || sdImg == nil || len(disks) == 0)
		}
	} else {
		// === TAB 3: 设备检测与驱动帮助 ===
		c1 := rect{pad, contentY, pad + cw, contentY + s(74)}
		drawRoundCard(memDC, c1, colCard, colBorder, s(10))
		drawTextBox(memDC, a.fontBold, "常用维护与驱动工具", rect{c1.Left + s(14), c1.Top + s(8), c1.Right - s(14), c1.Top + s(28)}, colWhite, dtLeft|dtVCenter|dtSingleLine)
		bw := (cw - s(28) - s(24)) / 3
		by1, by2 := c1.Top+s(32), c1.Bottom-s(10)
		a.drawButton(memDC, "btn_probe", "探测 FEL 与 SPI-NAND", rect{c1.Left + s(14), by1, c1.Left + s(14) + bw, by2}, false, busy)
		a.drawButton(memDC, "btn_reset", "复位重启设备 (xfel reset)", rect{c1.Left + s(14) + bw + s(12), by1, c1.Left + s(14) + bw*2 + s(12), by2}, false, busy)
		a.drawButton(memDC, "btn_zadig", "启动 Zadig 安装 WinUSB 驱动", rect{c1.Left + s(14) + bw*2 + s(24), by1, c1.Right - s(14), by2}, true, busy)

		c2 := rect{pad, c1.Bottom + s(12), pad + cw, contentY + s(304)}
		drawRoundCard(memDC, c2, colCard, colBorder, s(10))
		guide := "【⚡ 极速 RAM 烧录与批量预配置说明】\n" +
			"  • 极速引擎通过 USB 高速将固件包与中文 Bootloader 直传设备内存，由 600 MHz CPU + 50 MHz SPI0 完成整片擦除、刷写与全量 CRC32 校验，单台耗时由 ~95 秒缩短至约 8 秒！\n" +
			"  • 在「批量预配置烧录」页预先选好主板版本、屏驱与「直进快速上手」，开启连刷即可插一台刷一台，刷完重启直接弹出新手教程。\n\n" +
			"【如何进入全志 FEL 刷机模式】\n" +
			"  • 免拆壳方式：进入「应用 → 系统维护 → 重启进入 Bootloader」，再选「6. 软件进入全志 FEL 刷机模式」（或开机按住上/下/确认等功能键，非电源键）。\n" +
			"  • 首次/救砖方式：断电取下 TF 卡，按住主板 FEL 按键不放再拨通电源，然后插入电脑 USB。\n\n" +
			"【Windows 驱动说明】点击上方「启动 Zadig」，勾选 Options → List All Devices，选中 USB Device (1F3A:EFE8) 安装 WinUSB。"
		drawTextBox(memDC, a.fontSmall, guide, rect{c2.Left + s(16), c2.Top + s(12), c2.Right - s(16), c2.Bottom - s(10)}, colWhite, dtLeft|dtWordBreak)
	}

	// 3. Shared Progress Bar Row
	progY := contentY + s(316)
	drawTextBox(memDC, a.fontSmall, stage, rect{pad, progY, pad + cw - s(64), progY + s(20)}, colWhite, dtLeft|dtVCenter|dtSingleLine|dtEndEllipsis)
	drawTextBox(memDC, a.fontBold, fmt.Sprintf("%d%%", pct), rect{pad + cw - s(60), progY, pad + cw, progY + s(20)}, colCyan, dtRight|dtVCenter|dtSingleLine)
	barR := rect{pad, progY + s(24), pad + cw, progY + s(36)}
	drawRoundCard(memDC, barR, colCard, colBorder, s(6))
	if pct > 0 {
		fillW := (barR.Right - barR.Left - 2) * int32(pct) / 100
		if fillW < s(8) {
			fillW = s(8)
		}
		if barR.Left+1+fillW > barR.Right-1 {
			fillW = barR.Right - barR.Left - 2
		}
		fillCol := colCyan
		if pct >= 100 {
			fillCol = colGreen
		}
		drawRoundCard(memDC, rect{barR.Left + 1, barR.Top + 1, barR.Left + 1 + fillW, barR.Bottom - 1}, fillCol, fillCol, s(5))
	}

	// 4. Log Header
	logHdrY := barR.Bottom + s(10)
	drawTextBox(memDC, a.fontSmall, "运行日志（可框选复制）", rect{pad, logHdrY, pad + s(220), logHdrY + s(22)}, colTextSec, dtLeft|dtVCenter|dtSingleLine)
	clrR := rect{pad + cw - s(76), logHdrY, pad + cw, logHdrY + s(22)}
	a.addHit("btn_clear_log", clrR, true)
	clrCol := colTextSec
	if a.hoverID == "btn_clear_log" {
		clrCol = colCyan
	}
	drawTextBox(memDC, a.fontSmall, "清空日志", clrR, clrCol, dtRight|dtVCenter|dtSingleLine)

	// Blit to screen
	procBitBlt.Call(hdc, 0, 0, uintptr(w), uintptr(h), memDC, 0, 0, srcCopy)
}

func (a *AppState) layoutChildren(w, h int32) {
	if a.logHwnd == 0 {
		return
	}
	s := a.sc
	pad := s(18)
	logTop := s(66) + s(40) + s(12) + s(316) + s(36) + s(36)
	logH := h - logTop - s(14)
	if logH < s(60) {
		logH = s(60)
	}
	procMoveWindow.Call(a.logHwnd, uintptr(pad), uintptr(logTop), uintptr(w-pad*2), uintptr(logH), 1)
}

func (a *AppState) hitTest(x, y int32) (string, bool) {
	for i := len(a.hits) - 1; i >= 0; i-- {
		hr := a.hits[i]
		if x >= hr.r.Left && x <= hr.r.Right && y >= hr.r.Top && y <= hr.r.Bottom {
			return hr.id, hr.hand
		}
	}
	return "", false
}

func (a *AppState) currentBatchOpts() FlashOptions {
	a.mu.Lock()
	defer a.mu.Unlock()
	return FlashOptions{
		TurboRAM:     true,
		FactoryClean: true,
		Preconfig:    true,
		BoardRev:     a.preBoardRev,
		ScreenType:   a.preScreen,
		SwapBR:       a.preSwapBR,
		BootMode:     a.preBootMode,
		Brightness:   6,
	}
}

func (a *AppState) startBatchSingle() {
	a.mu.Lock()
	pkg := a.fwPkg
	a.mu.Unlock()
	if pkg == nil {
		return
	}
	opts := a.currentBatchOpts()
	a.mu.Lock()
	a.busy = true
	a.progressPct = 1
	a.progressStage = "准备执行单台预配置极速烧录..."
	a.batchStatus = fmt.Sprintf("正在极速烧录当前设备（%s / %s / %s）...",
		BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), BootModeName(opts.BootMode))
	a.mu.Unlock()
	procInvalidateRect.Call(a.hwnd, 0, 0)

	go func() {
		err := FlashSpinandOpts(pkg, opts, func(pct int, stage, line string) {
			a.setProgress(pct, stage, line)
		})
		a.mu.Lock()
		a.busy = false
		if err != nil {
			a.batchFail++
			a.progressStage = "预配置烧录失败：" + err.Error()
			a.batchStatus = "上次烧录失败：" + err.Error()
		} else {
			a.batchOK++
			a.batchStatus = fmt.Sprintf("单台预配置烧录成功（累计 %d 台），设备正重启直进目标界面！", a.batchOK)
		}
		a.mu.Unlock()
		if err != nil {
			a.appendLog("[错误] " + err.Error())
			showMsgBox(a.hwnd, "预配置烧录失败", err.Error(), mbOK|mbIconError)
		} else {
			showMsgBox(a.hwnd, "预配置烧录成功",
				fmt.Sprintf("已整片擦除、写入固件并预置硬件配置（%s / %s）！\n设备正在自动重启进入：%s。",
					BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), BootModeName(opts.BootMode)),
				mbOK|mbIconInfo)
		}
		a.refreshFelAsync(false)
	}()
}

func (a *AppState) toggleBatchMode() {
	a.mu.Lock()
	if a.batchActive {
		a.batchActive = false
		a.batchStatus = "已停止批量自动连刷。"
		a.mu.Unlock()
		a.appendLog("已停止批量自动连刷模式。")
		procInvalidateRect.Call(a.hwnd, 0, 0)
		return
	}
	pkg := a.fwPkg
	if pkg == nil || a.busy {
		a.mu.Unlock()
		return
	}
	a.batchActive = true
	a.batchWaiting = false
	a.batchStatus = "自动监听中：请插入进入 FEL 模式的通行证，将自动整片擦除并极速烧录..."
	a.mu.Unlock()

	opts := a.currentBatchOpts()
	a.appendLog(fmt.Sprintf("=== 启动批量自动连刷 === 预置: %s / %s / 红蓝反转=%v / %s",
		BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode)))
	procInvalidateRect.Call(a.hwnd, 0, 0)

	go func() {
		for {
			a.mu.Lock()
			active := a.batchActive
			waitingUnplug := a.batchWaiting
			curPkg := a.fwPkg
			a.mu.Unlock()
			if !active || curPkg == nil {
				return
			}

			st := ProbeFelDevice()
			a.mu.Lock()
			a.felStatus = st
			a.mu.Unlock()
			procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)

			if waitingUnplug {
				if !st.Connected {
					a.mu.Lock()
					a.batchWaiting = false
					a.batchStatus = "上一台已断开！请插入下一台 FEL 设备，将自动开始烧录..."
					a.mu.Unlock()
					procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
				}
				time.Sleep(800 * time.Millisecond)
				continue
			}

			if !st.Connected {
				time.Sleep(900 * time.Millisecond)
				continue
			}

			// New FEL device detected -> auto-flash immediately!
			runOpts := a.currentBatchOpts()
			a.mu.Lock()
			if !a.batchActive {
				a.mu.Unlock()
				return
			}
			a.busy = true
			a.progressPct = 2
			a.progressStage = "检测到新 FEL 设备，自动开始极速烧录..."
			a.batchStatus = fmt.Sprintf("正在自动烧录第 %d 台（%s）...", a.batchOK+1, st.NandInfo)
			a.mu.Unlock()
			procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)

			err := FlashSpinandOpts(curPkg, runOpts, func(pct int, stage, line string) {
				a.setProgress(pct, stage, line)
			})

			a.mu.Lock()
			a.busy = false
			a.batchWaiting = true
			if err != nil {
				a.batchFail++
				a.progressStage = "本台烧录失败：" + err.Error()
				a.batchStatus = fmt.Sprintf("本台失败（累计成功 %d / 失败 %d），请拔下检查并换下一台...", a.batchOK, a.batchFail)
			} else {
				a.batchOK++
				a.batchStatus = fmt.Sprintf("第 %d 台烧录完成！设备正重启，请拔下换下一台 FEL 设备...", a.batchOK)
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog(fmt.Sprintf("[批量失败] %v", err))
			} else {
				a.appendLog(fmt.Sprintf("[批量成功] 已完成第 %d 台预配置烧录！", a.batchOK))
			}
			procPostMessageW.Call(a.hwnd, wmAppUpdate, 0, 0)
			time.Sleep(1200 * time.Millisecond)
		}
	}()
}

func (a *AppState) onClick(id string) {
	a.mu.Lock()
	busy := a.busy
	a.mu.Unlock()

	if id == "btn_clear_log" {
		a.mu.Lock()
		a.clearLogReq = true
		a.mu.Unlock()
		a.flushUI()
		return
	}
	if id == "btn_batch_toggle" {
		a.toggleBatchMode()
		return
	}
	if busy {
		return
	}

	switch id {
	case "tab_0":
		a.mu.Lock()
		a.activeTab = 0
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "tab_1":
		a.mu.Lock()
		a.activeTab = 1
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "tab_2":
		a.mu.Lock()
		a.activeTab = 2
		a.mu.Unlock()
		a.refreshDisksAsync(false)
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "tab_3":
		a.mu.Lock()
		a.activeTab = 3
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "btn_toggle_turbo":
		a.mu.Lock()
		a.turboRAM = !a.turboRAM
		t := a.turboRAM
		a.mu.Unlock()
		if t {
			a.appendLog("已切换至「极速 RAM 引擎」：USB 高速直传 + 50 MHz 板端整片擦除与全校验（~8秒）。")
		} else {
			a.appendLog("已切换至「兼容慢速 FEL 模式」：通过经典 xfel spinand 写入并 SHA-256 回读校验（~90秒）。")
		}
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "mode_clean":
		a.mu.Lock()
		a.factoryClean = true
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "mode_upgrade":
		a.mu.Lock()
		a.factoryClean = false
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "pre_rev_0", "pre_rev_1", "pre_rev_2", "pre_rev_3":
		a.mu.Lock()
		a.preBoardRev = uint8(id[len(id)-1] - '0')
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "pre_scr_0", "pre_scr_1", "pre_scr_2", "pre_scr_3", "pre_scr_4", "pre_scr_5":
		a.mu.Lock()
		a.preScreen = uint8(id[len(id)-1] - '0')
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "pre_swap_0":
		a.mu.Lock()
		a.preSwapBR = false
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "pre_swap_1":
		a.mu.Lock()
		a.preSwapBR = true
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "pre_boot_0", "pre_boot_1", "pre_boot_2":
		a.mu.Lock()
		a.preBootMode = uint8(id[len(id)-1] - '0')
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "btn_batch_reset_cnt":
		a.mu.Lock()
		a.batchOK = 0
		a.batchFail = 0
		a.mu.Unlock()
		a.appendLog("批量产测计数已清零。")
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "btn_batch_single":
		a.startBatchSingle()
	case "btn_probe":
		a.appendLog("正在检测 FEL 设备与 SPI-NAND...")
		a.refreshFelAsync(true)
	case "btn_zadig":
		z := FindZadig()
		if z == "" {
			showMsgBox(a.hwnd, "未找到 Zadig", "当前目录的 Drivers\\ 文件夹内未找到 zadig-2.9.exe。\n请确保解压了完整的发行版工具包，或前往 https://zadig.akeo.ie/ 下载。", mbOK|mbIconWarning)
			return
		}
		a.appendLog("正在以管理员权限启动 Zadig: " + z)
		if err := ShellExecuteRunAs(z, ""); err != nil {
			a.appendLog("启动 Zadig 失败: " + err.Error())
		}
	case "btn_pick_fw":
		p := openFileDialog(a.hwnd, "选择 ArkEPass 固件包 (.epu / .epfw)", "ArkEPass 固件 (*.epu;*.epfw)|*.epu;*.epfw|所有文件 (*.*)|*.*")
		if p != "" {
			pkg, err := LoadFirmwarePackage(p)
			a.mu.Lock()
			if err == nil {
				a.fwPkg = pkg
				a.fwErr = ""
			} else {
				a.fwPkg = nil
				a.fwErr = err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("固件解析失败: " + err.Error())
				showMsgBox(a.hwnd, "固件校验失败", err.Error(), mbOK|mbIconError)
			} else {
				a.appendLog("已加载固件: " + p + " (" + pkg.Summary() + ")")
			}
			procInvalidateRect.Call(a.hwnd, 0, 0)
		}
	case "btn_reset":
		go func() {
			xfel, ok := FindXfel()
			if xfel == "" || !ok {
				a.appendLog("未找到完整的 xfel.exe / libusb-1.0.dll。")
				return
			}
			a.appendLog("正在发送复位重启命令 (xfel reset)...")
			if out, err := runXfelHidden(xfel, "reset"); err != nil {
				a.appendLog("复位失败: " + err.Error())
			} else {
				a.appendLog("已发送复位命令，设备正在启动。" + out)
			}
			a.refreshFelAsync(false)
		}()
	case "btn_flash_nand":
		a.mu.Lock()
		pkg := a.fwPkg
		clean := a.factoryClean
		turbo := a.turboRAM
		a.mu.Unlock()
		if pkg == nil {
			return
		}
		if clean {
			ans := showMsgBox(a.hwnd, "确认首次全新烧录（整片擦除）",
				"「首次全新烧录」将整片擦除整个板载 SPI-NAND 闪存（清空全部旧分区、旧干员素材与旧设置），再写入全新 SPL + 中文 Bootloader + Slot A。\n\n确定继续吗？",
				mbYesNo|mbIconWarning)
			if ans != idYes {
				return
			}
		}
		a.mu.Lock()
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备开始烧录..."
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
		go func() {
			opts := FlashOptions{
				TurboRAM:     turbo,
				FactoryClean: clean,
				Preconfig:    false,
			}
			err := FlashSpinandOpts(pkg, opts, func(pct int, stage, line string) {
				a.setProgress(pct, stage, line)
			})
			a.mu.Lock()
			a.busy = false
			if err != nil {
				a.progressStage = "烧录失败：" + err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("[错误] " + err.Error())
				showMsgBox(a.hwnd, "烧录失败", err.Error(), mbOK|mbIconError)
			} else {
				showMsgBox(a.hwnd, "烧录成功", "固件已写入并通过全量校验，设备正在自动重启！", mbOK|mbIconInfo)
			}
			a.refreshFelAsync(false)
		}()
	case "btn_refresh_disk":
		a.refreshDisksAsync(true)
	case "btn_next_disk":
		a.mu.Lock()
		if len(a.usbDisks) > 0 {
			a.selectedDisk = (a.selectedDisk + 1) % len(a.usbDisks)
		}
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
	case "btn_pick_sd":
		p := openFileDialog(a.hwnd, "选择 TF 卡冷启镜像 (.img / .img.zip)", "TF 卡镜像 (*.img;*.zip)|*.img;*.zip|所有文件 (*.*)|*.*")
		if p != "" {
			info, err := InspectSDImage(p)
			a.mu.Lock()
			if err == nil {
				a.sdImg = info
				a.sdErr = ""
			} else {
				a.sdImg = nil
				a.sdErr = err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("TF 卡镜像校验失败: " + err.Error())
				showMsgBox(a.hwnd, "镜像校验失败", err.Error(), mbOK|mbIconError)
			} else {
				a.appendLog("已加载 TF 卡镜像: " + p + " (" + info.Summary() + ")")
			}
			procInvalidateRect.Call(a.hwnd, 0, 0)
		}
	case "btn_elevate":
		exe, err := os.Executable()
		if err != nil {
			return
		}
		if err := ShellExecuteRunAs(exe, "--tab=sd"); err != nil {
			a.appendLog("提权重启失败: " + err.Error())
		} else {
			procPostQuitMessage.Call(0)
		}
	case "btn_write_sd":
		a.mu.Lock()
		img := a.sdImg
		var disk USBDisk
		okDisk := len(a.usbDisks) > 0
		if okDisk {
			disk = a.usbDisks[a.selectedDisk%len(a.usbDisks)]
		}
		a.mu.Unlock()
		if img == nil || !okDisk {
			return
		}
		ans := showMsgBox(a.hwnd, "确认写入 TF 卡",
			fmt.Sprintf("即将把系统镜像写入：\n  %s\n\n该 TF 卡上的现有数据将被全部覆盖！确定继续吗？", disk.Label()),
			mbYesNo|mbIconWarning)
		if ans != idYes {
			return
		}
		a.mu.Lock()
		a.busy = true
		a.progressPct = 1
		a.progressStage = "准备写入 TF 卡..."
		a.mu.Unlock()
		procInvalidateRect.Call(a.hwnd, 0, 0)
		go func() {
			err := WriteSDImageToDisk(img, disk, func(pct int, stage, line string) {
				a.setProgress(pct, stage, line)
			})
			a.mu.Lock()
			a.busy = false
			if err != nil {
				a.progressStage = "TF 卡写入失败：" + err.Error()
			}
			a.mu.Unlock()
			if err != nil {
				a.appendLog("[错误] " + err.Error())
				showMsgBox(a.hwnd, "TF 卡制作失败", err.Error(), mbOK|mbIconError)
			} else {
				showMsgBox(a.hwnd, "TF 卡制作完成", "TF 卡镜像写入并 100% SHA-256 校验通过！\n请安全弹出后插回通行证上电，首次开机将自动扩容至整张卡容量。", mbOK|mbIconInfo)
			}
			a.refreshDisksAsync(false)
		}()
	}
}

func wndProc(hwnd uintptr, msg uint32, wParam, lParam uintptr) uintptr {
	switch msg {
	case wmEraseBkgnd:
		return 1
	case wmPaint:
		app.paint(hwnd)
		return 0
	case wmSize:
		w := int32(lParam & 0xFFFF)
		h := int32((lParam >> 16) & 0xFFFF)
		app.layoutChildren(w, h)
		procInvalidateRect.Call(hwnd, 0, 0)
		return 0
	case wmDpiChanged:
		newDpi := int32(wParam & 0xFFFF)
		if newDpi > 0 {
			app.dpi = newDpi
			app.rebuildFonts()
			var cr rect
			procGetClientRect.Call(hwnd, uintptr(unsafe.Pointer(&cr)))
			app.layoutChildren(cr.Right-cr.Left, cr.Bottom-cr.Top)
			procInvalidateRect.Call(hwnd, 0, 0)
		}
		return 0
	case wmCtlColorStatic, wmCtlColorEdit:
		if lParam == app.logHwnd {
			procSetTextColor.Call(wParam, uintptr(colLogText))
			procSetBkColor.Call(wParam, uintptr(colLogBg))
			return app.logBrush
		}
	case wmMouseMove:
		x := int32(int16(lParam & 0xFFFF))
		y := int32(int16((lParam >> 16) & 0xFFFF))
		id, hand := app.hitTest(x, y)
		if id != app.hoverID {
			app.hoverID = id
			procInvalidateRect.Call(hwnd, 0, 0)
		}
		if hand {
			cur, _, _ := procLoadCursorW.Call(0, idcHand)
			procSetCursor.Call(cur)
		} else {
			cur, _, _ := procLoadCursorW.Call(0, idcArrow)
			procSetCursor.Call(cur)
		}
		return 0
	case wmLButtonDown:
		x := int32(int16(lParam & 0xFFFF))
		y := int32(int16((lParam >> 16) & 0xFFFF))
		if id, hand := app.hitTest(x, y); id != "" && hand {
			app.onClick(id)
		}
		return 0
	case wmTimer:
		if wParam == 1 {
			app.mu.Lock()
			busy := app.busy
			tab := app.activeTab
			batch := app.batchActive
			app.mu.Unlock()
			if !busy && !batch && (tab == 0 || tab == 1) {
				app.refreshFelAsync(false)
			}
		}
		return 0
	case wmAppUpdate:
		app.flushUI()
		return 0
	case wmClose:
		app.mu.Lock()
		busy := app.busy
		app.batchActive = false
		app.mu.Unlock()
		if busy {
			showMsgBox(hwnd, "正在烧录", "当前正在写入闪存或 TF 卡，请等待完成后再关闭窗口！", mbOK|mbIconWarning)
			return 0
		}
		procPostQuitMessage.Call(0)
		return 0
	case wmDestroy:
		procPostQuitMessage.Call(0)
		return 0
	}
	r, _, _ := procDefWindowProcW.Call(hwnd, uintptr(msg), wParam, lParam)
	return r
}

func main() {
	runtime.LockOSThread()

	// Enable Per-Monitor V2 DPI Awareness
	procSetProcessDpiCtx.Call(^uintptr(3)) // -4 = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2

	for _, arg := range os.Args[1:] {
		if arg == "--tab=sd" {
			app.activeTab = 2
		} else if arg == "--tab=batch" {
			app.activeTab = 1
		}
	}
	app.isAdmin = IsRunningAsAdmin()
	app.logBrush, _, _ = procCreateSolidBrush.Call(uintptr(colLogBg))

	className, _ := syscall.UTF16PtrFromString("ArkEPassFlasherWnd")
	title, _ := syscall.UTF16PtrFromString("ArkEPass 固件烧录工具 (FreeRTOS Next)")
	arrowCur, _, _ := procLoadCursorW.Call(0, idcArrow)

	wc := wndClassExW{
		Size:      uint32(unsafe.Sizeof(wndClassExW{})),
		Style:     csHRedraw | csVRedraw,
		WndProc:   syscall.NewCallback(wndProc),
		Cursor:    arrowCur,
		ClassName: className,
	}
	procRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc)))

	// Compute centered window size for primary DPI
	app.dpi = 96
	wLog, hLog := int32(860), int32(660)
	scrW, _, _ := procGetSystemMetrics.Call(0)
	scrH, _, _ := procGetSystemMetrics.Call(1)
	x0 := (int32(scrW) - wLog) / 2
	y0 := (int32(scrH) - hLog) / 2
	if x0 < 40 {
		x0 = 40
	}
	if y0 < 40 {
		y0 = 40
	}

	hwnd, _, _ := procCreateWindowExW.Call(
		0,
		uintptr(unsafe.Pointer(className)),
		uintptr(unsafe.Pointer(title)),
		wsOverlappedWindow|wsVisible|wsClipChildren,
		uintptr(x0), uintptr(y0), uintptr(wLog), uintptr(hLog),
		0, 0, 0, 0,
	)
	app.hwnd = hwnd

	// Query real monitor DPI and resize window cleanly
	if d, _, _ := procGetDpiForWindow.Call(hwnd); d >= 96 {
		app.dpi = int32(d)
	}
	adj := rect{0, 0, app.sc(860), app.sc(660)}
	procAdjustWindowRect.Call(uintptr(unsafe.Pointer(&adj)), wsOverlappedWindow, 0, 0, uintptr(app.dpi))
	winW := adj.Right - adj.Left
	winH := adj.Bottom - adj.Top
	wx := (int32(scrW) - winW) / 2
	wy := (int32(scrH) - winH) / 2
	if wx < 20 {
		wx = 20
	}
	if wy < 20 {
		wy = 20
	}
	procMoveWindow.Call(hwnd, uintptr(wx), uintptr(wy), uintptr(winW), uintptr(winH), 1)

	// Enable dark Windows 10/11 titlebar
	darkVal := int32(1)
	procDwmSetAttr.Call(hwnd, dwmwaDarkMode, uintptr(unsafe.Pointer(&darkVal)), unsafe.Sizeof(darkVal))

	app.rebuildFonts()

	// Create dark read-only scrollable log box
	editCls, _ := syscall.UTF16PtrFromString("EDIT")
	logHwnd, _, _ := procCreateWindowExW.Call(
		0,
		uintptr(unsafe.Pointer(editCls)),
		0,
		wsChild|wsVisible|wsVScroll|wsBorder|esMultiline|esAutoVScroll|esReadOnly,
		0, 0, 100, 100,
		hwnd, 1001, 0, 0,
	)
	app.logHwnd = logHwnd
	procSendMessageW.Call(logHwnd, wmSetFont, app.fontMono, 1)

	var cr rect
	procGetClientRect.Call(hwnd, uintptr(unsafe.Pointer(&cr)))
	app.layoutChildren(cr.Right-cr.Left, cr.Bottom-cr.Top)

	procShowWindow.Call(hwnd, swShow)
	procUpdateWindow.Call(hwnd)

	app.appendLog("ArkEPass 固件烧录工具已启动（纯中文独立版，免安装 Python）。")
	app.autoDiscoverFiles()
	app.refreshFelAsync(true)
	app.refreshDisksAsync(false)

	// Auto-poll FEL device every 2.5 seconds
	procSetTimer.Call(hwnd, 1, 2500, 0)

	var m msgStruct
	for {
		r, _, _ := procGetMessageW.Call(uintptr(unsafe.Pointer(&m)), 0, 0, 0)
		if int32(r) <= 0 {
			break
		}
		procTranslateMessage.Call(uintptr(unsafe.Pointer(&m)))
		procDispatchMessageW.Call(uintptr(unsafe.Pointer(&m)))
	}
}
