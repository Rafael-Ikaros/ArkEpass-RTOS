package core

import (
	"archive/zip"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const (
	CloudStoreIndexSchema    = 1
	maxOperatorPackUnzipSize = 256 * 1024 * 1024 // 256 MiB safety cap per operator pack
	maxOperatorPackFiles     = 256
)

// CloudAppDataPack describes a required or optional auxiliary data pack for an app.
type CloudAppDataPack struct {
	ID                 string `json:"id"`
	Name               string `json:"name"`
	Desc               string `json:"desc,omitempty"`
	RelPath            string `json:"rel_path"`
	Required           bool   `json:"required,omitempty"`
	DefaultSelected    bool   `json:"default_selected,omitempty"`
	RecommendedStorage string `json:"recommended_storage,omitempty"`
	Size               int64  `json:"size,omitempty"`
	SHA256             string `json:"sha256,omitempty"`
	DownloadURL        string `json:"download_url"`
}

// CloudAppItem mirrors an entry in store-apps/index.json.
type CloudAppItem struct {
	Slug           string             `json:"slug"`
	Name           string             `json:"name"`
	Desc           string             `json:"desc"`
	Version        string             `json:"version"`
	Author         string             `json:"author,omitempty"`
	Category       string             `json:"category,omitempty"`
	Homepage       string             `json:"homepage,omitempty"`
	MinFWVersion   string             `json:"min_fw_version,omitempty"`
	Tags           []string           `json:"tags,omitempty"`
	Entry          string             `json:"entry,omitempty"`
	NeedsFile      bool               `json:"needs_file,omitempty"`
	Exts           []string           `json:"exts,omitempty"`
	DefaultFile    string             `json:"default_file,omitempty"`
	Size           int                `json:"size"`
	CRC32          string             `json:"crc32,omitempty"`
	SHA256         string             `json:"sha256,omitempty"`
	ManifestPath   string             `json:"manifest_path,omitempty"`
	ManifestSHA256 string             `json:"manifest_sha256,omitempty"`
	IconPath       string             `json:"icon_path,omitempty"`
	IconSHA256     string             `json:"icon_sha256,omitempty"`
	EpappPath      string             `json:"epapp_path,omitempty"`
	DownloadURL    string             `json:"download_url,omitempty"`
	StorageHint    string             `json:"storage_hint,omitempty"`
	DataPacks      []CloudAppDataPack `json:"data_packs,omitempty"`
}

// CloudAppIndex represents store-apps/index.json.
type CloudAppIndex struct {
	Schema      int            `json:"schema"`
	Kind        string         `json:"kind"`
	Branch      string         `json:"branch"`
	Repo        string         `json:"repo"`
	GeneratedAt string         `json:"generated_at"`
	Total       int            `json:"total"`
	Apps        []CloudAppItem `json:"apps"`
}

// CloudOperatorItem mirrors an entry in store-operators/index.json.
type CloudOperatorItem struct {
	ID               string   `json:"id"`
	Name             string   `json:"name"`
	CodeName         string   `json:"code_name,omitempty"`
	Faction          string   `json:"faction,omitempty"`
	Author           string   `json:"author,omitempty"`
	Desc             string   `json:"desc,omitempty"`
	Version          string   `json:"version,omitempty"`
	Resolution       string   `json:"resolution,omitempty"`
	StorageHint      string   `json:"storage_hint,omitempty"`
	Tags             []string `json:"tags,omitempty"`
	Size             int64    `json:"size"`
	UncompressedSize int64    `json:"uncompressed_size,omitempty"`
	FileCount        int      `json:"file_count,omitempty"`
	SHA256           string   `json:"sha256,omitempty"`
	PreviewPath      string   `json:"preview_path,omitempty"`
	PreviewSHA256    string   `json:"preview_sha256,omitempty"`
	PreviewURL       string   `json:"preview_url,omitempty"`
	PackPath         string   `json:"pack_path,omitempty"`
	DownloadURL      string   `json:"download_url,omitempty"`
}

// CloudOperatorIndex represents store-operators/index.json.
type CloudOperatorIndex struct {
	Schema      int                 `json:"schema"`
	Kind        string              `json:"kind"`
	Branch      string              `json:"branch"`
	Repo        string              `json:"repo"`
	GeneratedAt string              `json:"generated_at"`
	Total       int                 `json:"total"`
	Operators   []CloudOperatorItem `json:"operators"`
}

// CloudOperatorView enriches CloudOperatorItem with local cache and on-device install state.
type CloudOperatorView struct {
	CloudOperatorItem
	Cached         bool   `json:"cached"`
	CachePath      string `json:"cache_path,omitempty"`
	HasPreview     bool   `json:"has_preview"`
	InstalledFlash bool   `json:"installed_flash"`
	InstalledSD    bool   `json:"installed_sd"`
}

// CloudStoreSnapshot is serialized into /api/state for WebUI rendering.
type CloudStoreSnapshot struct {
	Repo            string              `json:"repo"`
	AppsBranch      string              `json:"apps_branch"`
	OperatorsBranch string              `json:"operators_branch"`
	RefreshingApps  bool                `json:"refreshing_apps"`
	RefreshingOps   bool                `json:"refreshing_ops"`
	Downloading     bool                `json:"downloading"`
	DownloadTask    string              `json:"download_task"`
	DownloadPct     int                 `json:"download_pct"`
	DownloadSpeedKB int                 `json:"download_speed_kb"`
	DownloadStage   string              `json:"download_stage"`
	AppsLastChecked string              `json:"apps_last_checked"`
	AppsError       string              `json:"apps_error"`
	AppsBranchReady bool                `json:"apps_branch_ready"`
	AppsTotal       int                 `json:"apps_total"`
	AppsCachedCount int                 `json:"apps_cached_count"`
	AppsCacheDir    string              `json:"apps_cache_dir"`
	OpsLastChecked  string              `json:"ops_last_checked"`
	OpsError        string              `json:"ops_error"`
	OpsBranchReady  bool                `json:"ops_branch_ready"`
	OpsTotal        int                 `json:"ops_total"`
	OpsCachedCount  int                 `json:"ops_cached_count"`
	OpsCacheDir     string              `json:"ops_cache_dir"`
	OpsCacheBytes   int64               `json:"ops_cache_bytes"`
	Factions        []string            `json:"factions"`
	Operators       []CloudOperatorView `json:"operators"`
}

// OperatorPackEntry holds one normalized file extracted from an operator pack.zip.
type OperatorPackEntry struct {
	RelPath string
	Data    []byte
}

// OperatorPackInspection summarizes a validated operator pack.zip.
type OperatorPackInspection struct {
	StripPrefix string
	FileCount   int
	TotalBytes  int64
	HasEPConfig bool
	Files       []string
}

// DefaultStoreAppsCacheDir returns the persistent cache directory for downloaded third-party .epapp packages.
func DefaultStoreAppsCacheDir() string {
	if dir, err := os.UserCacheDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPassToolbox", "store_apps")
	}
	if dir, err := os.UserConfigDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPass", "store_apps")
	}
	return filepath.Join(exeDir(), "StoreAppsCache")
}

