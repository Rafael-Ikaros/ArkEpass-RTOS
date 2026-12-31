package core

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

const (
	genericRead         = 0x80000000
	genericWrite        = 0x40000000
	fileShareRead       = 0x00000001
	fileShareWrite      = 0x00000002
	openExisting        = 3
	fileFlagWriteThru   = 0x80000000
	fsctlLockVolume     = 0x00090018
	fsctlDismountVolume = 0x00090020
	ioctlUpdateProps    = 0x00070140
	tokenQuery          = 0x0008
	tokenElevationClass = 20
)

var (
	modKernel32 = syscall.NewLazyDLL("kernel32.dll")
	modAdvapi32 = syscall.NewLazyDLL("advapi32.dll")
	modShell32  = syscall.NewLazyDLL("shell32.dll")

	procCreateFileW         = modKernel32.NewProc("CreateFileW")
	procCloseHandle         = modKernel32.NewProc("CloseHandle")
	procReadFile            = modKernel32.NewProc("ReadFile")
	procWriteFile           = modKernel32.NewProc("WriteFile")
	procFlushFileBuffers    = modKernel32.NewProc("FlushFileBuffers")
	procSetFilePointerEx    = modKernel32.NewProc("SetFilePointerEx")
	procDeviceIoControl     = modKernel32.NewProc("DeviceIoControl")
	procGetCurrentProcess   = modKernel32.NewProc("GetCurrentProcess")
	procOpenProcessToken    = modAdvapi32.NewProc("OpenProcessToken")
	procGetTokenInformation = modAdvapi32.NewProc("GetTokenInformation")
	procShellExecuteW       = modShell32.NewProc("ShellExecuteW")
)

type USBDisk struct {
	Number       int      `json:"Number"`
	FriendlyName string   `json:"FriendlyName"`
	BusType      string   `json:"BusType"`
	Size         uint64   `json:"Size"`
	Letters      []string `json:"Letters"`
}

func (d USBDisk) Label() string {
	gb := float64(d.Size) / (1024 * 1024 * 1024)
	drv := "无盘符"
	if len(d.Letters) > 0 {
		drv = strings.Join(d.Letters, ":, ") + ":"
	}
	return fmt.Sprintf("磁盘 %d · %s (%.1f GB) [%s]", d.Number, strings.TrimSpace(d.FriendlyName), gb, drv)
}

func IsRunningAsAdmin() bool {
	hProc, _, _ := procGetCurrentProcess.Call()
	var hTok uintptr
	r, _, _ := procOpenProcessToken.Call(hProc, tokenQuery, uintptr(unsafe.Pointer(&hTok)))
	if r == 0 {
		return false
	}
	defer procCloseHandle.Call(hTok)
	var elev uint32
	var retLen uint32
	r, _, _ = procGetTokenInformation.Call(
		hTok, tokenElevationClass,
		uintptr(unsafe.Pointer(&elev)), unsafe.Sizeof(elev),
		uintptr(unsafe.Pointer(&retLen)),
	)
	return r != 0 && elev != 0
}

func ShellExecuteRunAs(exePath, args string) error {
	verb, _ := syscall.UTF16PtrFromString("runas")
	file, _ := syscall.UTF16PtrFromString(exePath)
	var params *uint16
	if args != "" {
		params, _ = syscall.UTF16PtrFromString(args)
	}
	r, _, _ := procShellExecuteW.Call(0, uintptr(unsafe.Pointer(verb)), uintptr(unsafe.Pointer(file)), uintptr(unsafe.Pointer(params)), 0, 1)
	if r <= 32 {
		return fmt.Errorf("提权启动被取消或失败 (code=%d)", r)
	}
	return nil
}

