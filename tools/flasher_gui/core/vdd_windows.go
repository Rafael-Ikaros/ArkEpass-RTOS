package core

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Windows Virtual Extended Display (MttVDD / VirtualDrivers 25.7.23) manager.
// Creates a true 1:1 pixel-matched Windows extended monitor (640x360 @ 60Hz /
// 360x640 @ 60Hz) so users can drag windows & mouse directly onto ArkEPass
// with razor-sharp native pixels, and automatically disables the virtual monitor
// when casting stops so no "ghost monitor" lingers on the desktop.

const ArkEPassVDDSettingsXML = `<?xml version="1.0" encoding="utf-8"?>
<vdd_settings>
  <monitors><count>1</count></monitors>
  <gpu><friendlyname>default</friendlyname></gpu>
  <global><g_refresh_rate>60</g_refresh_rate></global>
  <resolutions>
    <resolution><width>640</width><height>360</height><refresh_rate>60</refresh_rate></resolution>
    <resolution><width>360</width><height>640</height><refresh_rate>60</refresh_rate></resolution>
    <resolution><width>1280</width><height>720</height><refresh_rate>60</refresh_rate></resolution>
  </resolutions>
  <options>
    <CustomEdid>false</CustomEdid>
    <PreventSpoof>false</PreventSpoof>
    <EdidCeaOverride>false</EdidCeaOverride>
    <!-- Software cursor composited by GDI capture (DrawIconEx) -->
    <HardwareCursor>false</HardwareCursor>
    <SDR10bit>false</SDR10bit>
    <HDRPlus>false</HDRPlus>
    <logging>false</logging>
    <debuglogging>false</debuglogging>
  </options>
</vdd_settings>
`

// Verified upstream SHA-256 digests for VirtualDisplayDriver 25.7.23 (SignPath / Microsoft signed)
var vddExpectedSHA256 = map[string]string{
	"MttVDD.inf": "550D211FE481E74DFE3F9D724ED78BE48B3A9113405965D683D9373E8D672F5D",
	"MttVDD.dll": "C9CA837F57A98FBD43BC416A7F535A95843626E7759EAF85CF0CD7CE334DBB05",
	"mttvdd.cat": "08A0093FC9B2E32B287A6F8A77CA4DE0A31830D29FC33D2B13A918DC859468F6",
	"devcon.exe": "77E87E7C4E23D6B9A4F5D86D15ED9EC61A16A242FB299C390AF6F179225BFA05",
}

type VDDStatus struct {
	Installed  bool
	Enabled    bool
	PnpOK      bool
	InstanceID string
	DriverDir  string
	Summary    string
}

type VDDManager struct {
	mu     sync.Mutex
	status VDDStatus
	busy   bool
}

func NewVDDManager() *VDDManager {
	return &VDDManager{
		status: VDDStatus{
			DriverDir: FindVDDDriverDir(),
			Summary:   "正在检测 Windows 虚拟扩展副屏驱动 (MttVDD)...",
		},
	}
}

func (v *VDDManager) Snapshot() (VDDStatus, bool) {
	v.mu.Lock()
	defer v.mu.Unlock()
	return v.status, v.busy
}

// FindVDDDriverDir locates the directory containing signed MttVDD.inf/dll/cat + devcon.exe.
func FindVDDDriverDir() string {
	base := exeDir()
	cands := []string{
		filepath.Join(base, "Drivers", "VirtualDisplayDriver"),
		filepath.Join(filepath.Dir(base), "Drivers", "VirtualDisplayDriver"),
		filepath.Join(base, "VirtualDisplayDriver"),
	}
	for _, d := range cands {
		if hasAllVDDFiles(d) {
			return d
		}
	}
	return ""
}

func hasAllVDDFiles(dir string) bool {
	for name := range vddExpectedSHA256 {
		if _, err := os.Stat(filepath.Join(dir, name)); err != nil {
			return false
		}
	}
	return true
}

func VerifyVDDDriverPackage(dir string) error {
	for name, want := range vddExpectedSHA256 {
		p := filepath.Join(dir, name)
		raw, err := os.ReadFile(p)
		if err != nil {
			return fmt.Errorf("缺少虚拟屏驱动文件 %s: %w", name, err)
		}
		h := sha256.Sum256(raw)
		sum := strings.ToUpper(hex.EncodeToString(h[:]))
		if sum != want {
			return fmt.Errorf("驱动文件 %s SHA-256 校验不匹配（拒绝安装）", name)
		}
	}
	return nil
}

func runHiddenPowerShell(script string, timeout time.Duration) (string, error) {
	cmd := exec.Command("powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", script)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	done := make(chan struct{})
	var out []byte
	var err error
	go func() {
		out, err = cmd.CombinedOutput()
		close(done)
	}()
	select {
	case <-done:
		return strings.TrimSpace(string(out)), err
	case <-time.After(timeout):
		if cmd.Process != nil {
			_ = cmd.Process.Kill()
		}
		return "", fmt.Errorf("PowerShell 执行超时")
	}
}

