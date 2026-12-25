package core

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

// Build-time version metadata injected via:
//   -ldflags "-X main.AppVersion=v1.3.0 -X main.AppCommit=abcdef1 -X main.AppBuildDate=2026-12-25"
var (
	AppVersion   = "v1.3.0-dev"
	AppCommit    = ""
	AppBuildDate = ""
)

const DefaultGitHubRepo = "Rafael-Ikaros/ArkEpass-RTOS"

// DisplayAppVersion returns a clean human-readable toolbox version label.
func DisplayAppVersion() string {
	v := strings.TrimSpace(AppVersion)
	if v == "" {
		return "dev"
	}
	if sv := ParseSemVer(v); sv.Valid {
		return sv.Canonical()
	}
	return v
}

// SemVer holds a parsed semantic version extracted from a release tag or firmware tag.
type SemVer struct {
	Major int
	Minor int
	Patch int
	Pre   string
	Valid bool
	Raw   string
}

var reSemVer = regexp.MustCompile(`v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z][0-9A-Za-z.-]*))?`)

// editionSuffixes are variant/edition tags rather than SemVer pre-release identifiers.
func isEditionSuffix(pre string) bool {
	low := strings.ToLower(strings.TrimSpace(pre))
	switch low {
	case "std", "standard", "lite", "full", "bigscreen":
		return true
	default:
		return false
	}
}

// ParseSemVer extracts the first X.Y.Z[-pre] semantic version from strings like:
//   "v1.2.0", "1.2.1", "ArkEPass-RTOS-v1.2.0", "ArkEPass-Lite-v1.2.0", "v1.1.0-std", "v1.2.0-dev"
func ParseSemVer(raw string) SemVer {
	s := strings.TrimSpace(raw)
	m := reSemVer.FindStringSubmatch(s)
	if len(m) < 4 {
		return SemVer{Raw: s}
	}
	maj, err1 := strconv.Atoi(m[1])
	min, err2 := strconv.Atoi(m[2])
	pat, err3 := strconv.Atoi(m[3])
	if err1 != nil || err2 != nil || err3 != nil {
		return SemVer{Raw: s}
	}
	pre := ""
	if len(m) >= 5 && m[4] != "" && !isEditionSuffix(m[4]) {
		pre = m[4]
	}
	return SemVer{
		Major: maj,
		Minor: min,
		Patch: pat,
		Pre:   pre,
		Valid: true,
		Raw:   s,
	}
}

// Canonical formats a valid SemVer as "vX.Y.Z" or "vX.Y.Z-pre".
func (v SemVer) Canonical() string {
	if !v.Valid {
		return strings.TrimSpace(v.Raw)
	}
	base := fmt.Sprintf("v%d.%d.%d", v.Major, v.Minor, v.Patch)
	if v.Pre != "" {
		return base + "-" + v.Pre
	}
	return base
}

// CompareSemVer compares two version strings.
// Returns -1 if a < b, 0 if equal (or incomparable), 1 if a > b.
func CompareSemVer(a, b string) int {
	va := ParseSemVer(a)
	vb := ParseSemVer(b)
	if !va.Valid || !vb.Valid {
		return 0
	}
	if va.Major != vb.Major {
		if va.Major > vb.Major {
			return 1
		}
		return -1
	}
	if va.Minor != vb.Minor {
		if va.Minor > vb.Minor {
			return 1
		}
		return -1
	}
	if va.Patch != vb.Patch {
		if va.Patch > vb.Patch {
			return 1
		}
		return -1
	}
	// Release (Pre == "") is newer than pre-release (Pre != "")
	if va.Pre == vb.Pre {
		return 0
	}
	if va.Pre == "" {
		return 1
	}
	if vb.Pre == "" {
		return -1
	}
	return comparePreRelease(va.Pre, vb.Pre)
}

func comparePreRelease(a, b string) int {
	pa := strings.Split(a, ".")
	pb := strings.Split(b, ".")
	n := len(pa)
	if len(pb) < n {
		n = len(pb)
	}
	for i := 0; i < n; i++ {
		if pa[i] == pb[i] {
			continue
		}
		na, erra := strconv.Atoi(pa[i])
		nb, errb := strconv.Atoi(pb[i])
		if erra == nil && errb == nil {
			if na > nb {
				return 1
			}
			return -1
		}
		if erra == nil {
			return -1
		}
		if errb == nil {
			return 1
		}
		if pa[i] > pb[i] {
			return 1
		}
		return -1
	}
	if len(pa) > len(pb) {
		return 1
	}
	if len(pa) < len(pb) {
		return -1
	}
	return 0
}