// DefaultStoreOperatorsCacheDir returns the persistent cache directory for downloaded operator packs.
func DefaultStoreOperatorsCacheDir() string {
	if dir, err := os.UserCacheDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPassToolbox", "store_operators")
	}
	if dir, err := os.UserConfigDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPass", "store_operators")
	}
	return filepath.Join(exeDir(), "StoreOperatorsCache")
}

// BuildRawGitHubURL constructs `https://raw.githubusercontent.com/<repo>/<branch>/<relPath>`.
func BuildRawGitHubURL(repo, branch, relPath, overrideRawBase string) string {
	base := strings.TrimRight(strings.TrimSpace(overrideRawBase), "/")
	if base == "" {
		base = "https://raw.githubusercontent.com"
	}
	repo = strings.Trim(strings.TrimSpace(repo), "/")
	branch = strings.Trim(strings.TrimSpace(branch), "/")
	relPath = strings.TrimLeft(strings.ReplaceAll(strings.TrimSpace(relPath), "\\", "/"), "/")
	return fmt.Sprintf("%s/%s/%s/%s", base, repo, branch, relPath)
}

// ResolveStoreAssetURL resolves either an explicit external downloadURL or an in-branch relPath,
// and applies the configured GitHub mirror prefix.
func ResolveStoreAssetURL(repo, branch, relPath, downloadURL, mirrorPrefix, overrideRawBase string) string {
	u := strings.TrimSpace(downloadURL)
	if u == "" {
		if strings.TrimSpace(relPath) == "" {
			return ""
		}
		u = BuildRawGitHubURL(repo, branch, relPath, overrideRawBase)
	}
	return ApplyMirrorURL(u, mirrorPrefix)
}

// FetchCloudAppIndex fetches and parses `<appsBranch>/index.json`.
// Returns (index, branchFound, err). When HTTP 404 is returned, branchFound is false.
func FetchCloudAppIndex(client *http.Client, cfg UpdaterConfig, overrideRawBase string) (*CloudAppIndex, bool, error) {
	cfg = cfg.normalized()
	if client == nil {
		client = updateHTTPClient(25 * time.Second)
	}
	url := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, "index.json", "", cfg.MirrorPrefix, overrideRawBase)
	body, status, err := httpGetBytes(client, url, 4*1024*1024)
	if err != nil {
		return nil, false, fmt.Errorf("拉取 %s 应用索引失败: %w", cfg.AppsBranch, err)
	}
	if status == http.StatusNotFound {
		return nil, false, nil
	}
	if status != http.StatusOK {
		return nil, false, fmt.Errorf("应用商店支线 %s 返回 HTTP %d", cfg.AppsBranch, status)
	}
	var idx CloudAppIndex
	if err := json.Unmarshal(body, &idx); err != nil {
		return nil, true, fmt.Errorf("解析 %s/index.json 失败: %w", cfg.AppsBranch, err)
	}
	if idx.Schema <= 0 {
		return nil, true, errors.New("应用索引缺少有效的 schema 字段")
	}
	if idx.Total == 0 && len(idx.Apps) > 0 {
		idx.Total = len(idx.Apps)
	}
	if idx.Branch == "" {
		idx.Branch = cfg.AppsBranch
	}
	if idx.Repo == "" {
		idx.Repo = cfg.Repo
	}
	return &idx, true, nil
}

// FetchCloudOperatorIndex fetches and parses `<operatorsBranch>/index.json`.
// Returns (index, branchFound, err). When HTTP 404 is returned, branchFound is false.
func FetchCloudOperatorIndex(client *http.Client, cfg UpdaterConfig, overrideRawBase string) (*CloudOperatorIndex, bool, error) {
	cfg = cfg.normalized()
	if client == nil {
		client = updateHTTPClient(25 * time.Second)
	}
	url := ResolveStoreAssetURL(cfg.Repo, cfg.OperatorsBranch, "index.json", "", cfg.MirrorPrefix, overrideRawBase)
	body, status, err := httpGetBytes(client, url, 8*1024*1024)
	if err != nil {
		return nil, false, fmt.Errorf("拉取 %s 干员索引失败: %w", cfg.OperatorsBranch, err)
	}
	if status == http.StatusNotFound {
		return nil, false, nil
	}
	if status != http.StatusOK {
		return nil, false, fmt.Errorf("干员素材支线 %s 返回 HTTP %d", cfg.OperatorsBranch, status)
	}
	var idx CloudOperatorIndex
	if err := json.Unmarshal(body, &idx); err != nil {
		return nil, true, fmt.Errorf("解析 %s/index.json 失败: %w", cfg.OperatorsBranch, err)
	}
	if idx.Schema <= 0 {
		return nil, true, errors.New("干员索引缺少有效的 schema 字段")
	}
	if idx.Total == 0 && len(idx.Operators) > 0 {
		idx.Total = len(idx.Operators)
	}
	if idx.Branch == "" {
		idx.Branch = cfg.OperatorsBranch
	}
	if idx.Repo == "" {
		idx.Repo = cfg.Repo
	}
	return &idx, true, nil
}

