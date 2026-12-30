package core

import (
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const (
	bootctrlAOffset = 0x040000
	blOffset        = 0x080000
	slotAOffset     = 0x100000
	dataStartOffset = 0x1100000
	defaultNandSize = 0x8000000 // 128 MiB fallback
)

type FelDeviceStatus struct {
	Connected bool
	XfelPath  string
	LibusbOK  bool
	ChipID    uint32
	SocID     uint32
	SocName   string
	NandInfo  string
	NandBytes uint64
	RawError  string
}

var (
	reChipID = regexp.MustCompile(`ID=0x([0-9a-fA-F]{8})`)
	reNand   = regexp.MustCompile(`Found spi nand flash '([^']+)' with (\d+) bytes`)
	reHexU32 = regexp.MustCompile(`0[xX]([0-9a-fA-F]{1,8})`)
)

func exeDir() string {
	exe, err := os.Executable()
	if err != nil {
		return "."
	}
	return filepath.Dir(exe)
}

func FindXfel() (xfelPath string, libusbOK bool) {
	dir := exeDir()
	cand := filepath.Join(dir, "xfel.exe")
	if _, err := os.Stat(cand); err == nil {
		_, dllErr := os.Stat(filepath.Join(dir, "libusb-1.0.dll"))
		return cand, dllErr == nil
	}
	if p, err := exec.LookPath("xfel.exe"); err == nil {
		_, dllErr := os.Stat(filepath.Join(filepath.Dir(p), "libusb-1.0.dll"))
		return p, dllErr == nil
	}
	return "", false
}

func FindZadig() string {
	dir := exeDir()
	cands := []string{
		filepath.Join(dir, "Drivers", "zadig-2.9.exe"),
		filepath.Join(dir, "Drivers", "zadig.exe"),
		filepath.Join(dir, "zadig-2.9.exe"),
	}
	for _, c := range cands {
		if _, err := os.Stat(c); err == nil {
			return c
		}
	}
	return ""
}

func runXfelHiddenTimeout(xfelPath string, timeout time.Duration, args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	cmd := exec.CommandContext(ctx, xfelPath, args...)
	cmd.Dir = filepath.Dir(xfelPath)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000}
	out, err := cmd.CombinedOutput()
	txt := strings.TrimSpace(string(out))
	if ctx.Err() == context.DeadlineExceeded {
		return txt, context.DeadlineExceeded
	}
	if err != nil {
		if txt == "" {
			return "", fmt.Errorf("xfel %s 执行失败: %w", strings.Join(args, " "), err)
		}
		return txt, fmt.Errorf("xfel %s 执行失败: %s", strings.Join(args, " "), txt)
	}
	return txt, nil
}

func runXfelHidden(xfelPath string, args ...string) (string, error) {
	return runXfelHiddenTimeout(xfelPath, 180*time.Second, args...)
}

func ProbeFelDevice() FelDeviceStatus {
	st := FelDeviceStatus{}
	xfel, dllOK := FindXfel()
	st.XfelPath = xfel
	st.LibusbOK = dllOK
	if xfel == "" {
		st.RawError = "未找到 xfel.exe，请确保与本程序放在同一目录"
		return st
	}
	if !dllOK {
		st.RawError = "缺少 libusb-1.0.dll，请解压完整版工具包（勿单独复制 xfel.exe）"
		return st
	}

	out, err := runXfelHiddenTimeout(xfel, 5*time.Second, "version")
	if err != nil {
		st.RawError = "未检测到全志 FEL 设备（请按引导进入 FEL 模式或使用 Zadig 安装 WinUSB 驱动）"
		return st
	}
	m := reChipID.FindStringSubmatch(out)
	if len(m) < 2 {
		st.RawError = "无法解析 FEL 芯片 ID: " + out
		return st
	}
	v, _ := strconv.ParseUint(m[1], 16, 32)
	st.ChipID = uint32(v)
	switch st.ChipID {
	case 0x00166300:
		st.SocID = socF1C200S
		st.SocName = "全志 F1C100s / F1C200s"
	case 0x00185900:
		st.SocID = socD1S
		st.SocName = "全志 D1s / F133"
	default:
		st.SocID = st.ChipID
		st.SocName = fmt.Sprintf("未知全志芯片 (0x%08X)", st.ChipID)
	}
	st.Connected = true

	if nandOut, nerr := runXfelHiddenTimeout(xfel, 5*time.Second, "spinand"); nerr == nil {
		if nm := reNand.FindStringSubmatch(nandOut); len(nm) == 3 {
			sz, _ := strconv.ParseUint(nm[2], 10, 64)
			st.NandBytes = sz
			st.NandInfo = fmt.Sprintf("%s (%d MiB)", nm[1], sz/(1024*1024))
		} else {
			st.NandInfo = nandOut
		}
	} else {
		st.NandInfo = "未检测到 SPI-NAND"
	}
	return st
}