func ListUSBDisks() ([]USBDisk, error) {
	ps := `
$disks = Get-Disk | Where-Object { $_.BusType -eq 'USB' -and $_.Size -gt 0 -and $_.Size -le 549755813888 }
$out = @()
foreach ($d in $disks) {
  $parts = Get-Partition -DiskNumber $d.Number -ErrorAction SilentlyContinue | Where-Object { $_.DriveLetter }
  $lets = @()
  foreach ($p in $parts) { $lets += $p.DriveLetter.ToString() }
  $out += [PSCustomObject]@{
    Number = [int]$d.Number
    FriendlyName = [string]$d.FriendlyName
    BusType = [string]$d.BusType
    Size = [uint64]$d.Size
    Letters = $lets
  }
}
if ($out.Count -eq 0) { '[]' } else { ConvertTo-Json -InputObject @($out) -Compress }
`
	cmd := exec.Command("powershell", "-NoProfile", "-Command", ps)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000}
	out, err := cmd.CombinedOutput()
	if err != nil {
		return nil, fmt.Errorf("枚举 USB 磁盘失败: %s", strings.TrimSpace(string(out)))
	}
	txt := strings.TrimSpace(string(out))
	if txt == "" || txt == "null" {
		return nil, nil
	}
	var disks []USBDisk
	if err := json.Unmarshal([]byte(txt), &disks); err != nil {
		// Handle single object fallback
		var one USBDisk
		if err2 := json.Unmarshal([]byte(txt), &one); err2 == nil {
			return []USBDisk{one}, nil
		}
		return nil, fmt.Errorf("解析磁盘列表失败: %w", err)
	}
	return disks, nil
}

func openRawHandle(path string, flags uint32) (uintptr, error) {
	p, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return 0, err
	}
	h, _, e := procCreateFileW.Call(
		uintptr(unsafe.Pointer(p)),
		genericRead|genericWrite,
		fileShareRead|fileShareWrite,
		0,
		openExisting,
		uintptr(flags),
		0,
	)
	if h == ^uintptr(0) || h == 0 {
		return 0, fmt.Errorf("打开设备 %s 失败 (%v)", path, e)
	}
	return h, nil
}

func devIoctl(h uintptr, code uint32) bool {
	var ret uint32
	r, _, _ := procDeviceIoControl.Call(h, uintptr(code), 0, 0, 0, 0, uintptr(unsafe.Pointer(&ret)), 0)
	return r != 0
}

type winDiskWriteSeeker struct {
	h uintptr
}

func (w *winDiskWriteSeeker) Seek(offset int64, whence int) (int64, error) {
	var method uint32
	switch whence {
	case io.SeekStart:
		method = 0 // FILE_BEGIN
	case io.SeekCurrent:
		method = 1 // FILE_CURRENT
	case io.SeekEnd:
		method = 2 // FILE_END
	default:
		return 0, errors.New("invalid seek whence")
	}
	var newPos int64
	r, _, e := procSetFilePointerEx.Call(w.h, uintptr(offset), uintptr(unsafe.Pointer(&newPos)), uintptr(method))
	if r == 0 {
		return 0, fmt.Errorf("SetFilePointerEx(%d) failed: %v", offset, e)
	}
	return newPos, nil
}

func (w *winDiskWriteSeeker) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	var bw uint32
	r, _, e := procWriteFile.Call(w.h, uintptr(unsafe.Pointer(&p[0])), uintptr(len(p)), uintptr(unsafe.Pointer(&bw)), 0)
	if r == 0 || int(bw) != len(p) {
		return int(bw), fmt.Errorf("WriteFile(%d B) failed: %v", len(p), e)
	}
	return int(bw), nil
}

