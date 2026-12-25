package core

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const (
	UpdateManifestSchema   = 1
	DefaultAppsBranch      = "store-apps"
	DefaultOperatorsBranch = "store-operators"
)

// BuiltinMirrorPreset describes a selectable GitHub download accelerator preset.
type BuiltinMirrorPreset struct {
	ID     string `json:"id"`
	Label  string `json:"label"`
	Prefix string `json:"prefix"`
}

// BuiltinMirrorPresets returns recommended mirror options for users.
func BuiltinMirrorPresets() []BuiltinMirrorPreset {
	return []BuiltinMirrorPreset{
		{ID: "direct", Label: "直连 GitHub", Prefix: ""},
		{ID: "ghfast", Label: "ghfast.top 加速", Prefix: "https://ghfast.top/"},
		{ID: "ghproxy", Label: "gh-proxy.com 加速", Prefix: "https://gh-proxy.com/"},
	}
}

// UpdaterConfig stores persisted update & cloud store source settings.
type UpdaterConfig struct {
	Repo            string `json:"repo"`
	MirrorPrefix    string `json:"mirror_prefix"`
	CustomManifest  string `json:"custom_manifest"`
	AppsBranch      string `json:"apps_branch,omitempty"`
	OperatorsBranch string `json:"operators_branch,omitempty"`
	AutoCheck       bool   `json:"auto_check"`
}

func DefaultUpdaterConfig() UpdaterConfig {
	return UpdaterConfig{
		Repo:            DefaultGitHubRepo,
		AppsBranch:      DefaultAppsBranch,
		OperatorsBranch: DefaultOperatorsBranch,
		AutoCheck:       true,
	}
}

func (c UpdaterConfig) normalized() UpdaterConfig {
	out := c
	out.Repo = strings.Trim(strings.TrimSpace(out.Repo), "/")
	if out.Repo == "" {
		out.Repo = DefaultGitHubRepo
	}
	out.MirrorPrefix = strings.TrimSpace(out.MirrorPrefix)
	if out.MirrorPrefix != "" && !strings.HasSuffix(out.MirrorPrefix, "/") {
		out.MirrorPrefix += "/"
	}
	out.CustomManifest = strings.TrimSpace(out.CustomManifest)
	out.AppsBranch = strings.Trim(strings.TrimSpace(out.AppsBranch), "/")
	if out.AppsBranch == "" {
		out.AppsBranch = DefaultAppsBranch
	}
	out.OperatorsBranch = strings.Trim(strings.TrimSpace(out.OperatorsBranch), "/")
	if out.OperatorsBranch == "" {
		out.OperatorsBranch = DefaultOperatorsBranch
	}
	return out
}

// AssetInfo describes a single downloadable release asset with SHA-256 verification.
type AssetInfo struct {
	Name   string `json:"name"`
	URL    string `json:"url"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256"`
}