func normalizeZipEntryPath(raw string) (string, bool, error) {
	s := strings.ReplaceAll(raw, "\\", "/")
	if s == "" || strings.HasSuffix(s, "/") {
		return "", false, nil
	}
	if strings.ContainsRune(s, 0) {
		return "", false, fmt.Errorf("压缩包包含非法空字符路径: %q", raw)
	}
	if strings.HasPrefix(s, "/") || (len(s) >= 2 && s[1] == ':') {
		return "", false, fmt.Errorf("压缩包包含不安全的绝对路径: %q", raw)
	}
	parts := strings.Split(s, "/")
	cleanParts := make([]string, 0, len(parts))
	for _, p := range parts {
		if p == "" || p == "." {
			continue
		}
		if p == ".." {
			return "", false, fmt.Errorf("压缩包包含不安全的路径穿越: %q", raw)
		}
		cleanParts = append(cleanParts, p)
	}
	if len(cleanParts) == 0 {
		return "", false, nil
	}
	if cleanParts[0] == "__MACOSX" || cleanParts[len(cleanParts)-1] == ".DS_Store" {
		return "", false, nil
	}
	return path.Join(cleanParts...), true, nil
}

// InspectOperatorPackZip validates an operator pack.zip for safety and epconfig.json presence.
func InspectOperatorPackZip(zipPath string) (*OperatorPackInspection, error) {
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return nil, fmt.Errorf("无法打开干员素材压缩包: %w", err)
	}
	defer zr.Close()

	type fileRec struct {
		norm string
		size int64
	}
	var recs []fileRec
	var totalBytes int64
	topDirs := map[string]bool{}
	hasRootFile := false

	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		norm, keep, err := normalizeZipEntryPath(f.Name)
		if err != nil {
			return nil, err
		}
		if !keep {
			continue
		}
		sz := int64(f.UncompressedSize64)
		totalBytes += sz
		if totalBytes > maxOperatorPackUnzipSize {
			return nil, fmt.Errorf("干员素材包解压体积超过安全上限 (%d MB)", maxOperatorPackUnzipSize/(1024*1024))
		}
		if idx := strings.IndexByte(norm, '/'); idx > 0 {
			topDirs[norm[:idx]] = true
		} else {
			hasRootFile = true
		}
		recs = append(recs, fileRec{norm: norm, size: sz})
		if len(recs) > maxOperatorPackFiles {
			return nil, fmt.Errorf("干员素材包文件数量过多（超过 %d 个）", maxOperatorPackFiles)
		}
	}
	if len(recs) == 0 {
		return nil, errors.New("干员素材压缩包为空")
	}

	stripPrefix := ""
	if !hasRootFile && len(topDirs) == 1 {
		for k := range topDirs {
			stripPrefix = k + "/"
		}
	}

	ins := &OperatorPackInspection{
		StripPrefix: stripPrefix,
		FileCount:   len(recs),
		TotalBytes:  totalBytes,
		Files:       make([]string, 0, len(recs)),
	}
	for _, r := range recs {
		eff := strings.TrimPrefix(r.norm, stripPrefix)
		if strings.EqualFold(eff, "epconfig.json") {
			ins.HasEPConfig = true
		}
		ins.Files = append(ins.Files, eff)
	}
	if !ins.HasEPConfig {
		return nil, errors.New("干员素材包缺少 epconfig.json")
	}
	return ins, nil
}

// ExtractOperatorPackFiles extracts all validated files from pack.zip in deterministic order.
func ExtractOperatorPackFiles(zipPath string) ([]OperatorPackEntry, error) {
	ins, err := InspectOperatorPackZip(zipPath)
	if err != nil {
		return nil, err
	}
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return nil, fmt.Errorf("无法打开干员素材压缩包: %w", err)
	}
	defer zr.Close()

	var out []OperatorPackEntry
	var totalRead int64
	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		norm, keep, err := normalizeZipEntryPath(f.Name)
		if err != nil {
			return nil, err
		}
		if !keep {
			continue
		}
		eff := strings.TrimPrefix(norm, ins.StripPrefix)
		rc, err := f.Open()
		if err != nil {
			return nil, fmt.Errorf("读取压缩包内文件 %s 失败: %w", eff, err)
		}
		data, rerr := io.ReadAll(io.LimitReader(rc, maxOperatorPackUnzipSize-totalRead+1))
		_ = rc.Close()
		if rerr != nil {
			return nil, fmt.Errorf("解压文件 %s 失败: %w", eff, rerr)
		}
		totalRead += int64(len(data))
		if totalRead > maxOperatorPackUnzipSize {
			return nil, errors.New("干员素材包实际解压体积超过安全上限")
		}
		out = append(out, OperatorPackEntry{RelPath: eff, Data: data})
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].RelPath < out[j].RelPath
	})
	return out, nil
}

