package main

import (
	"os"
	"path/filepath"
	"strings"
)

// FirmwareVariant represents a locally discovered firmware edition (Standard or Lite)
// sourced from either an offline Flash-Toolkit directory, the on-demand cloud cache,
// or local development build outputs.
type FirmwareVariant struct {
	ID       string
	Label    string
	Desc     string
	Source   string // "offline" | "cache" | "dev"
	Version  string
	Embedded bool // kept false for JSON backwards compatibility; firmware is decoupled from exe
	FW       *FirmwarePackage
	SD       *SDImageInfo
}

func variantDisplayLabel(id string) string {
	if strings.EqualFold(id, "lite") {
		return "大屏精简版 (Lite)"
	}
	return "标准完整版 (Standard)"
}

func variantDisplayDesc(id string) string {
	if strings.EqualFold(id, "lite") {
		return "专为 B0.1 10寸价签 / 拓竹副屏优化，释放更大 DMA 池"
	}
	return "含全部内置字体与完整功能，推荐 128MB SPI-NAND 与 TF 卡使用"
}

func variantVersionTag(v *FirmwareVariant) string {
	if v == nil {
		return ""
	}
	if v.FW != nil && v.FW.ReleaseTag != "" {
		return v.FW.ReleaseTag
	}
	if v.SD != nil && v.SD.FWTag != "" {
		return v.SD.FWTag
	}
	return v.Version
}

func loadDiskVariant(id, label, desc string, dirs []string, source string) *FirmwareVariant {
	return loadDiskVariantFiltered(id, label, desc, dirs, source, false)
}

func loadDiskVariantFiltered(id, label, desc string, dirs []string, source string, matchTagVariant bool) *FirmwareVariant {
	v := &FirmwareVariant{
		ID:     id,
		Label:  label,
		Desc:   desc,
		Source: source,
	}
	for _, dir := range dirs {
		entries, err := os.ReadDir(dir)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if e.IsDir() {
				continue
			}
			low := strings.ToLower(e.Name())
			full := filepath.Join(dir, e.Name())
			if v.FW == nil && strings.HasSuffix(low, ".epu") {
				if pkg, err := LoadFirmwarePackage(full); err == nil {
					if !matchTagVariant || DetectVariantFromTag(pkg.ReleaseTag) == id {
						v.FW = pkg
					}
				}
			}
			if v.SD == nil && (strings.HasSuffix(low, ".img") || strings.HasSuffix(low, ".img.zip")) && strings.Contains(low, "sd") {
				if info, err := InspectSDImage(full); err == nil {
					if !matchTagVariant || DetectVariantFromTag(info.FWTag) == id {
						v.SD = info
					}
				}
			}
		}
		if v.FW != nil && v.SD != nil {
			break
		}
	}
	if v.FW == nil && v.SD == nil {
		return nil
	}
	tag := variantVersionTag(v)
	if sv := ParseSemVer(tag); sv.Valid {
		v.Version = sv.Canonical()
	} else {
		v.Version = tag
	}
	return v
}

func mergeVariantCandidate(best, cand *FirmwareVariant) *FirmwareVariant {
	if cand == nil {
		return best
	}
	if best == nil {
		return cand
	}
	cmp := CompareSemVer(variantVersionTag(cand), variantVersionTag(best))
	if cmp > 0 {
		// Candidate is newer; preserve any missing piece only if same version (not stale).
		return cand
	}
	if cmp < 0 {
		return best
	}
	// Same version: fill missing EPU or SD component from the other source.
	if best.FW == nil && cand.FW != nil {
		best.FW = cand.FW
	}
	if best.SD == nil && cand.SD != nil {
		best.SD = cand.SD
	}
	return best
}

// LoadLocalFirmwareVariants discovers Standard and Lite firmware editions across:
//  1. Offline toolkit directories next to the exe (`Firmware/<variant>`, `Firmware/`, exe dir)
//  2. Local on-demand firmware cache (`<cacheDir>/<version>/<variant>`)
//  3. Developer build outputs (`../../build-arm/images`, `../../build-arm-lite/images`)
// When both offline and cached copies exist, the newer semantic version wins automatically.
func LoadLocalFirmwareVariants(baseDir, cacheDir string) []*FirmwareVariant {
	type variantDef struct {
		id          string
		offlineDirs []string
		flatDirs    []string
		devDirs     []string
	}
	var defs []variantDef
	if baseDir != "" {
		defs = []variantDef{
			{
				id:          "standard",
				offlineDirs: []string{filepath.Join(baseDir, "Firmware", "standard"), filepath.Join(baseDir, "images")},
				flatDirs:    []string{baseDir, filepath.Join(baseDir, "Firmware")},
				devDirs:     []string{filepath.Join(baseDir, "..", "..", "build-arm", "images")},
			},
			{
				id:          "lite",
				offlineDirs: []string{filepath.Join(baseDir, "Firmware", "lite")},
				flatDirs:    []string{baseDir, filepath.Join(baseDir, "Firmware")},
				devDirs:     []string{filepath.Join(baseDir, "..", "..", "build-arm-lite", "images")},
			},
		}
	} else {
		defs = []variantDef{
			{id: "standard"},
			{id: "lite"},
		}
	}

	// Find newest cached version per variant (ListCachedFirmwares is already sorted newest-first)
	cachedDirs := make(map[string][]string)
	if cacheDir != "" {
		entries, _ := ListCachedFirmwares(cacheDir)
		for _, e := range entries {
			cachedDirs[e.Variant] = append(cachedDirs[e.Variant], e.Dir)
		}
	}

	var out []*FirmwareVariant
	for _, d := range defs {
		label := variantDisplayLabel(d.id)
		desc := variantDisplayDesc(d.id)
		var best *FirmwareVariant

		if len(d.offlineDirs) > 0 {
			if v := loadDiskVariant(d.id, label, desc, d.offlineDirs, "offline"); v != nil {
				best = mergeVariantCandidate(best, v)
			}
		}
		if len(d.flatDirs) > 0 {
			if v := loadDiskVariantFiltered(d.id, label, desc, d.flatDirs, "offline", true); v != nil {
				best = mergeVariantCandidate(best, v)
			}
		}
		if dirs := cachedDirs[d.id]; len(dirs) > 0 {
			if v := loadDiskVariant(d.id, label, desc, dirs[:1], "cache"); v != nil {
				best = mergeVariantCandidate(best, v)
			}
		}
		if len(d.devDirs) > 0 {
			if v := loadDiskVariant(d.id, label, desc, d.devDirs, "dev"); v != nil {
				best = mergeVariantCandidate(best, v)
			}
		}
		if best != nil {
			out = append(out, best)
		}
	}
	return out
}

// LoadBuiltinFirmwareVariants keeps compatibility with existing call sites by delegating
// to decoupled local + cached firmware discovery.
func LoadBuiltinFirmwareVariants(baseDir string) []*FirmwareVariant {
	return LoadLocalFirmwareVariants(baseDir, DefaultFirmwareCacheDir())
}