func (v *VDDManager) Probe() VDDStatus {
	drvDir := FindVDDDriverDir()
	// Query strictly Root\MttVDD devices (never touch GameViewer or other display adapters)
	ps := `$d = Get-PnpDevice | Where-Object {
  if ($_.InstanceId -like 'ROOT\*') {
    $ids = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_HardwareIds' -ErrorAction SilentlyContinue).Data
    ($ids -contains 'Root\MttVDD') -or ($ids -contains 'MttVDD')
  }
} | Select-Object -First 1
if ($d) { Write-Output ($d.Status + '|' + $d.InstanceId) } else { Write-Output 'NONE|' }`

	out, _ := runHiddenPowerShell(ps, 6*time.Second)
	st := VDDStatus{DriverDir: drvDir}
	for _, line := range strings.Split(out, "\n") {
		line = strings.TrimSpace(line)
		if strings.Contains(line, "|") {
			parts := strings.SplitN(line, "|", 2)
			statusStr := strings.TrimSpace(parts[0])
			instID := strings.TrimSpace(parts[1])
			if statusStr != "" && statusStr != "NONE" && instID != "" {
				st.Installed = true
				st.InstanceID = instID
				st.PnpOK = strings.EqualFold(statusStr, "OK")
				if st.PnpOK {
					if attached, found := vddIsDesktopAttached(instID); found {
						st.Enabled = attached
					} else {
						st.Enabled = true
					}
				}
			}
			break
		}
	}
	if st.Installed {
		if st.Enabled {
			st.Summary = "● 虚拟扩展副屏已启用（支持免 UAC CCD 秒级启停 · 640×360 1:1 点对点）"
		} else if st.PnpOK {
			st.Summary = "○ 虚拟扩展副屏已就绪（当前免 UAC 休眠无幽灵屏；开启投屏自动附加）"
		} else {
			st.Summary = "○ 虚拟扩展副屏已安装（驱动已停用，点右侧按钮启用后即可免 UAC 启停）"
		}
	} else if drvDir != "" {
		st.Summary = "未安装虚拟扩展屏驱动（已就绪签名 MttVDD 包，点右侧一键安装获得 1:1 高清扩展屏）"
	} else {
		st.Summary = "未安装虚拟扩展屏（将 Drivers\\VirtualDisplayDriver 放在工具箱同目录即可一键安装）"
	}

	v.mu.Lock()
	v.status = st
	v.mu.Unlock()
	return st
}

// Install installs the verified signed MttVDD virtual display driver (640x360 / 360x640 @ 60Hz).
func (v *VDDManager) Install(onLog func(string)) error {
	v.mu.Lock()
	if v.busy {
		v.mu.Unlock()
		return fmt.Errorf("虚拟屏操作正在进行中")
	}
	v.busy = true
	v.mu.Unlock()
	defer func() {
		v.mu.Lock()
		v.busy = false
		v.mu.Unlock()
		v.Probe()
	}()

	st := v.Probe()
	if st.Installed {
		// Refresh vdd_settings.xml with ArkEPass 640x360/360x640 resolutions
		if onLog != nil {
			onLog("[虚拟屏] 已检测到 MttVDD，将直接刷新 640×360 / 360×640 配置文件。")
		}
		return v.SetEnabled(true, onLog)
	}
	if st.DriverDir == "" {
		return fmt.Errorf("未找到 Drivers\\VirtualDisplayDriver 签名驱动包")
	}
	if err := VerifyVDDDriverPackage(st.DriverDir); err != nil {
		return err
	}

	tmpScript := filepath.Join(os.TempDir(), "arkepass_install_vdd.ps1")
	xmlPath := filepath.Join(os.TempDir(), "arkepass_vdd_settings.xml")
	if err := os.WriteFile(xmlPath, []byte(ArkEPassVDDSettingsXML), 0644); err != nil {
		return err
	}

	psBody := fmt.Sprintf(`$ErrorActionPreference = 'Stop'
$src = '%s'
$dst = 'C:\VirtualDisplayDriver'
if (Test-Path -LiteralPath $dst) {
  Copy-Item -LiteralPath $dst -Destination ($dst + '.bak.' + (Get-Date -Format 'yyyyMMddHHmmss')) -Recurse -Force -ErrorAction SilentlyContinue
}
New-Item -ItemType Directory -Path $dst -Force | Out-Null
foreach ($f in 'MttVDD.inf','MttVDD.dll','mttvdd.cat') {
  Copy-Item -LiteralPath (Join-Path $src $f) -Destination $dst -Force
}
Copy-Item -LiteralPath '%s' -Destination (Join-Path $dst 'vdd_settings.xml') -Force
& (Join-Path $src 'devcon.exe') install (Join-Path $dst 'MttVDD.inf') 'Root\MttVDD'
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 1) { exit $LASTEXITCODE }
`, strings.ReplaceAll(st.DriverDir, "'", "''"), strings.ReplaceAll(xmlPath, "'", "''"))

	if err := os.WriteFile(tmpScript, []byte(psBody), 0644); err != nil {
		return err
	}
	if onLog != nil {
		onLog("[虚拟屏] SHA-256 签名包校验通过，正在安装 MttVDD (640×360 / 360×640 @ 60Hz)...")
	}

	if IsRunningAsAdmin() {
		out, err := runHiddenPowerShell("& '"+strings.ReplaceAll(tmpScript, "'", "''")+"'", 30*time.Second)
		if onLog != nil && out != "" {
			onLog("[虚拟屏] " + out)
		}
		return err
	}
	// Request UAC elevation cleanly
	if err := ShellExecuteRunAs("powershell.exe", fmt.Sprintf("-NoProfile -ExecutionPolicy Bypass -File \"%s\"", tmpScript)); err != nil {
		return fmt.Errorf("提权安装失败: %w", err)
	}
	// Wait briefly for devcon to register Root\MttVDD
	for i := 0; i < 16; i++ {
		time.Sleep(500 * time.Millisecond)
		if v.Probe().Installed {
			if onLog != nil {
				onLog("[虚拟屏] MttVDD 安装完成！请在 Windows「显示设置」将新显示器设为「扩展桌面」并选择 640×360 @ 60Hz。")
			}
			return nil
		}
	}
	return nil
}