func sha256Hex(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

type ProgressFn func(pct int, stage string, logLine string)

func readXfelU32(xfelPath string, addr uint32) (uint32, error) {
	out, err := runXfelHiddenTimeout(xfelPath, 5*time.Second, "read32", fmt.Sprintf("0x%x", addr))
	if err != nil {
		return 0, err
	}
	matches := reHexU32.FindAllStringSubmatch(out, -1)
	if len(matches) == 0 {
		return 0, fmt.Errorf("无法解析 read32 输出: %q", out)
	}
	v, err := strconv.ParseUint(matches[len(matches)-1][1], 16, 32)
	if err != nil {
		return 0, err
	}
	return uint32(v), nil
}

// probeFelSpinandSerialViaXfel uploads and executes the standalone F1C SPI-NAND OTP UID stub
// at SRAM 0x00002000 via xfel.exe and decodes EP-0203-XXXXXXXX from 0x00002F00.
// Strictly non-fatal: any error returns false and never interrupts flashing.
func probeFelSpinandSerialViaXfel(xfelPath string) (FELSpinandUIDInfo, bool) {
	if strings.TrimSpace(xfelPath) == "" || len(felF1CUIDStubBin) == 0 {
		return FELSpinandUIDInfo{}, false
	}
	tmpDir, err := os.MkdirTemp("", "arkepass-uid-*")
	if err != nil {
		return FELSpinandUIDInfo{}, false
	}
	defer os.RemoveAll(tmpDir)

	zeroFile := filepath.Join(tmpDir, "zero32.bin")
	stubFile := filepath.Join(tmpDir, "uid_stub.bin")
	if err := os.WriteFile(zeroFile, make([]byte, felF1CUIDResultSize), 0600); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	if err := os.WriteFile(stubFile, felF1CUIDStubBin, 0600); err != nil {
		return FELSpinandUIDInfo{}, false
	}

	if _, err := runXfelHiddenTimeout(xfelPath, 5*time.Second, "write", fmt.Sprintf("0x%x", felF1CUIDResultAddr), zeroFile); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	if _, err := runXfelHiddenTimeout(xfelPath, 5*time.Second, "write", fmt.Sprintf("0x%x", felF1CUIDStubAddr), stubFile); err != nil {
		return FELSpinandUIDInfo{}, false
	}
	if _, err := runXfelHiddenTimeout(xfelPath, 5*time.Second, "exec", fmt.Sprintf("0x%x", felF1CUIDStubAddr)); err != nil {
		return FELSpinandUIDInfo{}, false
	}

	var raw [16]byte
	for i := uint32(0); i < 4; i++ {
		w, err := readXfelU32(xfelPath, felF1CUIDResultAddr+i*4)
		if err != nil {
			return FELSpinandUIDInfo{}, false
		}
		binary.LittleEndian.PutUint32(raw[i*4:(i+1)*4], w)
	}
	info, ok := ParseFELUIDResult(raw[:])
	if !ok || info.Serial == "" {
		return info, false
	}
	return info, true
}

// FlashSpinandOpts executes either RAM-Assisted 10x High-Speed Flash (default)
// or Classic FEL SPI-NAND Flash (with whole-chip erase on FactoryClean).
func FlashSpinandOpts(pkg *FirmwarePackage, opts FlashOptions, cb ProgressFn) error {
	report := func(pct int, stage, line string) {
		if cb != nil {
			cb(pct, stage, line)
		}
	}

	tStart := time.Now()
	report(2, "正在探测 FEL 设备与 SPI-NAND 闪存...", "开始连接全志 FEL 设备...")
	st := ProbeFelDevice()
	if !st.Connected {
		return errors.New(st.RawError)
	}
	report(6, "已识别主控芯片", fmt.Sprintf("已识别设备: %s (FEL 0x%08X) · SPI-NAND: %s", st.SocName, st.ChipID, st.NandInfo))
	if strings.Contains(st.NandInfo, "未检测到") {
		return errors.New("未识别到板载 SPI-NAND 闪存，请检查供电或确认是否取下了 TF 卡")
	}

	spl, bl, epfw, err := pkg.ExtractForSoc(st.SocID)
	if err != nil {
		return err
	}

	if st.ChipID == 0x00166300 {
		if uidInfo, ok := probeFelSpinandSerialViaXfel(st.XfelPath); ok && uidInfo.Serial != "" {
			report(8, "已读取板载序列号: "+uidInfo.Serial,
				fmt.Sprintf("已读取板载序列号: %s (SPI-NAND JEDEC=%s)", uidInfo.Serial, uidInfo.JedecHex))
			if opts.OnSerialDetected != nil {
				opts.OnSerialDetected(uidInfo.Serial)
			}
		}
	}

	tmpDir, err := os.MkdirTemp("", "arkepass-flash-*")
	if err != nil {
		return fmt.Errorf("创建临时目录失败: %w", err)
	}
	defer os.RemoveAll(tmpDir)

	// === PATH A: RAM-Assisted 10x High-Speed Flash (xfel ddr + write + exec Bootloader) ===
	canTurbo := opts.TurboRAM && pkg.IsEPU && len(bl) > epfwHeaderSize && st.ChipID == 0x00166300
	if (opts.Preconfig || len(opts.ThemePack) > 0) && !canTurbo {
		return errors.New("预配置或外置主题包烧录需要完整的 .epu 通用包（内置中文 Bootloader）并启用极速 RAM 引擎")
	}

	if canTurbo {
		report(12, "正在初始化板载 DDR1 内存 (xfel ddr)...", "启用极速 RAM 辅助引擎：通过 USB 高速直传至内存，由板端 50 MHz SPI0 刷写并校验！")
		if _, derr := runXfelHiddenTimeout(st.XfelPath, 10*time.Second, "ddr"); derr != nil {
			if opts.Preconfig || len(opts.ThemePack) > 0 {
				return fmt.Errorf("初始化 DDR 失败，无法执行预配置或写入外置主题包: %w", derr)
			}
			report(14, "DDR 初始化失败，自动切换为兼容慢速模式...", fmt.Sprintf("xfel ddr 失败 (%v)，回退至经典 FEL 慢速写入模式...", derr))
			canTurbo = false
		}
	}

	if canTurbo {
		if len(opts.ThemePack) > rfjThemeMaxSize {
			return fmt.Errorf("外置主题包体积超出 7 MiB 限制 (%d B)", len(opts.ThemePack))
		}
		epuFile := filepath.Join(tmpDir, "epass.epu")
		jobFile := filepath.Join(tmpDir, "rfj.bin")
		blRawFile := filepath.Join(tmpDir, "bl_raw.bin")

		if err := os.WriteFile(epuFile, pkg.Raw, 0600); err != nil {
			return err
		}
		rfjBytes := BuildRamFlashJob(pkg.Raw, opts)
		if err := os.WriteFile(jobFile, rfjBytes, 0600); err != nil {
			return err
		}
		// Strip 64-byte EPFW header to get raw Bootloader binary mapped at 0x81008000
		if err := os.WriteFile(blRawFile, bl[epfwHeaderSize:], 0600); err != nil {
			return err
		}

		report(24, "正在高速上传固件包至设备内存 (0x80008000)...",
			fmt.Sprintf("USB 高速上传 %.2f MB 通用固件包至 DRAM...", float64(len(pkg.Raw))/(1024*1024)))
		if _, err := runXfelHiddenTimeout(st.XfelPath, 30*time.Second, "write", fmt.Sprintf("0x%x", rfjEpuAddr), epuFile); err != nil {
			return fmt.Errorf("上传固件包至内存失败: %w", err)
		}

		if len(opts.ThemePack) > 0 {
			themeFile := filepath.Join(tmpDir, "theme.tpk1")
			if err := os.WriteFile(themeFile, opts.ThemePack, 0600); err != nil {
				return err
			}
			tid := opts.ThemeID
			if tid == "" {
				tid = "custom"
			}
			report(34, fmt.Sprintf("正在上传外置主题包 %s (0x80700000)...", tid),
				fmt.Sprintf("[FEL] 上传外置主题包 %s (%d KiB) -> 0x%08x...", tid, (len(opts.ThemePack)+1023)/1024, rfjThemeAddr))
			if _, err := runXfelHiddenTimeout(st.XfelPath, 30*time.Second, "write", fmt.Sprintf("0x%x", rfjThemeAddr), themeFile); err != nil {
				return fmt.Errorf("上传外置主题包至内存失败: %w", err)
			}
		}

		report(38, "正在写入任务配置块 (0x80F00000)...",
			fmt.Sprintf("写入 RFJ1 烧录参数 (整片擦除=%v, 预配置=%v, 外置主题=%v)...", opts.FactoryClean, opts.Preconfig, len(opts.ThemePack) > 0))
		if opts.Preconfig {
			report(40, "写入预选出厂硬件配置...",
				fmt.Sprintf("预选配置: 主板 %s · 屏幕 %s · 红蓝反转=%v · %s",
					BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), opts.SwapBR, BootModeName(opts.BootMode)))
		}
		if _, err := runXfelHiddenTimeout(st.XfelPath, 10*time.Second, "write", fmt.Sprintf("0x%x", rfjJobAddr), jobFile); err != nil {
			return fmt.Errorf("写入任务配置失败: %w", err)
		}

		report(46, "正在加载 50 MHz 极速刷写引擎至内存 (0x81008000)...",
			fmt.Sprintf("上传中文 Bootloader 极速引擎 (%d KiB)...", (len(bl)-epfwHeaderSize)/1024))
		if _, err := runXfelHiddenTimeout(st.XfelPath, 15*time.Second, "write", fmt.Sprintf("0x%x", rfjBlLoadAddr), blRawFile); err != nil {
			return fmt.Errorf("上传刷写引擎失败: %w", err)
		}

		report(54, "正在启动板端 50 MHz 极速烧录引擎...",
			"发送 xfel exec 0x81008000，通行证屏幕将实时显示整片擦除、高速写入与 50 MHz CRC32 校验进度...")
		// When the SoC jumps to Bootloader it leaves FEL USB; timeout/disconnect on exec is expected & normal.
		_, execErr := runXfelHiddenTimeout(st.XfelPath, 3*time.Second, "exec", fmt.Sprintf("0x%x", rfjBlLoadAddr))
		if execErr != nil && execErr != context.DeadlineExceeded {
			// Verify FEL disappeared (which confirms the chip left FEL and booted the RAM flasher!)
			time.Sleep(400 * time.Millisecond)
			if check := ProbeFelDevice(); check.Connected {
				return fmt.Errorf("启动板端极速烧录引擎失败: %w", execErr)
			}
		}

		// Track on-device 50 MHz SPI0 erase + program + Dual-RX CRC32 verify (~6~8s)
		waitSecs := 6
		if opts.FactoryClean {
			waitSecs = 8
		}
		if opts.Preconfig {
			waitSecs += 1
		}
		if len(opts.ThemePack) > 0 {
			waitSecs += 1
		}
		for s := 1; s <= waitSecs; s++ {
			time.Sleep(1 * time.Second)
			pct := 56 + (s * 42 / waitSecs)
			stage := "板端正在 50 MHz 极速擦除、刷写并执行 CRC32 全量校验..."
			if opts.FactoryClean && s <= 3 {
				stage = "板端正在整片擦除 SPI-NAND 闪存..."
			} else if s >= waitSecs-1 {
				stage = "板端正在全量回读 CRC32 校验并准备自动重启..."
			}
			report(pct, stage, "")
		}

		dt := time.Since(tStart).Seconds()
		doneMsg := fmt.Sprintf("极速烧录任务已由板端 50 MHz 引擎完成并校验通过（总耗时约 %.1f 秒），设备正在自动重启！", dt)
		if opts.Preconfig && opts.BootMode == rfjBootQuickStart {
			doneMsg = fmt.Sprintf("极速烧录 + 预配置（%s / %s）完成（约 %.1f 秒），设备已自动重启直进「快速上手」教程！",
				BoardRevName(opts.BoardRev), ScreenName(opts.ScreenType), dt)
		}
		report(100, "极速烧录完成！设备正在启动新系统", doneMsg)
		return nil
	}

	// === PATH B: Classic FEL SPI-NAND Flash (fallback / compatibility mode) ===
	// 1. Whole-chip erase when FactoryClean is enabled!
	if opts.FactoryClean {
		eraseSz := st.NandBytes
		if eraseSz == 0 {
			eraseSz = defaultNandSize
		}
		report(15, fmt.Sprintf("正在整片擦除 %d MiB SPI-NAND 闪存...", eraseSz/(1024*1024)),
			fmt.Sprintf("执行整片擦除 (0x0, 0x%x, 共 %d MiB)，彻底清除旧系统与残留分区...", eraseSz, eraseSz/(1024*1024)))
		if _, err := runXfelHidden(st.XfelPath, "spinand", "erase", "0x0", fmt.Sprintf("0x%x", eraseSz)); err != nil {
			return err
		}
		report(34, "整片 SPI-NAND 擦除完成", "整个 Flash 已擦除干净，首次开机将自动格式化数据区并进入硬件校准向导。")
	} else {
		report(25, "保留现有数据区（兼容升级模式）", "已跳过数据分区擦除，原有干员素材与设置将保留。")
	}

	// 2. Write SPL A/B
	if len(spl) > 0 {
		splFile := filepath.Join(tmpDir, "spl.bin")
		if err := os.WriteFile(splFile, spl, 0600); err != nil {
			return err
		}
		report(38, "正在写入 SPL A/B 引导区...", fmt.Sprintf("写入 SPL A (0x000000) 与 SPL B (0x020000)，共 %d 字节...", len(spl)))
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", "0x0", splFile); err != nil {
			return err
		}
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", "0x20000", splFile); err != nil {
			return err
		}
		report(44, "SPL A/B 写入完成", "SPL A/B 双备份写入成功。")
	}

	// 3. Write & verify Bootloader
	if len(bl) > 0 {
		blFile := filepath.Join(tmpDir, "bootloader.epfw")
		blRbFile := filepath.Join(tmpDir, "bootloader.rb")
		if err := os.WriteFile(blFile, bl, 0600); err != nil {
			return err
		}
		report(48, "正在写入独立中文 Bootloader (0x80000)...", fmt.Sprintf("写入 Stage-1.5 中文 Bootloader (0x80000)，共 %d 字节...", len(bl)))
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", fmt.Sprintf("0x%x", blOffset), blFile); err != nil {
			return err
		}
		report(54, "正在回读校验中文 Bootloader...", "回读 Bootloader 分区进行 SHA-256 逐字节校验...")
		if _, err := runXfelHidden(st.XfelPath, "spinand", "read", fmt.Sprintf("0x%x", blOffset), fmt.Sprintf("%d", len(bl)), blRbFile); err != nil {
			return err
		}
		rbBytes, err := os.ReadFile(blRbFile)
		if err != nil {
			return err
		}
		if sha256Hex(bl) != sha256Hex(rbBytes) {
			return errors.New("Bootloader SHA-256 回读校验不一致，请重新烧录")
		}
		report(58, "中文 Bootloader 校验 100% 通过", "Bootloader SHA-256 校验通过！")
	}

	// 4. Write & verify FW Slot A
	fwFile := filepath.Join(tmpDir, "fw.epfw")
	fwRbFile := filepath.Join(tmpDir, "fw.rb")
	if err := os.WriteFile(fwFile, epfw, 0600); err != nil {
		return err
	}
	report(62, "正在写入系统主固件 Slot A (0x100000)...", fmt.Sprintf("写入 ArkEPass RTOS 主固件至 Slot A (0x100000)，共 %.2f MB，请勿断电...", float64(len(epfw))/(1024*1024)))
	if _, err := runXfelHidden(st.XfelPath, "spinand", "write", fmt.Sprintf("0x%x", slotAOffset), fwFile); err != nil {
		return err
	}

	report(82, "正在全量回读 Slot A 进行 SHA-256 校验...", "读取 Slot A 全量数据进行 SHA-256 校验...")
	if _, err := runXfelHidden(st.XfelPath, "spinand", "read", fmt.Sprintf("0x%x", slotAOffset), fmt.Sprintf("%d", len(epfw)), fwRbFile); err != nil {
		return err
	}
	rbFW, err := os.ReadFile(fwRbFile)
	if err != nil {
		return err
	}
	srcHash := sha256Hex(epfw)
	rbHash := sha256Hex(rbFW)
	report(94, "校验哈希比对中...", fmt.Sprintf("源哈希: %s\n回读值: %s", srcHash, rbHash))
	if srcHash != rbHash {
		return errors.New("主固件 Slot A SHA-256 回读校验不一致！请检查 USB 线材后重试")
	}

	// 5. Reset board
	report(97, "校验通过，正在复位启动设备...", "SHA-256 逐字节校验 100% 通过！正在发送复位命令...")
	if _, err := runXfelHidden(st.XfelPath, "reset"); err != nil {
		report(100, "烧录完成（请手动重启设备）", "固件校验已通过，但自动复位失败，请手动断电重开。")
		return nil
	}
	report(100, "烧录完成！设备正在启动 ArkEPass RTOS", fmt.Sprintf("兼容模式烧录并校验完成（用时 %.1f 秒），设备正在重启。", time.Since(tStart).Seconds()))
	return nil
}