// DownloadCloudAppToCache downloads a cloud .epapp package (manifest.json + app.epapp + optional icon.png)
// with SHA-256 verification into `<appsCacheRoot>/<slug>/`.
func DownloadCloudAppToCache(
	client *http.Client,
	cfg UpdaterConfig,
	item CloudAppItem,
	appsCacheRoot string,
	overrideRawBase string,
	onProg DownloadProgressCallback,
) (string, error) {
	cfg = cfg.normalized()
	slug := sanitizePathSegment(item.Slug)
	if slug == "" || slug == "unknown" {
		return "", errors.New("无效的应用 slug")
	}
	dstDir := filepath.Join(appsCacheRoot, slug)
	if err := os.MkdirAll(dstDir, 0755); err != nil {
		return "", fmt.Errorf("创建应用缓存目录失败: %w", err)
	}

	epappURL := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, item.EpappPath, item.DownloadURL, cfg.MirrorPrefix, overrideRawBase)
	if epappURL == "" {
		return "", errors.New("应用缺少有效的 .epapp 下载地址")
	}
	epappDst := filepath.Join(dstDir, "app.epapp")
	if _, _, err := DownloadFileVerified(client, epappURL, epappDst, item.SHA256, int64(item.Size), onProg); err != nil {
		return "", fmt.Errorf("下载应用包 %s 失败: %w", item.Name, err)
	}

	// Fetch manifest.json (fallback: synthesize from index metadata if manifest_path absent)
	manDst := filepath.Join(dstDir, "manifest.json")
	manURL := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, item.ManifestPath, "", cfg.MirrorPrefix, overrideRawBase)
	if manURL != "" {
		if _, _, err := DownloadFileVerified(client, manURL, manDst, item.ManifestSHA256, 0, nil); err != nil {
			// Fallback to synthesized manifest so slight network hiccups on manifest don't waste epapp
			man := AppPkgManifest{
				Slug:        item.Slug,
				Name:        item.Name,
				Desc:        item.Desc,
				Version:     item.Version,
				Author:      item.Author,
				Category:    item.Category,
				Entry:       item.Entry,
				NeedsFile:   item.NeedsFile,
				Exts:        item.Exts,
				DefaultFile: item.DefaultFile,
				Size:        item.Size,
				CRC32:       item.CRC32,
				StorageHint: item.StorageHint,
				DataPacks:   item.DataPacks,
			}
			raw, _ := json.MarshalIndent(man, "", "  ")
			if werr := os.WriteFile(manDst, raw, 0644); werr != nil {
				return "", werr
			}
		}
	} else {
		man := AppPkgManifest{
			Slug:        item.Slug,
			Name:        item.Name,
			Desc:        item.Desc,
			Version:     item.Version,
			Author:      item.Author,
			Category:    item.Category,
			Entry:       item.Entry,
			NeedsFile:   item.NeedsFile,
			Exts:        item.Exts,
			DefaultFile: item.DefaultFile,
			Size:        item.Size,
			CRC32:       item.CRC32,
			StorageHint: item.StorageHint,
			DataPacks:   item.DataPacks,
		}
		raw, _ := json.MarshalIndent(man, "", "  ")
		if werr := os.WriteFile(manDst, raw, 0644); werr != nil {
			return "", werr
		}
	}

	// Fetch optional icon.png
	iconURL := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, item.IconPath, "", cfg.MirrorPrefix, overrideRawBase)
	if iconURL != "" {
		iconDst := filepath.Join(dstDir, "icon.png")
		_, _, _ = DownloadFileVerified(client, iconURL, iconDst, item.IconSHA256, 0, nil)
	}
	return dstDir, nil
}

// sanitizeDataPackRelPath validates and cleans a relative file path for an app data pack.
func sanitizeDataPackRelPath(relPath string) (string, error) {
	s := strings.TrimSpace(strings.ReplaceAll(relPath, "\\", "/"))
	if s == "" || strings.HasSuffix(s, "/") {
		return "", fmt.Errorf("无效的扩展包相对路径: %q", relPath)
	}
	if strings.ContainsRune(s, 0) {
		return "", fmt.Errorf("扩展包路径包含空字符: %q", relPath)
	}
	if strings.HasPrefix(s, "/") || (len(s) >= 2 && s[1] == ':') {
		return "", fmt.Errorf("扩展包禁止使用绝对路径或盘符: %q", relPath)
	}
	parts := strings.Split(s, "/")
	clean := make([]string, 0, len(parts))
	for _, p := range parts {
		if p == "" || p == "." {
			continue
		}
		if p == ".." {
			return "", fmt.Errorf("扩展包路径禁止路径穿越: %q", relPath)
		}
		clean = append(clean, p)
	}
	if len(clean) == 0 {
		return "", fmt.Errorf("无效的扩展包相对路径: %q", relPath)
	}
	return path.Join(clean...), nil
}

// verifyLocalFileSHA256 returns true if localPath exists, matches wantSize (when > 0),
// and matches wantSHA256 (when non-empty).
func verifyLocalFileSHA256(localPath, wantSHA256 string, wantSize int64) bool {
	if localPath == "" {
		return false
	}
	st, err := os.Stat(localPath)
	if err != nil || st.IsDir() || st.Size() <= 0 {
		return false
	}
	if wantSize > 0 && st.Size() != wantSize {
		return false
	}
	want := strings.ToLower(strings.TrimSpace(wantSHA256))
	if want == "" {
		return true
	}
	f, err := os.Open(localPath)
	if err != nil {
		return false
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return false
	}
	return hex.EncodeToString(h.Sum(nil)) == want
}

