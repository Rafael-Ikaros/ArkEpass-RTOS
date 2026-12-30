package submissions

import (
	"archive/zip"
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"path"
	"regexp"
	"strings"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/assetsync"
)

const (
	MaxThemePackFiles         = 32
	MaxThemeUncompressedBytes = 7 * 1024 * 1024 // 7 MiB TPK1 / RFJ1 DRAM limit
	MaxPreviewImageBytes      = 5 * 1024 * 1024
)

var (
	reOperatorID = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$`)
	reThemeID    = regexp.MustCompile(`^[a-z0-9][a-z0-9_-]{0,22}$`)
	reWinDrive   = regexp.MustCompile(`^[a-zA-Z]:`)
	reHexColor   = regexp.MustCompile(`^#[0-9a-fA-F]{6}$`)

	previewCandidates = []string{"preview.png", "preview.jpg", "preview.jpeg", "preview.webp"}
)

type OperatorInspection struct {
	FileCount         int
	UncompressedSize  int64
	DefaultName       string
	DefaultCodeName   string
	DefaultUUID       string
	DefaultResolution string
	Codecs            []string
	NeedsTranscode    bool
	PreviewBytes      []byte
	PreviewExt        string
}

type ThemeInspection struct {
	FileCount        int
	UncompressedSize int64
	DefaultName      string
	DefaultAccent    string
	DefaultIsDark    *bool
	DefaultLaunchMS  int
	PreviewBytes     []byte
	PreviewExt       string
}

