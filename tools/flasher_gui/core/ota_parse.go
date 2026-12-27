package core

import (
	"regexp"
	"strconv"
	"strings"
)

// AppPkgManifest describes an .epapp package manifest.json entry.
type AppPkgManifest struct {
	Slug        string             `json:"slug"`
	Name        string             `json:"name"`
	Desc        string             `json:"desc"`
	Version     string             `json:"version"`
	Author      string             `json:"author,omitempty"`
	Category    string             `json:"category,omitempty"`
	Entry       string             `json:"entry"`
	NeedsFile   bool               `json:"needs_file"`
	Exts        []string           `json:"exts"`
	DefaultFile string             `json:"default_file"`
	Size        int                `json:"size"`
	CRC32       string             `json:"crc32"`
	StorageHint string             `json:"storage_hint,omitempty"`
	DataPacks   []CloudAppDataPack `json:"data_packs,omitempty"`
}

// OTAStatusInfo represents parsed output of board CLI `ota status`.
type OTAStatusInfo struct {
	Available     bool   `json:"available"`
	SoC           string `json:"soc"`
	BootedSlot    string `json:"booted_slot"`
	ActiveSlot    string `json:"active_slot"`
	ConfirmedSlot string `json:"confirmed_slot"`
	TrialPending  bool   `json:"trial_pending"`
	TriesLeft     int    `json:"tries_left"`
	RolledBack    bool   `json:"rolled_back"`
	SlotAValid    bool   `json:"slot_a_valid"`
	SlotATag      string `json:"slot_a_tag"`
	SlotBValid    bool   `json:"slot_b_valid"`
	SlotBTag      string `json:"slot_b_tag"`
	Raw           string `json:"raw"`
}

var (
	reOtaHeader = regexp.MustCompile(`SoC=([^\)]+)\)`)
	reOtaBooted = regexp.MustCompile(`booted=Slot\s+([AB])`)
	reOtaActive = regexp.MustCompile(`active=Slot\s+([AB])`)
	reOtaConf   = regexp.MustCompile(`confirmed=Slot\s+([AB])`)
	reOtaTrial  = regexp.MustCompile(`trial=(\d+)`)
	reOtaTries  = regexp.MustCompile(`tries_left=(\d+)`)
	reOtaRoll   = regexp.MustCompile(`rolled_back=(\d+)`)
	reOtaSlotA  = regexp.MustCompile(`Slot A:\s*(VALID|EMPTY)\s*\(([^)]*)\)`)
	reOtaSlotB  = regexp.MustCompile(`Slot B:\s*(VALID|EMPTY)\s*\(([^)]*)\)`)
	reAppList   = regexp.MustCompile(`(?m)^\s*\[\d+\]\s+([a-zA-Z0-9_-]+)\s+`)
	reBootApp   = regexp.MustCompile(`(?i)boot_app=([a-z0-9_]+)`)
)

// ParseAppListOutput extracts available app slugs from board CLI `app list` output.
func ParseAppListOutput(raw string) []string {
	matches := reAppList.FindAllStringSubmatch(raw, -1)
	if len(matches) == 0 {
		return nil
	}
	seen := make(map[string]bool, len(matches))
	out := make([]string, 0, len(matches))
	for _, m := range matches {
		if len(m) >= 2 {
			slug := strings.TrimSpace(m[1])
			if slug != "" && !seen[slug] {
				seen[slug] = true
				out = append(out, slug)
			}
		}
	}
	return out
}

// ParseBootAppOutput extracts the saved boot_app slug from board CLI `bootapp` output.
func ParseBootAppOutput(raw string) string {
	if m := reBootApp.FindStringSubmatch(raw); len(m) == 2 {
		return strings.ToLower(strings.TrimSpace(m[1]))
	}
	return ""
}