// CachedAppDataPackPath returns `<appsCacheRoot>/<slug>/data_packs/<clean_rel_path>` safely.
// Returns empty string when slug or relPath is unsafe.
func CachedAppDataPackPath(appsCacheRoot, slug, relPath string) string {
	if strings.TrimSpace(appsCacheRoot) == "" {
		return ""
	}
	safeSlug := sanitizePathSegment(slug)
	if safeSlug == "" || safeSlug == "unknown" {
		return ""
	}
	cleanRel, err := sanitizeDataPackRelPath(relPath)
	if err != nil {
		return ""
	}
	base := filepath.Join(appsCacheRoot, safeSlug, "data_packs")
	joined := filepath.Join(base, filepath.FromSlash(cleanRel))
	relCheck, err := filepath.Rel(base, joined)
	if err != nil || relCheck == ".." || strings.HasPrefix(relCheck, ".."+string(filepath.Separator)) || filepath.IsAbs(relCheck) {
		return ""
	}
	return joined
}

// DownloadCloudAppDataPack downloads one auxiliary app data pack with mirror resolution and SHA-256 verification.
func DownloadCloudAppDataPack(
	client *http.Client,
	cfg UpdaterConfig,
	slug string,
	pack CloudAppDataPack,
	appsCacheRoot string,
	overrideRawBase string,
	onProg DownloadProgressCallback,
) (string, error) {
	cfg = cfg.normalized()
	safeSlug := sanitizePathSegment(slug)
	if safeSlug == "" || safeSlug == "unknown" {
		return "", errors.New("无效的应用 slug")
	}
	cleanRel, err := sanitizeDataPackRelPath(pack.RelPath)
	if err != nil {
		return "", err
	}
	dst := CachedAppDataPackPath(appsCacheRoot, safeSlug, cleanRel)
	if dst == "" {
		return "", errors.New("无法生成有效的扩展包缓存路径")
	}
	if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
		return "", fmt.Errorf("创建扩展包缓存目录失败: %w", err)
	}
	dlURL := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, "", pack.DownloadURL, cfg.MirrorPrefix, overrideRawBase)
	if dlURL == "" {
		return "", fmt.Errorf("扩展包 %s 缺少有效的下载地址", pack.Name)
	}
	if _, _, err := DownloadFileVerified(client, dlURL, dst, pack.SHA256, pack.Size, onProg); err != nil {
		return "", fmt.Errorf("下载扩展包 %s 失败: %w", pack.Name, err)
	}
	return dst, nil
}

// CachedOperatorZipPath returns `<opsCacheRoot>/<opID>/pack.zip`.
func CachedOperatorZipPath(opsCacheRoot, opID string) string {
	return filepath.Join(opsCacheRoot, sanitizePathSegment(opID), "pack.zip")
}

// DownloadCloudOperatorToCache downloads an operator pack.zip with SHA-256 verification
// and validates epconfig.json integrity.
func DownloadCloudOperatorToCache(
	client *http.Client,
	cfg UpdaterConfig,
	item CloudOperatorItem,
	opsCacheRoot string,
	overrideRawBase string,
	onProg DownloadProgressCallback,
) (string, error) {
	cfg = cfg.normalized()
	opID := sanitizePathSegment(item.ID)
	if opID == "" || opID == "unknown" {
		return "", errors.New("无效的干员素材 ID")
	}
	packURL := ResolveStoreAssetURL(cfg.Repo, cfg.OperatorsBranch, item.PackPath, item.DownloadURL, cfg.MirrorPrefix, overrideRawBase)
	if packURL == "" {
		return "", errors.New("干员素材缺少有效的压缩包下载地址")
	}
	zipDst := CachedOperatorZipPath(opsCacheRoot, opID)
	if _, _, err := DownloadFileVerified(client, packURL, zipDst, item.SHA256, item.Size, onProg); err != nil {
		return "", fmt.Errorf("下载干员素材 %s 失败: %w", item.Name, err)
	}
	if _, err := InspectOperatorPackZip(zipDst); err != nil {
		_ = os.Remove(zipDst)
		return "", fmt.Errorf("干员素材包结构校验失败: %w", err)
	}
	// Best-effort preview image cache alongside pack.zip
	prevURL := ResolveStoreAssetURL(cfg.Repo, cfg.OperatorsBranch, item.PreviewPath, item.PreviewURL, cfg.MirrorPrefix, overrideRawBase)
	if prevURL != "" {
		ext := strings.ToLower(path.Ext(item.PreviewPath))
		if ext == "" {
			ext = ".png"
		}
		prevDst := filepath.Join(filepath.Dir(zipDst), "preview"+ext)
		_, _, _ = DownloadFileVerified(client, prevURL, prevDst, item.PreviewSHA256, 0, nil)
	}
	return zipDst, nil
}

// ClearOperatorCache deletes all downloaded operator pack caches and returns freed bytes.
func ClearOperatorCache(opsCacheRoot string) (int64, error) {
	if opsCacheRoot == "" {
		return 0, nil
	}
	var freed int64
	_ = filepath.Walk(opsCacheRoot, func(_ string, info os.FileInfo, err error) error {
		if err == nil && info != nil && !info.IsDir() {
			freed += info.Size()
		}
		return nil
	})
	if err := os.RemoveAll(opsCacheRoot); err != nil && !os.IsNotExist(err) {
		return 0, err
	}
	return freed, nil
}

// CloudStoreManager coordinates store-apps and store-operators remote indexes and local caches.
type CloudStoreManager struct {
	mu              sync.Mutex
	cfgFn           func() UpdaterConfig
	appsCacheRoot   string
	opsCacheRoot    string
	overrideRawBase string

	refreshingApps  bool
	refreshingOps   bool
	downloading     bool
	downloadTask    string
	downloadPct     int
	downloadSpeedKB int
	downloadStage   string

	appsLastChecked string
	appsError       string
	appsBranchReady bool
	appsIndex       *CloudAppIndex

	opsLastChecked string
	opsError       string
	opsBranchReady bool
	opsIndex       *CloudOperatorIndex
}