func WriteSDImageToDisk(img *SDImageInfo, disk USBDisk, cb ProgressFn) error {
	report := func(pct int, stage, line string) {
		if cb != nil {
			cb(pct, stage, line)
		}
	}
	if disk.BusType != "USB" || disk.Size > 512*1024*1024*1024 {
		return errors.New("安全保护拦截：仅允许写入容量 ≤ 512 GB 的 USB 可移动读卡器磁盘")
	}
	if !IsRunningAsAdmin() {
		return errors.New("写入物理 TF 卡需要管理员权限，请点击提权重启按钮后重试")
	}

	// Open source stream (raw .img or streaming .img inside .zip)
	var src io.Reader
	var closers []io.Closer
	defer func() {
		for i := len(closers) - 1; i >= 0; i-- {
			_ = closers[i].Close()
		}
	}()

	if len(img.EmbeddedZip) > 0 {
		zr, err := zip.NewReader(bytes.NewReader(img.EmbeddedZip), int64(len(img.EmbeddedZip)))
		if err != nil {
			return err
		}
		var tf *zip.File
		for _, f := range zr.File {
			if f.Name == img.ZipEntry {
				tf = f
				break
			}
		}
		if tf == nil {
			return errors.New("内置 ZIP 镜像包内找不到对应镜像条目")
		}
		rc, err := tf.Open()
		if err != nil {
			return err
		}
		closers = append(closers, rc)
		src = rc
	} else if img.IsZip {
		zr, err := zip.OpenReader(img.Path)
		if err != nil {
			return err
		}
		closers = append(closers, zr)
		var tf *zip.File
		for _, f := range zr.File {
			if f.Name == img.ZipEntry {
				tf = f
				break
			}
		}
		if tf == nil {
			return errors.New("ZIP 压缩包内找不到对应镜像条目")
		}
		rc, err := tf.Open()
		if err != nil {
			return err
		}
		closers = append(closers, rc)
		src = rc
	} else {
		f, err := os.Open(img.Path)
		if err != nil {
			return err
		}
		closers = append(closers, f)
		src = f
	}

	report(3, "正在锁定并卸载 TF 卡旧卷...", fmt.Sprintf("目标磁盘: %s", disk.Label()))
	var volHandles []uintptr
	defer func() {
		for _, vh := range volHandles {
			procCloseHandle.Call(vh)
		}
	}()
	for _, letter := range disk.Letters {
		vh, err := openRawHandle(fmt.Sprintf(`\\.\%s:`, letter), 0)
		if err == nil {
			volHandles = append(volHandles, vh)
			lck := devIoctl(vh, fsctlLockVolume)
			dsm := devIoctl(vh, fsctlDismountVolume)
			report(5, "正在解除卷占用...", fmt.Sprintf("卷 %s: 锁定=%v 卸载=%v", letter, lck, dsm))
		}
	}

	dh, err := openRawHandle(fmt.Sprintf(`\\.\PhysicalDrive%d`, disk.Number), fileFlagWriteThru)
	if err != nil {
		return err
	}
	defer procCloseHandle.Call(dh)

	const chunkSz = 1024 * 1024
	buf := make([]byte, chunkSz)
	var origMBR [epassSDSectorSize]byte
	haveMBR := false
	srcHasher := sha256.New()
	var written int64
	t0 := time.Now()

	report(8, "正在写入 TF 卡系统镜像...", fmt.Sprintf("开始写入 %.1f MB（含 SPL + 中文 Bootloader + RTOS + FAT32）...", float64(img.SizeBytes)/(1024*1024)))
	for written < img.SizeBytes {
		want := int64(chunkSz)
		if img.SizeBytes-written < want {
			want = img.SizeBytes - written
		}
		n, err := io.ReadFull(src, buf[:want])
		if err != nil && !errors.Is(err, io.EOF) && !errors.Is(err, io.ErrUnexpectedEOF) {
			return fmt.Errorf("读取镜像失败: %w", err)
		}
		if n == 0 {
			break
		}
		if !haveMBR && written == 0 && n >= epassSDSectorSize {
			copy(origMBR[:], buf[:epassSDSectorSize])
			haveMBR = true
		}
		// Pad final block to 512-byte sector boundary if needed
		writeLen := (n + 511) &^ 511
		for i := n; i < writeLen; i++ {
			buf[i] = 0
		}
		srcHasher.Write(buf[:n])
		var bw uint32
		r, _, e := procWriteFile.Call(dh, uintptr(unsafe.Pointer(&buf[0])), uintptr(writeLen), uintptr(unsafe.Pointer(&bw)), 0)
		if r == 0 || int(bw) != writeLen {
			return fmt.Errorf("写入磁盘偏移 %d 失败 (%v)", written, e)
		}
		written += int64(n)
		pct := 8 + int(written*52/img.SizeBytes)
		spd := float64(written) / (1024 * 1024) / maxFloat(time.Since(t0).Seconds(), 0.1)
		report(pct, fmt.Sprintf("正在写入 TF 卡... %.1f / %.1f MB (%.1f MB/s)",
			float64(written)/(1024*1024), float64(img.SizeBytes)/(1024*1024), spd), "")
	}
	procFlushFileBuffers.Call(dh)
	srcSha := hex.EncodeToString(srcHasher.Sum(nil))
	report(62, "写入完成，开始全量回读 SHA-256 校验...", fmt.Sprintf("写入完成 (%.1f s)，源 SHA-256: %s", time.Since(t0).Seconds(), srcSha))

	// Seek back to 0 and read back full image for SHA-256 check
	var newPos int64
	procSetFilePointerEx.Call(dh, 0, uintptr(unsafe.Pointer(&newPos)), 0)
	rbHasher := sha256.New()
	var verified int64
	for verified < written {
		want := int64(chunkSz)
		if written-verified < want {
			want = written - verified
		}
		readLen := (want + 511) &^ 511
		var br uint32
		r, _, e := procReadFile.Call(dh, uintptr(unsafe.Pointer(&buf[0])), uintptr(readLen), uintptr(unsafe.Pointer(&br)), 0)
		if r == 0 || int64(br) < want {
			return fmt.Errorf("回读校验失败 (%v)", e)
		}
		rbHasher.Write(buf[:want])
		verified += want
		pct := 62 + int(verified*35/written)
		report(pct, fmt.Sprintf("正在回读校验... %.1f / %.1f MB",
			float64(verified)/(1024*1024), float64(written)/(1024*1024)), "")
	}
	rbSha := hex.EncodeToString(rbHasher.Sum(nil))
	report(96, "比对校验哈希...", fmt.Sprintf("回读 SHA-256: %s", rbSha))
	if rbSha != srcSha {
		return errors.New("TF 卡回读 SHA-256 不一致！请更换读卡器或 TF 卡后重试")
	}

	diskWriter := &winDiskWriteSeeker{h: dh}
	if wiped, werr := WipeGPTBackupTail(diskWriter, disk.Size, uint64(img.SizeBytes)); werr != nil {
		report(97, "清理旧 GPT 尾部备份表失败（已跳过）", fmt.Sprintf("[警告] 清理磁盘末尾 GPT 备份扇区失败: %v", werr))
	} else if wiped {
		report(97, "已清理旧卡末尾 GPT 备份分区表...", "已清零磁盘末尾 33 个扇区（16.5 KiB）旧 GPT 备份表。")
	}

	expanded := false
	if haveMBR {
		plan, ok, perr := BuildSDExpandPlan(origMBR[:], disk.Size, epassSDExpandSerial)
		if perr != nil {
			return fmt.Errorf("计算全盘 FAT32 扩容几何失败: %w", perr)
		}
		if ok && plan != nil {
			report(98, fmt.Sprintf("正在整合扩容整卡 FAT32 (%.1f GB)...", float64(plan.PartSectors)*512/(1024*1024*1024)),
				fmt.Sprintf("按整卡容量扩容分区 1 (LBA %d 起共 %d 扇区, SPC=%d, FAT=%d 扇区)，LBA 0..24575 引导区保持零改动...",
					plan.StartLBA, plan.PartSectors, plan.SectorsPerCluster, plan.FATSectors))
			if err := ApplySDExpandPlan(diskWriter, plan, chunkSz); err != nil {
				return fmt.Errorf("整合扩容全盘 FAT32 失败: %w", err)
			}
			expanded = true
		}
	}

	procFlushFileBuffers.Call(dh)
	devIoctl(dh, ioctlUpdateProps)
	if expanded {
		report(100, "TF 卡制作完成！已自动整合扩容为整卡 FAT32 容量，可直接拷入素材与应用",
			"100% SHA-256 回读校验通过并已完成全卡 FAT32 扩容！可直接拷入素材/应用或插入通行证上电启动。")
	} else {
		report(100, "TF 卡制作完成！插入通行证上电即可启动",
			"100% SHA-256 回读校验通过！可安全拔出 TF 卡插入通行证上电启动。")
	}
	return nil
}

func maxFloat(a, b float64) float64 {
	if a > b {
		return a
	}
	return b
}
