package main

import (
	"crypto/sha256"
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
)

const (
	bootctrlAOffset = 0x040000
	blOffset        = 0x080000
	slotAOffset     = 0x100000
	dataStartOffset = 0x1100000
	dataEraseLen    = 0x6f00000
)

type FelDeviceStatus struct {
	Connected bool
	XfelPath  string
	LibusbOK  bool
	ChipID    uint32
	SocID     uint32
	SocName   string
	NandInfo  string
	RawError  string
}

var (
	reChipID = regexp.MustCompile(`ID=0x([0-9a-fA-F]{8})`)
	reNand   = regexp.MustCompile(`Found spi nand flash '([^']+)' with (\d+) bytes`)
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

func runXfelHidden(xfelPath string, args ...string) (string, error) {
	cmd := exec.Command(xfelPath, args...)
	cmd.Dir = filepath.Dir(xfelPath)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000}
	out, err := cmd.CombinedOutput()
	txt := strings.TrimSpace(string(out))
	if err != nil {
		if txt == "" {
			return "", fmt.Errorf("xfel %s 执行失败: %w", strings.Join(args, " "), err)
		}
		return txt, fmt.Errorf("xfel %s 执行失败: %s", strings.Join(args, " "), txt)
	}
	return txt, nil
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

	out, err := runXfelHidden(xfel, "version")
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

	nandOut, nandErr := runXfelHidden(xfel, "spinand")
	if nandErr == nil {
		if nm := reNand.FindStringSubmatch(nandOut); len(nm) == 3 {
			bytesVal, _ := strconv.ParseUint(nm[2], 10, 64)
			st.NandInfo = fmt.Sprintf("%s (%d MiB)", nm[1], bytesVal/(1024*1024))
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

func FlashSpinand(pkg *FirmwarePackage, factoryClean bool, cb ProgressFn) error {
	report := func(pct int, stage, line string) {
		if cb != nil {
			cb(pct, stage, line)
		}
	}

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

	tmpDir, err := os.MkdirTemp("", "arkepass-flash-*")
	if err != nil {
		return fmt.Errorf("创建临时目录失败: %w", err)
	}
	defer os.RemoveAll(tmpDir)

	// 1. Write SPL A/B
	if len(spl) > 0 {
		splFile := filepath.Join(tmpDir, "spl.bin")
		if err := os.WriteFile(splFile, spl, 0600); err != nil {
			return err
		}
		report(12, "正在写入 SPL A/B 引导区...", fmt.Sprintf("写入 SPL A (0x000000) 与 SPL B (0x020000)，共 %d 字节...", len(spl)))
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", "0x0", splFile); err != nil {
			return err
		}
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", "0x20000", splFile); err != nil {
			return err
		}
		report(18, "SPL A/B 写入完成", "SPL A/B 双备份写入成功。")
	}

	// 2. Factory clean erase
	if factoryClean {
		report(22, "正在清空旧配置与数据分区（首次全新烧录）...", "擦除 bootctrl A/B (0x40000, 256 KiB)...")
		if _, err := runXfelHidden(st.XfelPath, "spinand", "erase", fmt.Sprintf("0x%x", bootctrlAOffset), "0x40000"); err != nil {
			return err
		}
		report(28, "正在全量擦除 111 MiB SPI-NAND 数据区...", "擦除数据分区 (0x1100000, 0x6f00000)，预计耗时 8~15 秒...")
		if _, err := runXfelHidden(st.XfelPath, "spinand", "erase", fmt.Sprintf("0x%x", dataStartOffset), fmt.Sprintf("0x%x", dataEraseLen)); err != nil {
			return err
		}
		report(40, "旧数据区擦除完成", "数据区擦除完成，首次开机将自动格式化为干净的 FAT 卷并进入硬件校准向导。")
	} else {
		report(35, "保留现有数据区（升级模式）", "已跳过数据分区擦除，原有干员素材与设置将保留。")
	}

	// 3. Write & verify Bootloader
	if len(bl) > 0 {
		blFile := filepath.Join(tmpDir, "bootloader.epfw")
		blRbFile := filepath.Join(tmpDir, "bootloader.rb")
		if err := os.WriteFile(blFile, bl, 0600); err != nil {
			return err
		}
		report(45, "正在写入独立中文 Bootloader (0x80000)...", fmt.Sprintf("写入 Stage-1.5 中文 Bootloader (0x80000)，共 %d 字节...", len(bl)))
		if _, err := runXfelHidden(st.XfelPath, "spinand", "write", fmt.Sprintf("0x%x", blOffset), blFile); err != nil {
			return err
		}
		report(52, "正在回读校验中文 Bootloader...", "回读 Bootloader 分区进行 SHA-256 逐字节校验...")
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
	report(62, "正在写入系统主固件 Slot A (0x100000)...", fmt.Sprintf("写入 FreeRTOS Next 主固件至 Slot A (0x100000)，共 %.2f MB，请勿断电...", float64(len(epfw))/(1024*1024)))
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
	report(100, "烧录完成！设备正在启动 ArkEPass FreeRTOS Next", "全部流程完成，设备已自动重启进入新系统。")
	return nil
}