// NewCloudStoreManager creates a CloudStoreManager bound to an UpdaterConfig provider.
func NewCloudStoreManager(cfgFn func() UpdaterConfig, appsCacheRoot, opsCacheRoot string) *CloudStoreManager {
	if cfgFn == nil {
		cfgFn = DefaultUpdaterConfig
	}
	if appsCacheRoot == "" {
		appsCacheRoot = DefaultStoreAppsCacheDir()
	}
	if opsCacheRoot == "" {
		opsCacheRoot = DefaultStoreOperatorsCacheDir()
	}
	return &CloudStoreManager{
		cfgFn:         cfgFn,
		appsCacheRoot: appsCacheRoot,
		opsCacheRoot:  opsCacheRoot,
	}
}

func (m *CloudStoreManager) AppsCacheRoot() string { return m.appsCacheRoot }
func (m *CloudStoreManager) OpsCacheRoot() string  { return m.opsCacheRoot }

func (m *CloudStoreManager) Config() UpdaterConfig {
	return m.cfgFn().normalized()
}

func (m *CloudStoreManager) FindCloudApp(slug string) (CloudAppItem, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.appsIndex == nil {
		return CloudAppItem{}, false
	}
	for _, a := range m.appsIndex.Apps {
		if a.Slug == slug {
			return a, true
		}
	}
	return CloudAppItem{}, false
}

func (m *CloudStoreManager) FindCloudOperator(opID string) (CloudOperatorItem, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.opsIndex == nil {
		return CloudOperatorItem{}, false
	}
	for _, o := range m.opsIndex.Operators {
		if o.ID == opID {
			return o, true
		}
	}
	return CloudOperatorItem{}, false
}

// RefreshAppsAsync fetches store-apps/index.json in background and invokes onMerged when updated.
func (m *CloudStoreManager) RefreshAppsAsync(onMerged func(*CloudAppIndex), onLog func(string)) bool {
	m.mu.Lock()
	if m.refreshingApps {
		m.mu.Unlock()
		return false
	}
	m.refreshingApps = true
	m.appsError = ""
	rawBase := m.overrideRawBase
	m.mu.Unlock()

	cfg := m.Config()
	go func() {
		idx, found, err := FetchCloudAppIndex(nil, cfg, rawBase)
		now := time.Now().Format("15:04:05")

		m.mu.Lock()
		m.refreshingApps = false
		m.appsLastChecked = now
		if err != nil {
			m.appsError = err.Error()
			m.mu.Unlock()
			if onLog != nil {
				onLog("[云端应用商店] 拉取失败: " + err.Error())
			}
			return
		}
		if !found {
			m.appsBranchReady = false
			m.appsIndex = &CloudAppIndex{
				Schema: CloudStoreIndexSchema,
				Kind:   "apps",
				Branch: cfg.AppsBranch,
				Repo:   cfg.Repo,
				Total:  0,
			}
			m.appsError = fmt.Sprintf("仓库 %s 尚未创建 %s 支线（创建并合并首个应用后将自动识别）", cfg.Repo, cfg.AppsBranch)
			m.mu.Unlock()
			if onLog != nil {
				onLog(fmt.Sprintf("[云端应用商店] 未检测到 %s 支线 (HTTP 404)，当前仅显示内置与本地应用。", cfg.AppsBranch))
			}
			if onMerged != nil {
				onMerged(nil)
			}
			return
		}
		m.appsBranchReady = true
		m.appsIndex = idx
		m.appsError = ""
		m.mu.Unlock()

		if onLog != nil {
			onLog(fmt.Sprintf("[云端应用商店] 已同步支线 %s：发现 %d 个云端应用", cfg.AppsBranch, len(idx.Apps)))
		}
		if onMerged != nil {
			onMerged(idx)
		}
	}()
	return true
}

// RefreshOperatorsAsync fetches store-operators/index.json in background.
func (m *CloudStoreManager) RefreshOperatorsAsync(onLog func(string)) bool {
	m.mu.Lock()
	if m.refreshingOps {
		m.mu.Unlock()
		return false
	}
	m.refreshingOps = true
	m.opsError = ""
	rawBase := m.overrideRawBase
	m.mu.Unlock()

	cfg := m.Config()
	go func() {
		idx, found, err := FetchCloudOperatorIndex(nil, cfg, rawBase)
		now := time.Now().Format("15:04:05")

		m.mu.Lock()
		m.refreshingOps = false
		m.opsLastChecked = now
		if err != nil {
			m.opsError = err.Error()
			m.mu.Unlock()
			if onLog != nil {
				onLog("[云端干员库] 拉取失败: " + err.Error())
			}
			return
		}
		if !found {
			m.opsBranchReady = false
			m.opsIndex = &CloudOperatorIndex{
				Schema: CloudStoreIndexSchema,
				Kind:   "operators",
				Branch: cfg.OperatorsBranch,
				Repo:   cfg.Repo,
				Total:  0,
			}
			m.opsError = fmt.Sprintf("仓库 %s 尚未创建 %s 支线（创建后放入干员素材即可自动识别）", cfg.Repo, cfg.OperatorsBranch)
			m.mu.Unlock()
			if onLog != nil {
				onLog(fmt.Sprintf("[云端干员库] 未检测到 %s 支线 (HTTP 404)。", cfg.OperatorsBranch))
			}
			return
		}
		m.opsBranchReady = true
		m.opsIndex = idx
		m.opsError = ""
		m.mu.Unlock()

		if onLog != nil {
			onLog(fmt.Sprintf("[云端干员库] 已同步支线 %s：发现 %d 位干员素材", cfg.OperatorsBranch, len(idx.Operators)))
		}
	}()
	return true
}