func randomHex(nBytes int) string {
	b := make([]byte, nBytes)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

func generateSubmissionID() string {
	return "sub_" + randomHex(8)
}

// ResolveOperatorItemID validates rawID against gen_store_index.py RE_OP_ID,
// or derives a valid ID from epconfig.json uuid / random suffix if omitted.
func ResolveOperatorItemID(rawID, epUUID string) (string, error) {
	id := strings.TrimSpace(rawID)
	if id != "" {
		if !reOperatorID.MatchString(id) {
			return "", fmt.Errorf("干员 ID %q 不合法（仅允许 1~64 位字母、数字、点、下划线或连字符，且须以字母/数字开头）", id)
		}
		return id, nil
	}
	if u := strings.TrimSpace(epUUID); u != "" {
		cleaned := sanitizeToken(u, 64)
		if reOperatorID.MatchString(cleaned) {
			return cleaned, nil
		}
	}
	return "op_" + randomHex(6), nil
}

// ResolveThemeItemID validates rawID against gen_store_index.py RE_THEME_ID,
// or generates a valid lowercase theme id if omitted.
func ResolveThemeItemID(rawID string) (string, error) {
	id := strings.TrimSpace(rawID)
	if id != "" {
		if !reThemeID.MatchString(id) {
			return "", fmt.Errorf("主题 ID %q 不合法（仅允许 1~23 位小写字母、数字、下划线或连字符，且须以小写字母/数字开头）", id)
		}
		return id, nil
	}
	return "th_" + randomHex(5), nil
}

func sanitizeToken(raw string, maxLen int) string {
	var b strings.Builder
	for _, r := range raw {
		if (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '.' || r == '_' || r == '-' {
			b.WriteRune(r)
		}
		if b.Len() >= maxLen {
			break
		}
	}
	return strings.TrimLeft(b.String(), "._-")
}

type zipEntryInfo struct {
	norm string
	file *zip.File
}

func collectSafeZipEntries(zr *zip.ReadCloser, skipAppleDouble bool) ([]zipEntryInfo, string, error) {
	var entries []zipEntryInfo
	for _, f := range zr.File {
		rawName := strings.ReplaceAll(f.Name, "\\", "/")
		if rawName == "" || strings.HasSuffix(rawName, "/") {
			continue
		}
		if strings.HasPrefix(rawName, "/") || reWinDrive.MatchString(rawName) {
			return nil, "", fmt.Errorf("压缩包包含非法绝对路径: %q", f.Name)
		}
		var parts []string
		for _, seg := range strings.Split(rawName, "/") {
			if seg == "" || seg == "." {
				continue
			}
			if seg == ".." {
				return nil, "", fmt.Errorf("压缩包包含路径穿越风险: %q", f.Name)
			}
			parts = append(parts, seg)
		}
		if len(parts) == 0 {
			continue
		}
		if parts[0] == "__MACOSX" || parts[len(parts)-1] == ".DS_Store" || (skipAppleDouble && strings.HasPrefix(parts[len(parts)-1], "._")) {
			continue
		}
		norm := path.Join(parts...)
		entries = append(entries, zipEntryInfo{norm: norm, file: f})
	}
	if len(entries) == 0 {
		return nil, "", errors.New("压缩包内没有任何有效文件")
	}

	topDirs := make(map[string]struct{})
	hasRootFile := false
	for _, e := range entries {
		if idx := strings.IndexByte(e.norm, '/'); idx >= 0 {
			topDirs[e.norm[:idx]] = struct{}{}
		} else {
			hasRootFile = true
		}
	}
	stripPrefix := ""
	if !hasRootFile && len(topDirs) == 1 {
		for d := range topDirs {
			stripPrefix = d + "/"
		}
	}
	return entries, stripPrefix, nil
}

func readZipFileLimited(f *zip.File, maxBytes int64) ([]byte, error) {
	rc, err := f.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	data, err := io.ReadAll(io.LimitReader(rc, maxBytes+1))
	if err != nil {
		return nil, err
	}
	if int64(len(data)) > maxBytes {
		return nil, fmt.Errorf("文件 %s 体积超过限制 (%d 字节)", f.Name, maxBytes)
	}
	return data, nil
}

// DetectImageExt validates image magic bytes and returns a normalized lowercase extension (".png"/".jpg"/".webp").
func DetectImageExt(data []byte) (string, bool) {
	if len(data) < 12 {
		return "", false
	}
	// PNG
	if bytes.HasPrefix(data, []byte{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A}) {
		return ".png", true
	}
	// JPEG
	if data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF {
		return ".jpg", true
	}
	// WebP: RIFF....WEBP
	if string(data[0:4]) == "RIFF" && string(data[8:12]) == "WEBP" {
		return ".webp", true
	}
	return "", false
}

func appendUniqueStr(list []string, val string) []string {
	v := strings.ToLower(strings.TrimSpace(val))
	if v == "" {
		return list
	}
	for _, existing := range list {
		if existing == v {
			return list
		}
	}
	return append(list, v)
}

func isPreviewCandidate(lowName string) bool {
	for _, cand := range previewCandidates {
		if lowName == cand {
			return true
		}
	}
	return false
}

// InspectOperatorZip strictly validates an operator .zip archive matching tools/gen_store_index.py,
// parses epconfig.json metadata, inspects all .mp4 tracks via assetsync.InspectMP4Bytes, and optionally
// extracts an embedded preview image.
func InspectOperatorZip(zipPath string) (*OperatorInspection, error) {
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return nil, fmt.Errorf("无效的 ZIP 压缩包: %v", err)
	}
	defer zr.Close()

	entries, stripPrefix, err := collectSafeZipEntries(zr, false)
	if err != nil {
		return nil, err
	}

	res := &OperatorInspection{
		FileCount: len(entries),
		Codecs:    []string{},
	}
	hasEPConfig := false

	for _, e := range entries {
		eff := e.norm
		if stripPrefix != "" && strings.HasPrefix(eff, stripPrefix) {
			eff = eff[len(stripPrefix):]
		}
		res.UncompressedSize += int64(e.file.UncompressedSize64)
		low := strings.ToLower(eff)

		if low == "epconfig.json" {
			hasEPConfig = true
			rawCfg, rerr := readZipFileLimited(e.file, 2*1024*1024)
			if rerr != nil {
				return nil, fmt.Errorf("读取 epconfig.json 失败: %v", rerr)
			}
			rawCfg = bytes.TrimPrefix(rawCfg, []byte{0xEF, 0xBB, 0xBF})
			var cfg map[string]any
			if jerr := json.Unmarshal(rawCfg, &cfg); jerr != nil {
				return nil, fmt.Errorf("epconfig.json 不是合法的 JSON 对象: %v", jerr)
			}
			res.DefaultName = strings.TrimSpace(asString(cfg["name"]))
			res.DefaultUUID = strings.TrimSpace(asString(cfg["uuid"]))
			res.DefaultResolution = strings.TrimSpace(asString(cfg["screen"]))
			if ov, ok := cfg["overlay"].(map[string]any); ok {
				if opt, ok := ov["options"].(map[string]any); ok {
					if cn := strings.TrimSpace(asString(opt["operator_code"])); cn != "" {
						res.DefaultCodeName = cn
					}
					if res.DefaultName == "" {
						if on := strings.TrimSpace(asString(opt["operator_name"])); on != "" {
							res.DefaultName = on
						}
					}
				}
			}
		} else if strings.HasSuffix(low, ".mp4") {
			mp4Data, rerr := readZipFileLimited(e.file, 100*1024*1024)
			if rerr != nil {
				return nil, fmt.Errorf("读取视频 %s 失败: %v", eff, rerr)
			}
			info := assetsync.InspectMP4Bytes(mp4Data)
			res.Codecs = appendUniqueStr(res.Codecs, info.Codec)
			if !info.Compatible {
				res.NeedsTranscode = true
			}
		} else if len(res.PreviewBytes) == 0 && !strings.Contains(low, "/") && isPreviewCandidate(low) {
			if imgData, rerr := readZipFileLimited(e.file, MaxPreviewImageBytes); rerr == nil {
				if ext, ok := DetectImageExt(imgData); ok {
					res.PreviewBytes = imgData
					res.PreviewExt = ext
				}
			}
		}
	}

	if !hasEPConfig {
		return nil, errors.New("干员压缩包缺少 epconfig.json（须位于压缩包根目录或单层公共子目录下）")
	}
	return res, nil
}

// InspectThemeZip strictly validates a theme .zip archive matching tools/gen_store_index.py:
// flat safe basenames (<40 chars), 1..32 files, uncompressed total <= 7 MiB, and valid theme.json or epconfig.json.
func InspectThemeZip(zipPath string) (*ThemeInspection, error) {
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return nil, fmt.Errorf("无效的 ZIP 压缩包: %v", err)
	}
	defer zr.Close()

	entries, stripPrefix, err := collectSafeZipEntries(zr, true)
	if err != nil {
		return nil, err
	}
	if len(entries) > MaxThemePackFiles {
		return nil, fmt.Errorf("主题压缩包文件数 %d 超过上限（最多 %d 个文件）", len(entries), MaxThemePackFiles)
	}

	res := &ThemeInspection{
		FileCount: len(entries),
	}
	hasThemeJSON := false
	hasEPConfig := false

	for _, e := range entries {
		eff := e.norm
		if stripPrefix != "" && strings.HasPrefix(eff, stripPrefix) {
			eff = eff[len(stripPrefix):]
		}
		if strings.Contains(eff, "/") || eff == "" || len(eff) >= 40 || strings.Contains(eff, ":") || strings.Contains(eff, "..") {
			return nil, fmt.Errorf("主题压缩包仅允许扁平安全文件名（无子目录且长度 < 40 字符）: %q", eff)
		}
		for _, b := range []byte(eff) {
			if b < 0x20 || b == 0x7f {
				return nil, fmt.Errorf("主题压缩包文件名包含非法控制字符: %q", eff)
			}
		}
		res.UncompressedSize += int64(e.file.UncompressedSize64)
		if res.UncompressedSize > MaxThemeUncompressedBytes {
			return nil, fmt.Errorf("主题压缩包解压总大小 %d 字节超过 7 MiB 限制（%d 字节）", res.UncompressedSize, MaxThemeUncompressedBytes)
		}

		low := strings.ToLower(eff)
		if low == "theme.json" || low == "epconfig.json" {
			raw, rerr := readZipFileLimited(e.file, 1024*1024)
			if rerr != nil {
				return nil, fmt.Errorf("读取 %s 失败: %v", eff, rerr)
			}
			raw = bytes.TrimPrefix(raw, []byte{0xEF, 0xBB, 0xBF})
			var doc map[string]any
			if jerr := json.Unmarshal(raw, &doc); jerr != nil {
				return nil, fmt.Errorf("%s 不是合法的 JSON 对象: %v", eff, jerr)
			}
			if low == "theme.json" {
				hasThemeJSON = true
			} else {
				hasEPConfig = true
			}
			if res.DefaultName == "" {
				res.DefaultName = strings.TrimSpace(asString(doc["name"]))
			}
			if res.DefaultAccent == "" {
				if acc := strings.TrimSpace(asString(doc["accent"])); reHexColor.MatchString(acc) {
					res.DefaultAccent = acc
				}
			}
			if res.DefaultIsDark == nil {
				if b, ok := doc["is_dark"].(bool); ok {
					v := b
					res.DefaultIsDark = &v
				}
			}
			if res.DefaultLaunchMS == 0 {
				if n := asInt(doc["launch_duration_ms"]); n > 0 {
					res.DefaultLaunchMS = n
				}
			}
		} else if len(res.PreviewBytes) == 0 && isPreviewCandidate(low) {
			if imgData, rerr := readZipFileLimited(e.file, MaxPreviewImageBytes); rerr == nil {
				if ext, ok := DetectImageExt(imgData); ok {
					res.PreviewBytes = imgData
					res.PreviewExt = ext
				}
			}
		}
	}

	if !hasThemeJSON && !hasEPConfig {
		return nil, errors.New("主题压缩包必须包含合法的 theme.json 或 epconfig.json")
	}
	return res, nil
}

func asString(v any) string {
	s, _ := v.(string)
	return s
}

func asInt(v any) int {
	switch n := v.(type) {
	case float64:
		return int(n)
	case int:
		return n
	case int64:
		return int(n)
	default:
		return 0
	}
}