// IsNewerVersion returns true if remote represents a strictly newer version than local.
func IsNewerVersion(local, remote string) bool {
	vr := ParseSemVer(remote)
	if !vr.Valid {
		return false
	}
	vl := ParseSemVer(local)
	if !vl.Valid {
		// Unversioned local dev build is considered older than a formal remote release.
		low := strings.ToLower(strings.TrimSpace(local))
		return low == "" || low == "dev" || low == "unknown"
	}
	return CompareSemVer(remote, local) > 0
}

// DetectVariantFromTag infers "lite" or "standard" from a firmware ReleaseTag / filename.
func DetectVariantFromTag(tag string) string {
	low := strings.ToLower(tag)
	if strings.Contains(low, "lite") || strings.Contains(low, "bigscreen") {
		return "lite"
	}
	return "standard"
}

// DeviceFirmwareStatus summarizes the connected device's firmware version vs cloud latest.
type DeviceFirmwareStatus struct {
	Connected       bool   `json:"connected"`
	BootedSlot      string `json:"booted_slot"`
	CurrentTag      string `json:"current_tag"`
	CurrentVersion  string `json:"current_version"`
	Variant         string `json:"variant"`
	RemoteVersion   string `json:"remote_version"`
	UpdateAvailable bool   `json:"update_available"`
	Status          string `json:"status"` // "offline" | "unknown" | "up_to_date" | "update_available" | "ahead"
	Summary         string `json:"summary"`
}

// EvaluateDeviceFirmwareUpdate compares the booted slot firmware reported by `ota status`
// against the latest remote manifest firmware version.
func EvaluateDeviceFirmwareUpdate(ota OTAStatusInfo, remote *UpdateManifest) DeviceFirmwareStatus {
	st := DeviceFirmwareStatus{
		Status:  "offline",
		Summary: "未检测到支持 A/B OTA 的在线设备（连接 EPM 后自动识别）",
	}
	if remote != nil && remote.Firmware.Version != "" {
		st.RemoteVersion = remote.Firmware.Version
	}
	if !ota.Available {
		return st
	}
	st.Connected = true
	st.BootedSlot = ota.BootedSlot
	tag := ""
	switch strings.ToUpper(strings.TrimSpace(ota.BootedSlot)) {
	case "A":
		tag = ota.SlotATag
	case "B":
		tag = ota.SlotBTag
	}
	if tag == "" {
		if ota.SlotAValid && ota.SlotATag != "" {
			tag = ota.SlotATag
		} else if ota.SlotBValid && ota.SlotBTag != "" {
			tag = ota.SlotBTag
		}
	}
	st.CurrentTag = strings.TrimSpace(tag)
	st.Variant = DetectVariantFromTag(st.CurrentTag)

	curSV := ParseSemVer(st.CurrentTag)
	if curSV.Valid {
		st.CurrentVersion = curSV.Canonical()
	} else {
		st.CurrentVersion = st.CurrentTag
	}

	if st.CurrentTag == "" || !curSV.Valid {
		st.Status = "unknown"
		st.Summary = fmt.Sprintf("设备当前运行 Slot %s（%s），未能解析语义化版本号", st.BootedSlot, st.CurrentTag)
		return st
	}
	if st.RemoteVersion == "" {
		st.Status = "unknown"
		st.Summary = fmt.Sprintf("设备当前版本 %s（%s），尚未获取云端版本清单", st.CurrentVersion, variantShortLabel(st.Variant))
		return st
	}

	cmp := CompareSemVer(st.RemoteVersion, st.CurrentVersion)
	switch {
	case cmp > 0:
		st.UpdateAvailable = true
		st.Status = "update_available"
		st.Summary = fmt.Sprintf("发现新固件：%s → %s（%s）", st.CurrentVersion, st.RemoteVersion, variantShortLabel(st.Variant))
	case cmp == 0:
		st.Status = "up_to_date"
		st.Summary = fmt.Sprintf("设备固件已是最新 %s（%s）", st.CurrentVersion, variantShortLabel(st.Variant))
	default:
		st.Status = "ahead"
		st.Summary = fmt.Sprintf("设备固件 %s 高于云端正式版 %s（开发/测试版）", st.CurrentVersion, st.RemoteVersion)
	}
	return st
}

func variantShortLabel(id string) string {
	if id == "lite" {
		return "大屏精简版 Lite"
	}
	return "标准完整版 Standard"
}