// DownloadAppSync synchronously downloads one cloud app to local cache while reporting state progress.
func (m *CloudStoreManager) DownloadAppSync(slug string, onLog func(string)) (string, error) {
	item, ok := m.FindCloudApp(slug)
	if !ok {
		return "", fmt.Errorf("云端应用商店中未找到 %s", slug)
	}
	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return "", errors.New("当前已有云端下载任务正在进行，请稍候")
	}
	m.downloading = true
	m.downloadTask = "app:" + slug
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	m.downloadStage = fmt.Sprintf("正在下载应用 %s ...", item.Name)
	rawBase := m.overrideRawBase
	m.mu.Unlock()

	defer func() {
		m.mu.Lock()
		m.downloading = false
		m.downloadTask = ""
		m.mu.Unlock()
	}()

	cfg := m.Config()
	if onLog != nil {
		onLog(fmt.Sprintf("[云端应用商店] 开始下载 %s v%s ...", item.Name, item.Version))
	}
	dir, err := DownloadCloudAppToCache(nil, cfg, item, m.appsCacheRoot, rawBase, func(done, total int64, pct, speedKB int) {
		m.mu.Lock()
		m.downloadPct = pct
		m.downloadSpeedKB = speedKB
		m.downloadStage = fmt.Sprintf("下载 %s · %.1f KB (%d KB/s)", item.Name, float64(done)/1024.0, speedKB)
		m.mu.Unlock()
	})
	if err != nil {
		if onLog != nil {
			onLog("[云端应用商店] " + err.Error())
		}
		return "", err
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[云端应用商店] 已缓存 %s 并通过 SHA-256 校验 -> %s", item.Name, dir))
	}
	return dir, nil
}

// EnsureAppDataPackDownloaded returns the verified local cache path for an app data pack,
// downloading it via the configured GitHub mirror and validating SHA-256 when not cached.
func (m *CloudStoreManager) EnsureAppDataPackDownloaded(
	slug string,
	pack CloudAppDataPack,
	onProg DownloadProgressCallback,
) (string, error) {
	dst := CachedAppDataPackPath(m.appsCacheRoot, slug, pack.RelPath)
	if dst != "" && verifyLocalFileSHA256(dst, pack.SHA256, pack.Size) {
		return dst, nil
	}

	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return "", errors.New("当前已有云端下载任务正在进行，请稍候")
	}
	m.downloading = true
	m.downloadTask = "pack:" + slug + ":" + pack.ID
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	m.downloadStage = fmt.Sprintf("正在下载扩展包 %s ...", pack.Name)
	rawBase := m.overrideRawBase
	m.mu.Unlock()

	defer func() {
		m.mu.Lock()
		m.downloading = false
		m.downloadTask = ""
		m.mu.Unlock()
	}()

	cfg := m.Config()
	return DownloadCloudAppDataPack(nil, cfg, slug, pack, m.appsCacheRoot, rawBase, func(done, total int64, pct, speedKB int) {
		m.mu.Lock()
		m.downloadPct = pct
		m.downloadSpeedKB = speedKB
		m.downloadStage = fmt.Sprintf("下载 %s · %.2f / %.2f MB (%d KB/s)",
			pack.Name, float64(done)/(1024*1024), float64(total)/(1024*1024), speedKB)
		m.mu.Unlock()
		if onProg != nil {
			onProg(done, total, pct, speedKB)
		}
	})
}

// DownloadOperatorSync synchronously downloads one operator pack.zip to local cache.
func (m *CloudStoreManager) DownloadOperatorSync(opID string, onLog func(string)) (string, error) {
	item, ok := m.FindCloudOperator(opID)
	if !ok {
		return "", fmt.Errorf("云端干员素材库中未找到 %s", opID)
	}
	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return "", errors.New("当前已有云端下载任务正在进行，请稍候")
	}
	m.downloading = true
	m.downloadTask = "op:" + opID
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	m.downloadStage = fmt.Sprintf("正在下载干员素材 %s ...", item.Name)
	rawBase := m.overrideRawBase
	m.mu.Unlock()

	defer func() {
		m.mu.Lock()
		m.downloading = false
		m.downloadTask = ""
		m.mu.Unlock()
	}()

	cfg := m.Config()
	if onLog != nil {
		onLog(fmt.Sprintf("[云端干员库] 开始下载 %s (%s) ...", item.Name, item.ID))
	}
	zipPath, err := DownloadCloudOperatorToCache(nil, cfg, item, m.opsCacheRoot, rawBase, func(done, total int64, pct, speedKB int) {
		m.mu.Lock()
		m.downloadPct = pct
		m.downloadSpeedKB = speedKB
		m.downloadStage = fmt.Sprintf("下载 %s · %.2f MB (%d KB/s)", item.Name, float64(done)/(1024*1024), speedKB)
		m.mu.Unlock()
	})
	if err != nil {
		if onLog != nil {
			onLog("[云端干员库] " + err.Error())
		}
		return "", err
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[云端干员库] 已缓存 %s 并校验 epconfig.json 通过 -> %s", item.Name, zipPath))
	}
	return zipPath, nil
}