// ToolboxUpdateInfo describes the latest desktop toolbox executable.
type ToolboxUpdateInfo struct {
	Version string `json:"version"`
	Asset   string `json:"asset"`
	URL     string `json:"url"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	Notes   string `json:"notes"`
}

// FirmwareVariantManifest describes one firmware variant (standard / lite) in the cloud manifest.
type FirmwareVariantManifest struct {
	ID     string     `json:"id"`
	Label  string     `json:"label"`
	Desc   string     `json:"desc"`
	FWTag  string     `json:"fw_tag"`
	EPU    *AssetInfo `json:"epu,omitempty"`
	SDCard *AssetInfo `json:"sdcard,omitempty"`
}

// FirmwareUpdateInfo describes the latest firmware release in the cloud manifest.
type FirmwareUpdateInfo struct {
	Version  string                    `json:"version"`
	Notes    string                    `json:"notes"`
	Variants []FirmwareVariantManifest `json:"variants"`
}

// UpdateManifest is the decoupled release manifest fetched from GitHub Releases or custom URL.
type UpdateManifest struct {
	Schema      int                `json:"schema"`
	PublishedAt string             `json:"published_at"`
	ReleaseURL  string             `json:"release_url"`
	Source      string             `json:"source,omitempty"` // "manifest" | "github_api_fallback"
	Toolbox     ToolboxUpdateInfo  `json:"toolbox"`
	Firmware    FirmwareUpdateInfo `json:"firmware"`
}

// CachedFirmwareEntry represents one cached (version, variant) pair on local disk.
type CachedFirmwareEntry struct {
	Version    string `json:"version"`
	Variant    string `json:"variant"`
	Label      string `json:"label"`
	Dir        string `json:"dir"`
	HasEPU     bool   `json:"has_epu"`
	EPUPath    string `json:"epu_path,omitempty"`
	EPUSize    int64  `json:"epu_size"`
	HasSD      bool   `json:"has_sd"`
	SDPath     string `json:"sd_path,omitempty"`
	SDSize     int64  `json:"sd_size"`
	TotalBytes int64  `json:"total_bytes"`
}

// RemoteVariantView enriches FirmwareVariantManifest with local cache status for UI rendering.
type RemoteVariantView struct {
	ID          string     `json:"id"`
	Label       string     `json:"label"`
	Desc        string     `json:"desc"`
	FWTag       string     `json:"fw_tag"`
	EPU         *AssetInfo `json:"epu,omitempty"`
	SDCard      *AssetInfo `json:"sdcard,omitempty"`
	EPUCached   bool       `json:"epu_cached"`
	SDCached    bool       `json:"sd_cached"`
	EPUPath     string     `json:"epu_path,omitempty"`
	SDPath      string     `json:"sd_path,omitempty"`
}

// UpdateSnapshot is serialized into /api/state for the WebUI.
type UpdateSnapshot struct {
	AppVersion        string                `json:"app_version"`
	AppCommit         string                `json:"app_commit,omitempty"`
	Config            UpdaterConfig         `json:"config"`
	MirrorPresets     []BuiltinMirrorPreset `json:"mirror_presets"`
	Checking          bool                  `json:"checking"`
	Downloading       bool                  `json:"downloading"`
	DownloadTask      string                `json:"download_task"`
	DownloadPct       int                   `json:"download_pct"`
	DownloadSpeedKB   int                   `json:"download_speed_kb"`
	DownloadStage     string                `json:"download_stage"`
	LastChecked       string                `json:"last_checked"`
	LastError         string                `json:"last_error"`
	ManifestReady     bool                  `json:"manifest_ready"`
	ManifestSource    string                `json:"manifest_source"`
	PublishedAt       string                `json:"published_at"`
	ReleaseURL        string                `json:"release_url"`
	ToolboxUpdateAvail bool                 `json:"toolbox_update_available"`
	ToolboxLatest     ToolboxUpdateInfo     `json:"toolbox_latest"`
	FirmwareLatestVer string                `json:"firmware_latest_version"`
	FirmwareNotes     string                `json:"firmware_notes"`
	FirmwareVariants  []RemoteVariantView   `json:"firmware_variants"`
	FirmwareUpdateAvail bool                `json:"firmware_update_available"`
	DeviceFirmware    DeviceFirmwareStatus  `json:"device_firmware"`
	Cached            []CachedFirmwareEntry `json:"cached"`
	CacheDir          string                `json:"cache_dir"`
	CacheTotalBytes   int64                 `json:"cache_total_bytes"`
	RestartPending    bool                  `json:"restart_pending"`
}

// updateHTTPClient respects system/environment HTTP proxies (unlike deviceHTTPClient
// which bypasses proxies for RNDIS 192.168.7.1).
func updateHTTPClient(timeout time.Duration) *http.Client {
	return &http.Client{
		Timeout: timeout,
		Transport: &http.Transport{
			Proxy: http.ProxyFromEnvironment,
			DialContext: (&net.Dialer{
				Timeout:   15 * time.Second,
				KeepAlive: 30 * time.Second,
			}).DialContext,
			TLSHandshakeTimeout:   15 * time.Second,
			ResponseHeaderTimeout: 25 * time.Second,
		},
	}
}

// ApplyMirrorURL rewrites GitHub download URLs using an optional mirror prefix.
func ApplyMirrorURL(rawURL, mirrorPrefix string) string {
	u := strings.TrimSpace(rawURL)
	p := strings.TrimSpace(mirrorPrefix)
	if u == "" || p == "" {
		return u
	}
	if !strings.HasSuffix(p, "/") {
		p += "/"
	}
	if strings.HasPrefix(u, p) {
		return u
	}
	// Only apply proxy prefix to GitHub file/release URLs, never arbitrary user URLs or api.github.com
	if strings.HasPrefix(u, "https://github.com/") ||
		strings.HasPrefix(u, "https://raw.githubusercontent.com/") ||
		strings.HasPrefix(u, "https://objects.githubusercontent.com/") {
		return p + u
	}
	return u
}

// DefaultFirmwareCacheDir returns the user-scoped directory for on-demand downloaded firmware.
func DefaultFirmwareCacheDir() string {
	if dir, err := os.UserCacheDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPassToolbox", "firmware")
	}
	if dir, err := os.UserConfigDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPass", "firmware")
	}
	return filepath.Join(exeDir(), "FirmwareCache")
}

// DefaultToolboxUpdateDir returns the staging directory for downloaded toolbox updates.
func DefaultToolboxUpdateDir() string {
	if dir, err := os.UserCacheDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPassToolbox", "updates")
	}
	return filepath.Join(os.TempDir(), "ArkEPassToolbox_Updates")
}

func updaterConfigPath() string {
	dir, err := os.UserConfigDir()
	if err != nil || dir == "" {
		dir = exeDir()
	}
	return filepath.Join(dir, "ArkEPass", "updater_config.json")
}

func LoadUpdaterConfig(path string) UpdaterConfig {
	cfg := DefaultUpdaterConfig()
	if path == "" {
		path = updaterConfigPath()
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		return cfg
	}
	_ = json.Unmarshal(raw, &cfg)
	return cfg.normalized()
}

func SaveUpdaterConfig(path string, cfg UpdaterConfig) error {
	if path == "" {
		path = updaterConfigPath()
	}
	cfg = cfg.normalized()
	if err := os.MkdirAll(filepath.Dir(path), 0755); err != nil {
		return err
	}
	raw, err := json.MarshalIndent(cfg, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, raw, 0644)
}

// ParseSHA256Sums parses standard "hex_hash  filename" lines into a lowercase map.
func ParseSHA256Sums(text string) map[string]string {
	out := make(map[string]string)
	for _, raw := range strings.Split(text, "\n") {
		line := strings.TrimSpace(raw)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		fields := strings.Fields(line)
		if len(fields) < 2 {
			continue
		}
		sum := strings.ToLower(strings.TrimSpace(fields[0]))
		name := strings.TrimPrefix(strings.TrimSpace(fields[1]), "*")
		if len(sum) == 64 && name != "" {
			out[name] = sum
		}
	}
	return out
}

type githubReleaseAPI struct {
	TagName     string `json:"tag_name"`
	Name        string `json:"name"`
	HTMLURL     string `json:"html_url"`
	PublishedAt string `json:"published_at"`
	Body        string `json:"body"`
	Assets      []struct {
		Name               string `json:"name"`
		Size               int64  `json:"size"`
		BrowserDownloadURL string `json:"browser_download_url"`
	} `json:"assets"`
}

// BuildManifestFromGitHubRelease synthesizes an UpdateManifest from GitHub Releases API JSON
// plus optional SHA256SUMS text, providing full backwards compatibility with releases that
// predate update-manifest.json.
func BuildManifestFromGitHubRelease(rawJSON []byte, sha256Text string) (*UpdateManifest, error) {
	var rel githubReleaseAPI
	if err := json.Unmarshal(rawJSON, &rel); err != nil {
		return nil, fmt.Errorf("解析 GitHub Release JSON 失败: %w", err)
	}
	ver := strings.TrimSpace(rel.TagName)
	if ver == "" {
		return nil, errors.New("GitHub Release 缺少 tag_name")
	}
	sums := ParseSHA256Sums(sha256Text)

	stdVar := FirmwareVariantManifest{
		ID:    "standard",
		Label: "标准完整版 (Standard)",
		Desc:  "含全部内置字体与完整功能，推荐 128MB SPI-NAND 与 TF 卡使用",
		FWTag: "ArkEPass-RTOS-" + ver,
	}
	liteVar := FirmwareVariantManifest{
		ID:    "lite",
		Label: "大屏精简版 (Lite)",
		Desc:  "专为 B0.1 10寸价签 / 拓竹副屏优化，释放更大 DMA 池",
		FWTag: "ArkEPass-Lite-" + ver,
	}

	m := &UpdateManifest{
		Schema:      UpdateManifestSchema,
		PublishedAt: rel.PublishedAt,
		ReleaseURL:  rel.HTMLURL,
		Source:      "github_api_fallback",
		Toolbox: ToolboxUpdateInfo{
			Version: ver,
			Notes:   truncateNotes(rel.Body, 1200),
		},
		Firmware: FirmwareUpdateInfo{
			Version: ver,
			Notes:   truncateNotes(rel.Body, 1200),
		},
	}

	for _, a := range rel.Assets {
		low := strings.ToLower(a.Name)
		info := &AssetInfo{
			Name:   a.Name,
			URL:    a.BrowserDownloadURL,
			Size:   a.Size,
			SHA256: sums[a.Name],
		}
		switch {
		case strings.HasSuffix(low, ".exe") && strings.Contains(low, "flasher"):
			m.Toolbox.Asset = a.Name
			m.Toolbox.URL = a.BrowserDownloadURL
			m.Toolbox.Size = a.Size
			m.Toolbox.SHA256 = sums[a.Name]
		case strings.HasSuffix(low, ".epu") && strings.Contains(low, "lite"):
			liteVar.EPU = info
		case strings.HasSuffix(low, ".epu"):
			stdVar.EPU = info
		case strings.HasSuffix(low, ".img.zip") && strings.Contains(low, "lite"):
			liteVar.SDCard = info
		case strings.HasSuffix(low, ".img.zip"):
			stdVar.SDCard = info
		}
	}

	if stdVar.EPU != nil || stdVar.SDCard != nil {
		m.Firmware.Variants = append(m.Firmware.Variants, stdVar)
	}
	if liteVar.EPU != nil || liteVar.SDCard != nil {
		m.Firmware.Variants = append(m.Firmware.Variants, liteVar)
	}
	return m, nil
}

func truncateNotes(s string, maxRunes int) string {
	s = strings.TrimSpace(s)
	// Strip SHA-256 table at bottom of release notes to keep UI concise
	if idx := strings.Index(s, "### SHA-256"); idx > 0 {
		s = strings.TrimSpace(s[:idx])
	}
	r := []rune(s)
	if len(r) > maxRunes {
		return strings.TrimSpace(string(r[:maxRunes])) + "..."
	}
	return s
}

// FetchUpdateManifest downloads update-manifest.json (with optional mirror acceleration)
// and falls back to GitHub Releases API if the latest release does not yet contain a manifest.
func FetchUpdateManifest(client *http.Client, cfg UpdaterConfig, overrideGitHubBase, overrideAPIBase string) (*UpdateManifest, error) {
	cfg = cfg.normalized()
	if client == nil {
		client = updateHTTPClient(25 * time.Second)
	}
	ghBase := strings.TrimRight(overrideGitHubBase, "/")
	if ghBase == "" {
		ghBase = "https://github.com"
	}
	apiBase := strings.TrimRight(overrideAPIBase, "/")
	if apiBase == "" {
		apiBase = "https://api.github.com"
	}

	// 1. Custom manifest URL takes absolute precedence.
	if cfg.CustomManifest != "" {
		body, status, err := httpGetBytes(client, cfg.CustomManifest, 2*1024*1024)
		if err != nil {
			return nil, fmt.Errorf("拉取自定义更新清单失败: %w", err)
		}
		if status != http.StatusOK {
			return nil, fmt.Errorf("自定义更新清单返回 HTTP %d", status)
		}
		m, err := parseUpdateManifestBytes(body, cfg.Repo)
		if err != nil {
			return nil, err
		}
		m.Source = "custom_manifest"
		return m, nil
	}

	// 2. Primary: latest release's update-manifest.json (supports mirror prefix directly & avoids API rate limits)
	rawManifestURL := fmt.Sprintf("%s/%s/releases/latest/download/update-manifest.json", ghBase, cfg.Repo)
	manifestURL := ApplyMirrorURL(rawManifestURL, cfg.MirrorPrefix)
	body, status, manifestErr := httpGetBytes(client, manifestURL, 2*1024*1024)
	if manifestErr == nil && status == http.StatusOK {
		if m, perr := parseUpdateManifestBytes(body, cfg.Repo); perr == nil {
			m.Source = "manifest"
			return m, nil
		}
	}

	// 3. Fallback: GitHub Releases API (handles older releases without update-manifest.json)
	apiURL := fmt.Sprintf("%s/repos/%s/releases/latest", apiBase, cfg.Repo)
	apiBody, apiStatus, apiErr := httpGetBytes(client, apiURL, 2*1024*1024)
	if apiErr != nil {
		if manifestErr != nil {
			return nil, fmt.Errorf("无法连接更新服务器（可尝试配置国内加速镜像）: %w", manifestErr)
		}
		return nil, fmt.Errorf("拉取 GitHub Release 信息失败: %w", apiErr)
	}
	if apiStatus != http.StatusOK {
		return nil, fmt.Errorf("GitHub Release API 返回 HTTP %d（可稍后重试或配置加速镜像）", apiStatus)
	}

	// Try fetching SHA256SUMS if present in release assets
	shaText := ""
	var relProbe githubReleaseAPI
	if json.Unmarshal(apiBody, &relProbe) == nil {
		for _, a := range relProbe.Assets {
			if strings.EqualFold(a.Name, "SHA256SUMS") && a.BrowserDownloadURL != "" {
				sumURL := ApplyMirrorURL(a.BrowserDownloadURL, cfg.MirrorPrefix)
				if sb, sc, serr := httpGetBytes(client, sumURL, 512*1024); serr == nil && sc == http.StatusOK {
					shaText = string(sb)
				}
				break
			}
		}
	}

	return BuildManifestFromGitHubRelease(apiBody, shaText)
}

func parseUpdateManifestBytes(raw []byte, repo string) (*UpdateManifest, error) {
	var m UpdateManifest
	if err := json.Unmarshal(raw, &m); err != nil {
		return nil, fmt.Errorf("解析 update-manifest.json 失败: %w", err)
	}
	if m.Schema <= 0 {
		return nil, errors.New("update-manifest.json 缺少有效的 schema 字段")
	}
	if m.Toolbox.Version == "" && m.Firmware.Version == "" {
		return nil, errors.New("update-manifest.json 未包含软件或固件版本信息")
	}
	if m.ReleaseURL == "" && repo != "" {
		tag := m.Firmware.Version
		if tag == "" {
			tag = m.Toolbox.Version
		}
		if tag != "" {
			m.ReleaseURL = fmt.Sprintf("https://github.com/%s/releases/tag/%s", repo, tag)
		}
	}
	return &m, nil
}

func httpGetBytes(client *http.Client, rawURL string, maxBytes int64) ([]byte, int, error) {
	req, err := http.NewRequest(http.MethodGet, rawURL, nil)
	if err != nil {
		return nil, 0, err
	}
	req.Header.Set("User-Agent", "ArkEPass-Flasher/"+DisplayAppVersion())
	req.Header.Set("Accept", "application/json, text/plain, */*")
	resp, err := client.Do(req)
	if err != nil {
		return nil, 0, err
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(io.LimitReader(resp.Body, maxBytes))
	return data, resp.StatusCode, err
}

// DownloadProgressCallback reports streaming download progress.
type DownloadProgressCallback func(downloaded, total int64, pct int, speedKB int)

// DownloadFileVerified streams rawURL to dstPath via a temporary .part file,
// computes SHA-256 on the fly, verifies expectedSHA256 (if non-empty), and atomically moves into place.
func DownloadFileVerified(client *http.Client, rawURL, dstPath, expectedSHA256 string, expectedSize int64, onProg DownloadProgressCallback) (int64, string, error) {
	if client == nil {
		client = updateHTTPClient(0) // no total timeout for large files; transport handles dial/header timeouts
	}
	if err := os.MkdirAll(filepath.Dir(dstPath), 0755); err != nil {
		return 0, "", fmt.Errorf("创建下载目录失败: %w", err)
	}
	req, err := http.NewRequest(http.MethodGet, rawURL, nil)
	if err != nil {
		return 0, "", err
	}
	req.Header.Set("User-Agent", "ArkEPass-Flasher/"+DisplayAppVersion())
	resp, err := client.Do(req)
	if err != nil {
		return 0, "", fmt.Errorf("网络下载失败: %w", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return 0, "", fmt.Errorf("服务器返回 HTTP %d", resp.StatusCode)
	}

	total := resp.ContentLength
	if total <= 0 && expectedSize > 0 {
		total = expectedSize
	}

	partPath := dstPath + ".part"
	_ = os.Remove(partPath)
	f, err := os.Create(partPath)
	if err != nil {
		return 0, "", fmt.Errorf("创建临时文件失败: %w", err)
	}

	h := sha256.New()
	buf := make([]byte, 64*1024)
	var written int64
	start := time.Now()
	lastReport := time.Time{}

	cleanupFail := func(cause error) (int64, string, error) {
		_ = f.Close()
		_ = os.Remove(partPath)
		return 0, "", cause
	}

	for {
		n, rerr := resp.Body.Read(buf)
		if n > 0 {
			if _, werr := f.Write(buf[:n]); werr != nil {
				return cleanupFail(fmt.Errorf("写入磁盘失败: %w", werr))
			}
			_, _ = h.Write(buf[:n])
			written += int64(n)

			if onProg != nil && time.Since(lastReport) >= 120*time.Millisecond {
				lastReport = time.Now()
				pct := 0
				if total > 0 {
					pct = int((written * 100) / total)
					if pct > 99 {
						pct = 99
					}
				}
				elapsed := time.Since(start).Seconds()
				spd := 0
				if elapsed > 0.05 {
					spd = int(float64(written) / 1024.0 / elapsed)
				}
				onProg(written, total, pct, spd)
			}
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			return cleanupFail(fmt.Errorf("下载中断: %w", rerr))
		}
	}

	if err := f.Close(); err != nil {
		_ = os.Remove(partPath)
		return 0, "", err
	}
	if written == 0 {
		_ = os.Remove(partPath)
		return 0, "", errors.New("下载结果为空文件")
	}

	gotHash := strings.ToLower(hex.EncodeToString(h.Sum(nil)))
	wantHash := strings.ToLower(strings.TrimSpace(expectedSHA256))
	if wantHash != "" && gotHash != wantHash {
		_ = os.Remove(partPath)
		return 0, gotHash, fmt.Errorf("SHA-256 校验不匹配（期望 %s...，实际 %s...）", wantHash[:minInt(12, len(wantHash))], gotHash[:minInt(12, len(gotHash))])
	}

	_ = os.Remove(dstPath)
	if err := os.Rename(partPath, dstPath); err != nil {
		_ = os.Remove(partPath)
		return 0, gotHash, fmt.Errorf("落盘重命名失败: %w", err)
	}
	if onProg != nil {
		elapsed := time.Since(start).Seconds()
		spd := 0
		if elapsed > 0.05 {
			spd = int(float64(written) / 1024.0 / elapsed)
		}
		onProg(written, written, 100, spd)
	}
	return written, gotHash, nil
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

// sanitizePathSegment ensures version/variant strings cannot escape the cache directory.
func sanitizePathSegment(s string) string {
	s = strings.TrimSpace(s)
	s = strings.ReplaceAll(s, "\\", "_")
	s = strings.ReplaceAll(s, "/", "_")
	s = strings.ReplaceAll(s, "..", "_")
	if s == "" {
		return "unknown"
	}
	return s
}

// CachedFirmwareDir returns `<cacheRoot>/<version>/<variant>`.
func CachedFirmwareDir(cacheRoot, version, variantID string) string {
	return filepath.Join(cacheRoot, sanitizePathSegment(version), sanitizePathSegment(variantID))
}

// CachedFirmwareFilePath returns the deterministic local cache path for a firmware asset.
func CachedFirmwareFilePath(cacheRoot, version, variantID, part string) string {
	dir := CachedFirmwareDir(cacheRoot, version, variantID)
	if part == "sdcard" {
		return filepath.Join(dir, "epass-sdcard.img.zip")
	}
	return filepath.Join(dir, "epass-universal.epu")
}

// ListCachedFirmwares scans `<cacheRoot>/<version>/<variant>/` and returns entries sorted newest-first.
func ListCachedFirmwares(cacheRoot string) ([]CachedFirmwareEntry, int64) {
	if cacheRoot == "" {
		return nil, 0
	}
	verDirs, err := os.ReadDir(cacheRoot)
	if err != nil {
		return nil, 0
	}
	var out []CachedFirmwareEntry
	var grandTotal int64

	for _, vd := range verDirs {
		if !vd.IsDir() {
			continue
		}
		ver := vd.Name()
		vPath := filepath.Join(cacheRoot, ver)
		varDirs, err := os.ReadDir(vPath)
		if err != nil {
			continue
		}
		for _, sub := range varDirs {
			if !sub.IsDir() {
				continue
			}
			variantID := strings.ToLower(sub.Name())
			if variantID != "standard" && variantID != "lite" {
				continue
			}
			fullDir := filepath.Join(vPath, sub.Name())
			epuPath := filepath.Join(fullDir, "epass-universal.epu")
			sdPath := filepath.Join(fullDir, "epass-sdcard.img.zip")

			entry := CachedFirmwareEntry{
				Version: ver,
				Variant: variantID,
				Label:   variantShortLabel(variantID),
				Dir:     fullDir,
			}
			if st, err := os.Stat(epuPath); err == nil && !st.IsDir() && st.Size() > 0 {
				entry.HasEPU = true
				entry.EPUPath = epuPath
				entry.EPUSize = st.Size()
				entry.TotalBytes += st.Size()
			}
			if st, err := os.Stat(sdPath); err == nil && !st.IsDir() && st.Size() > 0 {
				entry.HasSD = true
				entry.SDPath = sdPath
				entry.SDSize = st.Size()
				entry.TotalBytes += st.Size()
			}
			if !entry.HasEPU && !entry.HasSD {
				continue
			}
			grandTotal += entry.TotalBytes
			out = append(out, entry)
		}
	}

	sort.Slice(out, func(i, j int) bool {
		cmp := CompareSemVer(out[i].Version, out[j].Version)
		if cmp != 0 {
			return cmp > 0
		}
		if out[i].Version != out[j].Version {
			return out[i].Version > out[j].Version
		}
		// standard before lite
		return out[i].Variant > out[j].Variant
	})
	return out, grandTotal
}

// ClearFirmwareCache removes cached firmware versions (optionally preserving keepVersion).
func ClearFirmwareCache(cacheRoot, keepVersion string) (int64, error) {
	if cacheRoot == "" {
		return 0, nil
	}
	entries, _ := ListCachedFirmwares(cacheRoot)
	var freed int64
	keepSan := ""
	if keepVersion != "" {
		keepSan = sanitizePathSegment(keepVersion)
	}
	verDirs, err := os.ReadDir(cacheRoot)
	if err != nil {
		if os.IsNotExist(err) {
			return 0, nil
		}
		return 0, err
	}
	sizeByVer := make(map[string]int64)
	for _, e := range entries {
		sizeByVer[e.Version] += e.TotalBytes
	}
	for _, vd := range verDirs {
		if !vd.IsDir() {
			continue
		}
		if keepSan != "" && vd.Name() == keepSan {
			continue
		}
		target := filepath.Join(cacheRoot, vd.Name())
		if err := os.RemoveAll(target); err != nil {
			return freed, err
		}
		freed += sizeByVer[vd.Name()]
	}
	return freed, nil
}

// SwapExecutableFile safely replaces a running executable on Windows/Unix:
// copies stagedNew into the target directory as `.new`, renames current -> `.old`,
// then atomically renames `.new` -> current (with rollback on error).
func SwapExecutableFile(currentExe, stagedNew string) (string, error) {
	if currentExe == "" || stagedNew == "" {
		return "", errors.New("无效的可执行文件路径")
	}
	stNew, err := os.Stat(stagedNew)
	if err != nil || stNew.IsDir() || stNew.Size() == 0 {
		return "", errors.New("新版本程序文件不存在或为空")
	}

	tmpInDir := currentExe + ".new"
	backupPath := currentExe + ".old"

	// Copy into same directory first so final rename never crosses volumes (e.g. C: -> D:).
	_ = os.Remove(tmpInDir)
	if err := copyFileExact(stagedNew, tmpInDir, 0755); err != nil {
		return "", fmt.Errorf("无法写入程序目录（目录可能受系统保护，请移至可写目录或手动下载）: %w", err)
	}

	_ = os.Remove(backupPath)
	if err := os.Rename(currentExe, backupPath); err != nil {
		_ = os.Remove(tmpInDir)
		return "", fmt.Errorf("重命名旧版程序失败: %w", err)
	}
	if err := os.Rename(tmpInDir, currentExe); err != nil {
		// Roll back immediately so user never loses the executable.
		_ = os.Rename(backupPath, currentExe)
		_ = os.Remove(tmpInDir)
		return "", fmt.Errorf("替换新版程序失败（已自动回滚）: %w", err)
	}
	return backupPath, nil
}

// CleanupOldExecutable quietly removes leftover `.old` / `.new` files after a self-update restart.
func CleanupOldExecutable(currentExe string) {
	if currentExe == "" {
		return
	}
	_ = os.Remove(currentExe + ".old")
	_ = os.Remove(currentExe + ".new")
}

func copyFileExact(src, dst string, perm os.FileMode) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.OpenFile(dst, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, perm)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		_ = out.Close()
		_ = os.Remove(dst)
		return err
	}
	return out.Close()
}

// UpdateManager coordinates manifest checking, on-demand firmware caching, and toolbox self-update.
type UpdateManager struct {
	mu sync.Mutex

	cfgPath    string
	cacheRoot  string
	updateDir  string
	httpClient *http.Client

	overrideGitHubBase string
	overrideAPIBase    string

	cfg             UpdaterConfig
	checking        bool
	downloading     bool
	downloadTask    string
	downloadPct     int
	downloadSpeedKB int
	downloadStage   string
	lastChecked     string
	lastErr         string
	manifest        *UpdateManifest
	cached          []CachedFirmwareEntry
	cacheBytes      int64
	restartPending  bool
}

func NewUpdateManager(cfgPath, cacheRoot, updateDir string) *UpdateManager {
	if cfgPath == "" {
		cfgPath = updaterConfigPath()
	}
	if cacheRoot == "" {
		cacheRoot = DefaultFirmwareCacheDir()
	}
	if updateDir == "" {
		updateDir = DefaultToolboxUpdateDir()
	}
	m := &UpdateManager{
		cfgPath:    cfgPath,
		cacheRoot:  cacheRoot,
		updateDir:  updateDir,
		httpClient: updateHTTPClient(25 * time.Second),
		cfg:        LoadUpdaterConfig(cfgPath),
	}
	m.RefreshCache()
	return m
}

func (m *UpdateManager) CacheRoot() string {
	return m.cacheRoot
}

func (m *UpdateManager) Config() UpdaterConfig {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.cfg
}

func (m *UpdateManager) UpdateConfig(cfg UpdaterConfig) error {
	cfg = cfg.normalized()
	if err := SaveUpdaterConfig(m.cfgPath, cfg); err != nil {
		return err
	}
	m.mu.Lock()
	m.cfg = cfg
	m.mu.Unlock()
	return nil
}

func (m *UpdateManager) RefreshCache() {
	list, total := ListCachedFirmwares(m.cacheRoot)
	m.mu.Lock()
	m.cached = list
	m.cacheBytes = total
	m.mu.Unlock()
}

// CheckNow synchronously checks for software & firmware updates.
func (m *UpdateManager) CheckNow(onLog func(string)) (*UpdateManifest, error) {
	m.mu.Lock()
	if m.checking {
		m.mu.Unlock()
		return nil, errors.New("正在检查更新，请稍候")
	}
	m.checking = true
	m.lastErr = ""
	cfg := m.cfg
	ghBase := m.overrideGitHubBase
	apiBase := m.overrideAPIBase
	cli := m.httpClient
	m.mu.Unlock()

	manifest, err := FetchUpdateManifest(cli, cfg, ghBase, apiBase)

	m.mu.Lock()
	m.checking = false
	m.lastChecked = time.Now().Format("15:04:05")
	if err != nil {
		m.lastErr = err.Error()
		m.mu.Unlock()
		if onLog != nil {
			onLog("[更新检测] 失败: " + err.Error())
		}
		return nil, err
	}
	m.manifest = manifest
	m.lastErr = ""
	m.mu.Unlock()

	m.RefreshCache()

	if onLog != nil {
		tbVer := manifest.Toolbox.Version
		fwVer := manifest.Firmware.Version
		msg := fmt.Sprintf("[更新检测] 云端最新：工具箱 %s / 固件 %s（来源: %s）", tbVer, fwVer, manifest.Source)
		if IsNewerVersion(DisplayAppVersion(), tbVer) {
			msg += " — 发现工具箱新版本！"
		}
		onLog(msg)
	}
	return manifest, nil
}

// CheckAsync triggers an asynchronous update check.
func (m *UpdateManager) CheckAsync(manual bool, onLog func(string)) bool {
	m.mu.Lock()
	if m.checking {
		m.mu.Unlock()
		return false
	}
	m.mu.Unlock()
	go func() {
		_, err := m.CheckNow(func(line string) {
			if manual || strings.Contains(line, "发现工具箱新版本") {
				if onLog != nil {
					onLog(line)
				}
			}
		})
		if err != nil && manual && onLog != nil {
			// Already logged by CheckNow
			_ = err
		}
	}()
	return true
}

func (m *UpdateManager) findManifestVariant(variantID string) (string, *FirmwareVariantManifest, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.manifest == nil {
		return "", nil, errors.New("尚未获取云端更新清单，请先点击「检查更新」")
	}
	for i := range m.manifest.Firmware.Variants {
		if strings.EqualFold(m.manifest.Firmware.Variants[i].ID, variantID) {
			v := m.manifest.Firmware.Variants[i]
			return m.manifest.Firmware.Version, &v, nil
		}
	}
	return "", nil, fmt.Errorf("云端清单中未找到固件分支: %s", variantID)
}

// DownloadFirmwareAsync downloads `.epu`, `.img.zip`, or both for a cloud firmware variant into local cache.
func (m *UpdateManager) DownloadFirmwareAsync(variantID, part string, onReady func(variantID, part, filePath string), onLog func(string)) error {
	variantID = strings.ToLower(strings.TrimSpace(variantID))
	part = strings.ToLower(strings.TrimSpace(part))
	if part == "" {
		part = "epu"
	}
	if part != "epu" && part != "sdcard" && part != "both" {
		return fmt.Errorf("不支持的下载类型: %s", part)
	}

	ver, vman, err := m.findManifestVariant(variantID)
	if err != nil {
		return err
	}

	type dlItem struct {
		part  string
		label string
		asset *AssetInfo
	}
	var items []dlItem
	if part == "epu" || part == "both" {
		if vman.EPU == nil || vman.EPU.URL == "" {
			return fmt.Errorf("%s 缺少板载固件 (.epu) 下载地址", vman.Label)
		}
		items = append(items, dlItem{part: "epu", label: "板载固件 (.epu)", asset: vman.EPU})
	}
	if part == "sdcard" || part == "both" {
		if vman.SDCard == nil || vman.SDCard.URL == "" {
			return fmt.Errorf("%s 缺少 TF 卡镜像 (.img.zip) 下载地址", vman.Label)
		}
		items = append(items, dlItem{part: "sdcard", label: "TF 卡镜像 (.img.zip)", asset: vman.SDCard})
	}

	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return errors.New("正在执行其他下载任务，请稍候")
	}
	m.downloading = true
	m.downloadTask = fmt.Sprintf("fw:%s:%s", variantID, part)
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	m.downloadStage = fmt.Sprintf("准备下载 %s %s...", ver, vman.Label)
	m.lastErr = ""
	cfg := m.cfg
	m.mu.Unlock()

	go func() {
		defer func() {
			m.mu.Lock()
			m.downloading = false
			m.mu.Unlock()
			m.RefreshCache()
		}()

		dlClient := updateHTTPClient(0)
		var lastFile string
		for idx, it := range items {
			dst := CachedFirmwareFilePath(m.cacheRoot, ver, variantID, it.part)
			dlURL := ApplyMirrorURL(it.asset.URL, cfg.MirrorPrefix)
			if onLog != nil {
				onLog(fmt.Sprintf("[固件下载] (%d/%d) 开始下载 %s %s -> %s", idx+1, len(items), ver, it.label, filepath.Base(dst)))
			}
			_, hash, derr := DownloadFileVerified(dlClient, dlURL, dst, it.asset.SHA256, it.asset.Size, func(done, total int64, pct, spd int) {
				overall := pct
				if len(items) > 1 {
					overall = (idx*100 + pct) / len(items)
				}
				m.mu.Lock()
				m.downloadPct = overall
				m.downloadSpeedKB = spd
				m.downloadStage = fmt.Sprintf("正在下载 %s %s (%.1f / %.1f MB · %d KB/s)",
					ver, it.label, float64(done)/(1024*1024), float64(total)/(1024*1024), spd)
				m.mu.Unlock()
			})
			if derr != nil {
				m.mu.Lock()
				m.lastErr = derr.Error()
				m.downloadStage = "下载失败: " + derr.Error()
				m.mu.Unlock()
				if onLog != nil {
					onLog("[固件下载] 失败: " + derr.Error())
				}
				return
			}
			lastFile = dst
			if onLog != nil {
				onLog(fmt.Sprintf("[固件下载] 校验通过: %s (SHA-256: %s...)", it.label, hash[:12]))
			}
		}

		m.mu.Lock()
		m.downloadPct = 100
		m.downloadStage = fmt.Sprintf("已就绪: %s %s", ver, vman.Label)
		m.mu.Unlock()
		m.RefreshCache()
		if onReady != nil {
			onReady(variantID, part, lastFile)
		}
	}()

	return nil
}

// DownloadToolboxUpdateAsync downloads the latest ArkEPass-Flasher.exe, verifies SHA-256,
// swaps the current executable safely, and invokes onSwapReady to trigger relaunch.
func (m *UpdateManager) DownloadToolboxUpdateAsync(currentExe string, onSwapReady func(exePath, newVer string), onLog func(string)) error {
	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return errors.New("正在执行其他下载任务，请稍候")
	}
	if m.manifest == nil || m.manifest.Toolbox.URL == "" {
		m.mu.Unlock()
		return errors.New("当前云端清单未提供独立工具箱 exe 下载地址，请前往 GitHub Release 页面下载")
	}
	tb := m.manifest.Toolbox
	cfg := m.cfg
	m.downloading = true
	m.downloadTask = "toolbox"
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	m.downloadStage = fmt.Sprintf("准备下载工具箱 %s...", tb.Version)
	m.lastErr = ""
	m.mu.Unlock()

	go func() {
		defer func() {
			m.mu.Lock()
			m.downloading = false
			m.mu.Unlock()
		}()

		assetName := tb.Asset
		if assetName == "" {
			assetName = "ArkEPass-Flasher-" + sanitizePathSegment(tb.Version) + ".exe"
		}
		stagedPath := filepath.Join(m.updateDir, assetName)
		dlURL := ApplyMirrorURL(tb.URL, cfg.MirrorPrefix)
		if onLog != nil {
			onLog(fmt.Sprintf("[软件更新] 开始下载工具箱 %s (%s)...", tb.Version, assetName))
		}
		dlClient := updateHTTPClient(0)
		_, hash, err := DownloadFileVerified(dlClient, dlURL, stagedPath, tb.SHA256, tb.Size, func(done, total int64, pct, spd int) {
			m.mu.Lock()
			m.downloadPct = pct
			m.downloadSpeedKB = spd
			m.downloadStage = fmt.Sprintf("正在下载工具箱 %s (%.1f / %.1f MB · %d KB/s)",
				tb.Version, float64(done)/(1024*1024), float64(total)/(1024*1024), spd)
			m.mu.Unlock()
		})
		if err != nil {
			m.mu.Lock()
			m.lastErr = err.Error()
			m.downloadStage = "软件更新下载失败: " + err.Error()
			m.mu.Unlock()
			if onLog != nil {
				onLog("[软件更新] 下载失败: " + err.Error())
			}
			return
		}
		if onLog != nil {
			onLog(fmt.Sprintf("[软件更新] 下载并校验通过 (SHA-256: %s...)，正在替换可执行文件...", hash[:12]))
		}
		m.mu.Lock()
		m.downloadStage = "SHA-256 校验通过，正在原地替换程序..."
		m.mu.Unlock()

		if _, err := SwapExecutableFile(currentExe, stagedPath); err != nil {
			m.mu.Lock()
			m.lastErr = err.Error()
			m.downloadStage = "替换失败: " + err.Error()
			m.mu.Unlock()
			if onLog != nil {
				onLog("[软件更新] 替换失败: " + err.Error())
			}
			return
		}
		_ = os.Remove(stagedPath)

		m.mu.Lock()
		m.restartPending = true
		m.downloadPct = 100
		m.downloadStage = fmt.Sprintf("更新完成（%s），正在自动重启工具箱...", tb.Version)
		m.mu.Unlock()

		if onLog != nil {
			onLog(fmt.Sprintf("[软件更新] 原地更新至 %s 成功，正在重启...", tb.Version))
		}
		if onSwapReady != nil {
			onSwapReady(currentExe, tb.Version)
		}
	}()
	return nil
}

// Snapshot builds the JSON-serializable state snapshot for the WebUI.
func (m *UpdateManager) Snapshot(localAppVer string, ota OTAStatusInfo, activeFWTag string) UpdateSnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	snap := UpdateSnapshot{
		AppVersion:      localAppVer,
		AppCommit:       AppCommit,
		Config:          m.cfg,
		MirrorPresets:   BuiltinMirrorPresets(),
		Checking:        m.checking,
		Downloading:     m.downloading,
		DownloadTask:    m.downloadTask,
		DownloadPct:     m.downloadPct,
		DownloadSpeedKB: m.downloadSpeedKB,
		DownloadStage:   m.downloadStage,
		LastChecked:     m.lastChecked,
		LastError:       m.lastErr,
		Cached:          append([]CachedFirmwareEntry(nil), m.cached...),
		CacheDir:        m.cacheRoot,
		CacheTotalBytes: m.cacheBytes,
		RestartPending:  m.restartPending,
		DeviceFirmware:  EvaluateDeviceFirmwareUpdate(ota, m.manifest),
	}

	if m.manifest != nil {
		snap.ManifestReady = true
		snap.ManifestSource = m.manifest.Source
		snap.PublishedAt = m.manifest.PublishedAt
		snap.ReleaseURL = m.manifest.ReleaseURL
		snap.ToolboxLatest = m.manifest.Toolbox
		snap.ToolboxUpdateAvail = IsNewerVersion(localAppVer, m.manifest.Toolbox.Version)
		snap.FirmwareLatestVer = m.manifest.Firmware.Version
		snap.FirmwareNotes = m.manifest.Firmware.Notes
		if activeFWTag != "" && IsNewerVersion(activeFWTag, m.manifest.Firmware.Version) {
			snap.FirmwareUpdateAvail = true
		}
		if snap.DeviceFirmware.UpdateAvailable {
			snap.FirmwareUpdateAvail = true
		}

		// Map cached status for the latest remote firmware version
		cachedMap := make(map[string]CachedFirmwareEntry)
		for _, c := range m.cached {
			if c.Version == m.manifest.Firmware.Version {
				cachedMap[c.Variant] = c
			}
		}
		for _, v := range m.manifest.Firmware.Variants {
			rv := RemoteVariantView{
				ID:     v.ID,
				Label:  v.Label,
				Desc:   v.Desc,
				FWTag:  v.FWTag,
				EPU:    v.EPU,
				SDCard: v.SDCard,
			}
			if ce, ok := cachedMap[strings.ToLower(v.ID)]; ok {
				rv.EPUCached = ce.HasEPU
				rv.SDCached = ce.HasSD
				rv.EPUPath = ce.EPUPath
				rv.SDPath = ce.SDPath
			}
			snap.FirmwareVariants = append(snap.FirmwareVariants, rv)
		}
	}
	return snap
}
