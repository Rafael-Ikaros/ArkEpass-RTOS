package main

import (
	"embed"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

//go:embed all:bundled_fw
var embeddedFWFS embed.FS

// FirmwareVariant represents a built-in (or local dev-discovered) firmware edition
// such as Standard (full) or Lite (compact), containing both SPI-NAND/OTA .epu
// and TF card cold-boot image.
type FirmwareVariant struct {
	ID       string
	Label    string
	Desc     string
	Embedded bool
	FW       *FirmwarePackage
	SD       *SDImageInfo
}

func loadEmbeddedVariant(id, label, desc string) *FirmwareVariant {
	v := &FirmwareVariant{
		ID:       id,
		Label:    label,
		Desc:     desc,
		Embedded: true,
	}
	epuPath := "bundled_fw/" + id + "/epass-universal.epu"
	if raw, err := fs.ReadFile(embeddedFWFS, epuPath); err == nil && len(raw) > 0 {
		if pkg, perr := ParseFirmwareBytes("内置/"+label+"/epass-universal.epu", raw); perr == nil {
			v.FW = pkg
		}
	}
	sdPath := "bundled_fw/" + id + "/epass-sdcard.img.zip"
	if raw, err := fs.ReadFile(embeddedFWFS, sdPath); err == nil && len(raw) > 0 {
		if info, serr := InspectSDImageZipBytes("内置/"+label+"/epass-sdcard.img.zip", raw); serr == nil {
			v.SD = info
		}
	}
	if v.FW == nil && v.SD == nil {
		return nil
	}
	return v
}

func loadDiskVariant(id, label, desc string, dirs []string) *FirmwareVariant {
	v := &FirmwareVariant{
		ID:       id,
		Label:    label,
		Desc:     desc,
		Embedded: false,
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
					v.FW = pkg
				}
			}
			if v.SD == nil && (strings.HasSuffix(low, ".img") || strings.HasSuffix(low, ".img.zip")) && strings.Contains(low, "sd") {
				if info, err := InspectSDImage(full); err == nil {
					v.SD = info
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
	return v
}

// LoadBuiltinFirmwareVariants loads embedded Standard and Lite firmware editions.
// If the binary was built without embedded images (e.g. local `go test` or dev run),
// it gracefully falls back to discovering local build-arm/images and build-arm-lite/images.
func LoadBuiltinFirmwareVariants(baseDir string) []*FirmwareVariant {
	defs := []struct {
		id, label, desc string
		devDirs         []string
	}{
		{
			id:    "standard",
			label: "标准完整版 (Standard)",
			desc:  "含全部内置字体与完整功能，推荐 128MB SPI-NAND 与 TF 卡使用",
			devDirs: []string{
				filepath.Join(baseDir, "Firmware", "standard"),
				filepath.Join(baseDir, "images"),
				filepath.Join(baseDir, "..", "..", "build-arm", "images"),
			},
		},
		{
			id:    "lite",
			label: "精简轻量版 (Lite)",
			desc:  "极速启动、更小体积，为板载 Flash 预留更多素材与应用空间",
			devDirs: []string{
				filepath.Join(baseDir, "Firmware", "lite"),
				filepath.Join(baseDir, "..", "..", "build-arm-lite", "images"),
			},
		},
	}

	var out []*FirmwareVariant
	for _, d := range defs {
		if v := loadEmbeddedVariant(d.id, d.label, d.desc); v != nil {
			out = append(out, v)
			continue
		}
		if baseDir != "" {
			if v := loadDiskVariant(d.id, d.label, d.desc, d.devDirs); v != nil {
				out = append(out, v)
			}
		}
	}
	return out
}