// GetOrFetchOperatorPreview returns cached preview bytes (and MIME type) or fetches them on demand.
func (m *CloudStoreManager) GetOrFetchOperatorPreview(opID string) ([]byte, string, error) {
	opDir := filepath.Join(m.opsCacheRoot, sanitizePathSegment(opID))
	for _, ext := range []string{".png", ".jpg", ".jpeg", ".webp"} {
		p := filepath.Join(opDir, "preview"+ext)
		if data, err := os.ReadFile(p); err == nil && len(data) > 0 {
			return data, mimeForImageExt(ext), nil
		}
	}
	item, ok := m.FindCloudOperator(opID)
	if !ok {
		return nil, "", os.ErrNotExist
	}
	cfg := m.Config()
	m.mu.Lock()
	rawBase := m.overrideRawBase
	m.mu.Unlock()
	u := ResolveStoreAssetURL(cfg.Repo, cfg.OperatorsBranch, item.PreviewPath, item.PreviewURL, cfg.MirrorPrefix, rawBase)
	if u == "" {
		return nil, "", os.ErrNotExist
	}
	data, status, err := httpGetBytes(updateHTTPClient(15*time.Second), u, 4*1024*1024)
	if err != nil || status != http.StatusOK || len(data) == 0 {
		return nil, "", os.ErrNotExist
	}
	ext := strings.ToLower(path.Ext(item.PreviewPath))
	if ext == "" {
		ext = ".png"
	}
	_ = os.MkdirAll(opDir, 0755)
	_ = os.WriteFile(filepath.Join(opDir, "preview"+ext), data, 0644)
	return data, mimeForImageExt(ext), nil
}

// GetOrFetchAppIcon fetches and caches icon.png for a cloud-only app.
func (m *CloudStoreManager) GetOrFetchAppIcon(slug string) ([]byte, error) {
	iconPath := filepath.Join(m.appsCacheRoot, sanitizePathSegment(slug), "icon.png")
	if data, err := os.ReadFile(iconPath); err == nil && len(data) > 0 {
		return data, nil
	}
	item, ok := m.FindCloudApp(slug)
	if !ok || item.IconPath == "" {
		return nil, os.ErrNotExist
	}
	cfg := m.Config()
	m.mu.Lock()
	rawBase := m.overrideRawBase
	m.mu.Unlock()
	u := ResolveStoreAssetURL(cfg.Repo, cfg.AppsBranch, item.IconPath, "", cfg.MirrorPrefix, rawBase)
	if u == "" {
		return nil, os.ErrNotExist
	}
	data, status, err := httpGetBytes(updateHTTPClient(12*time.Second), u, 1*1024*1024)
	if err != nil || status != http.StatusOK || len(data) == 0 {
		return nil, os.ErrNotExist
	}
	_ = os.MkdirAll(filepath.Dir(iconPath), 0755)
	_ = os.WriteFile(iconPath, data, 0644)
	return data, nil
}

func mimeForImageExt(ext string) string {
	switch strings.ToLower(ext) {
	case ".jpg", ".jpeg":
		return "image/jpeg"
	case ".webp":
		return "image/webp"
	default:
		return "image/png"
	}
}

func countCachedDirsWithFile(root, requiredFile string) (int, int64) {
	entries, err := os.ReadDir(root)
	if err != nil {
		return 0, 0
	}
	cnt := 0
	var total int64
	for _, de := range entries {
		if !de.IsDir() {
			continue
		}
		p := filepath.Join(root, de.Name(), requiredFile)
		if st, err := os.Stat(p); err == nil && !st.IsDir() && st.Size() > 0 {
			cnt++
			total += st.Size()
		}
	}
	return cnt, total
}

// Snapshot builds a thread-safe UI view of both cloud branches, local cache state, and on-device operators.
func (m *CloudStoreManager) Snapshot(installedOpsFlash, installedOpsSD map[string]bool) CloudStoreSnapshot {
	cfg := m.Config()
	m.mu.Lock()
	snap := CloudStoreSnapshot{
		Repo:            cfg.Repo,
		AppsBranch:      cfg.AppsBranch,
		OperatorsBranch: cfg.OperatorsBranch,
		RefreshingApps:  m.refreshingApps,
		RefreshingOps:   m.refreshingOps,
		Downloading:     m.downloading,
		DownloadTask:    m.downloadTask,
		DownloadPct:     m.downloadPct,
		DownloadSpeedKB: m.downloadSpeedKB,
		DownloadStage:   m.downloadStage,
		AppsLastChecked: m.appsLastChecked,
		AppsError:       m.appsError,
		AppsBranchReady: m.appsBranchReady,
		AppsCacheDir:    m.appsCacheRoot,
		OpsLastChecked:  m.opsLastChecked,
		OpsError:        m.opsError,
		OpsBranchReady:  m.opsBranchReady,
		OpsCacheDir:     m.opsCacheRoot,
		Factions:        []string{},
		Operators:       []CloudOperatorView{},
	}
	if m.appsIndex != nil {
		snap.AppsTotal = len(m.appsIndex.Apps)
	}
	var opsCopy []CloudOperatorItem
	if m.opsIndex != nil {
		snap.OpsTotal = len(m.opsIndex.Operators)
		opsCopy = append(opsCopy, m.opsIndex.Operators...)
	}
	m.mu.Unlock()

	snap.AppsCachedCount, _ = countCachedDirsWithFile(m.appsCacheRoot, "app.epapp")
	snap.OpsCachedCount, snap.OpsCacheBytes = countCachedDirsWithFile(m.opsCacheRoot, "pack.zip")

	factionSet := map[string]bool{}
	for _, item := range opsCopy {
		zipPath := CachedOperatorZipPath(m.opsCacheRoot, item.ID)
		cached := false
		if st, err := os.Stat(zipPath); err == nil && !st.IsDir() && st.Size() > 0 {
			cached = true
		}
		if item.Faction != "" {
			factionSet[item.Faction] = true
		}
		view := CloudOperatorView{
			CloudOperatorItem: item,
			Cached:            cached,
			HasPreview:        item.PreviewPath != "" || item.PreviewURL != "",
			InstalledFlash:    installedOpsFlash[item.ID],
			InstalledSD:       installedOpsSD[item.ID],
		}
		if cached {
			view.CachePath = zipPath
		}
		snap.Operators = append(snap.Operators, view)
	}
	for f := range factionSet {
		snap.Factions = append(snap.Factions, f)
	}
	sort.Strings(snap.Factions)
	return snap
}