// ParseOTAStatusOutput parses `ota status` CLI output from ArkEPass RTOS.
func ParseOTAStatusOutput(raw string) OTAStatusInfo {
	st := OTAStatusInfo{Raw: strings.TrimSpace(raw)}
	if !strings.Contains(raw, "OTA A/B Status") && !strings.Contains(raw, "booted=Slot") {
		return st
	}
	st.Available = true
	if m := reOtaHeader.FindStringSubmatch(raw); len(m) == 2 {
		st.SoC = strings.TrimSpace(m[1])
	}
	if m := reOtaBooted.FindStringSubmatch(raw); len(m) == 2 {
		st.BootedSlot = m[1]
	}
	if m := reOtaActive.FindStringSubmatch(raw); len(m) == 2 {
		st.ActiveSlot = m[1]
	}
	if m := reOtaConf.FindStringSubmatch(raw); len(m) == 2 {
		st.ConfirmedSlot = m[1]
	}
	if m := reOtaTrial.FindStringSubmatch(raw); len(m) == 2 {
		st.TrialPending = m[1] == "1"
	}
	if m := reOtaTries.FindStringSubmatch(raw); len(m) == 2 {
		st.TriesLeft, _ = strconv.Atoi(m[1])
	}
	if m := reOtaRoll.FindStringSubmatch(raw); len(m) == 2 {
		st.RolledBack = m[1] == "1"
	}
	if m := reOtaSlotA.FindStringSubmatch(raw); len(m) == 3 {
		st.SlotAValid = m[1] == "VALID"
		st.SlotATag = strings.TrimSpace(m[2])
	}
	if m := reOtaSlotB.FindStringSubmatch(raw); len(m) == 3 {
		st.SlotBValid = m[1] == "VALID"
		st.SlotBTag = strings.TrimSpace(m[2])
	}
	return st
}

// EvaluateAppUpdate compares a catalog app manifest against an installed manifest
// read from the device. Returns status ("not_installed", "update_available", "up_to_date")
// and the installed version string (if any).
func EvaluateAppUpdate(local AppPkgManifest, installed *AppPkgManifest, isInstalled bool) (string, string) {
	if !isInstalled {
		return "not_installed", ""
	}
	if installed == nil {
		// Directory exists on device but manifest.json missing/unreadable -> treat as outdated
		return "update_available", "未知版本"
	}
	instVer := strings.TrimSpace(installed.Version)
	locVer := strings.TrimSpace(local.Version)
	if instVer == "" {
		instVer = "未知版本"
	}
	if locVer != "" && instVer != locVer {
		return "update_available", instVer
	}
	locCRC := strings.ToLower(strings.TrimSpace(local.CRC32))
	instCRC := strings.ToLower(strings.TrimSpace(installed.CRC32))
	if locCRC != "" && instCRC != "" && locCRC != instCRC {
		return "update_available", instVer
	}
	if local.Size > 0 && installed.Size > 0 && local.Size != installed.Size {
		return "update_available", instVer
	}
	return "up_to_date", instVer
}

// ParsedBambuConfig holds key fields parsed from on-device bambulab.txt.
type ParsedBambuConfig struct {
	Found       bool   `json:"found"`
	SourcePath  string `json:"source_path"`
	IP          string `json:"ip"`
	AccessCode  string `json:"access_code"`
	Serial      string `json:"serial"`
	CameraHost  string `json:"camera_host"`
	CameraPort  int    `json:"camera_port"`
	CloudOnly   bool   `json:"cloud_only"`
	Region      string `json:"region"`
	PrinterName string `json:"printer_name"`
}

// ParseBambuConfigText parses key=value lines from bambulab.txt.
func ParseBambuConfigText(raw []byte, sourcePath string) ParsedBambuConfig {
	cfg := ParsedBambuConfig{
		Found:      len(raw) > 0,
		SourcePath: sourcePath,
		CameraPort: 6000,
	}
	for _, line := range strings.Split(string(raw), "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") || strings.HasPrefix(line, ";") {
			continue
		}
		eq := strings.IndexByte(line, '=')
		if eq <= 0 {
			continue
		}
		k := strings.ToLower(strings.TrimSpace(line[:eq]))
		v := strings.TrimSpace(line[eq+1:])
		switch k {
		case "ip", "host", "lan_ip", "printer_ip":
			cfg.IP = v
		case "access_code", "code", "password":
			cfg.AccessCode = v
		case "serial", "dev_id", "sn":
			cfg.Serial = v
		case "camera_host":
			if idx := strings.LastIndexByte(v, ':'); idx > 0 {
				cfg.CameraHost = strings.TrimSpace(v[:idx])
				if p, err := strconv.Atoi(strings.TrimSpace(v[idx+1:])); err == nil && p > 0 {
					cfg.CameraPort = p
				}
			} else {
				cfg.CameraHost = v
			}
		case "camera_port":
			if p, err := strconv.Atoi(v); err == nil && p > 0 {
				cfg.CameraPort = p
			}
		case "cloud_only":
			cfg.CloudOnly = v == "1" || strings.EqualFold(v, "true")
		case "region":
			cfg.Region = v
		case "name", "printer_name":
			cfg.PrinterName = v
		}
	}
	return cfg
}