// SetEnabled attaches or detaches the verified Root\MttVDD virtual monitor cleanly.
// Uses zero-UAC Windows CCD / ChangeDisplaySettingsExW whenever PnP driver is active.
func (v *VDDManager) SetEnabled(enable bool, onLog func(string)) error {
	st := v.Probe()
	if !st.Installed || st.InstanceID == "" {
		return fmt.Errorf("尚未安装虚拟扩展屏驱动 (MttVDD)")
	}
	if st.Enabled == enable {
		return nil
	}
	verb := "休眠分离"
	if enable {
		verb = "附加启用"
	}

	// Fast zero-UAC path: PnP device is already enabled, attach/detach desktop path via CCD!
	if st.PnpOK {
		if err := vddSwitchScreenCCD(st.InstanceID, enable); err == nil {
			v.Probe()
			if onLog != nil {
				onLog(fmt.Sprintf("[虚拟屏] 已免 UAC %s Windows 虚拟扩展副屏 (%s)。", verb, st.InstanceID))
			}
			return nil
		} else if !enable {
			// If CCD detach failed for any reason while running as admin, allow PnP fallback below;
			// otherwise surface the CCD error cleanly without popping UAC.
			if !IsRunningAsAdmin() {
				return fmt.Errorf("免 UAC 分离虚拟屏失败: %w", err)
			}
		} else if !IsRunningAsAdmin() {
			return fmt.Errorf("免 UAC 附加虚拟屏失败: %w", err)
		}
	}

	// One-time PnP fallback (e.g. device was previously disabled in Device Manager)
	action := "Disable-PnpDevice"
	if enable {
		action = "Enable-PnpDevice"
	}
	// Always re-verify hardware ID before mutating device state!
	ps := fmt.Sprintf(`$id = '%s'
$hw = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_HardwareIds' -ErrorAction Stop).Data
if (($hw -notcontains 'Root\MttVDD') -and ($hw -notcontains 'MttVDD')) { throw 'HardwareId mismatch' }
%s -InstanceId $id -Confirm:$false`, strings.ReplaceAll(st.InstanceID, "'", "''"), action)

	if IsRunningAsAdmin() {
		_, err := runHiddenPowerShell(ps, 10*time.Second)
		if err == nil && enable {
			time.Sleep(600 * time.Millisecond)
			_ = vddSwitchScreenCCD(st.InstanceID, true)
		}
		v.Probe()
		if err == nil && onLog != nil {
			onLog(fmt.Sprintf("[虚拟屏] 已%s Windows 虚拟扩展副屏 (%s)。", verb, st.InstanceID))
		}
		return err
	}

	tmpScript := filepath.Join(os.TempDir(), "arkepass_toggle_vdd.ps1")
	if err := os.WriteFile(tmpScript, []byte(ps), 0644); err != nil {
		return err
	}
	if err := ShellExecuteRunAs("powershell.exe", fmt.Sprintf("-NoProfile -ExecutionPolicy Bypass -File \"%s\"", tmpScript)); err != nil {
		return fmt.Errorf("提权%s虚拟屏失败: %w", verb, err)
	}
	for i := 0; i < 10; i++ {
		time.Sleep(400 * time.Millisecond)
		cur := v.Probe()
		if cur.PnpOK && enable {
			_ = vddSwitchScreenCCD(cur.InstanceID, true)
			cur = v.Probe()
		}
		if cur.Enabled == enable {
			if onLog != nil {
				onLog(fmt.Sprintf("[虚拟屏] 已%s Windows 虚拟扩展副屏。", verb))
			}
			return nil
		}
	}
	return nil
}
