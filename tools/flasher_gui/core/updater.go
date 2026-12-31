package core

import (
	"archive/zip"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const (
	UpdateManifestSchema   = 1
	DefaultOfficialHubURL  = "https://ep.ikarosr.top"
	DefaultAppsBranch      = "store-apps"
	DefaultOperatorsBranch = "store-operators"
	DefaultThemesBranch    = "store-themes"
	hubFastTimeout         = 4 * time.Second
)

// BuiltinMirrorPreset describes a selectable GitHub download accelerator preset.
type BuiltinMirrorPreset struct {
	ID     string `json:"id"`
	Label  string `json:"label"`
	Prefix string `json:"prefix"`
}

// BuiltinMirrorPresets returns recommended mirror options for fallback downloads.
func BuiltinMirrorPresets() []BuiltinMirrorPreset {
	return []BuiltinMirrorPreset{
		{ID: "official_hub", Label: "官方国内镜像（推荐）", Prefix: DefaultOfficialHubURL},
		{ID: "direct", Label: "直连 GitHub", Prefix: ""},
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
	ThemesBranch    string `json:"themes_branch,omitempty"`
	AutoCheck       bool   `json:"auto_check"`
}

func DefaultUpdaterConfig() UpdaterConfig {
	return UpdaterConfig{
		Repo:            DefaultGitHubRepo,
		MirrorPrefix:    DefaultOfficialHubURL,
		AppsBranch:      DefaultAppsBranch,
		OperatorsBranch: DefaultOperatorsBranch,
		ThemesBranch:    DefaultThemesBranch,
		AutoCheck:       true,
	}
}

// IsHubMirror reports whether mirrorPrefix points to a self-hosted ArkEPass Hub
// (serving /api/v1/...) rather than a GitHub URL prefix proxy (e.g. ghfast.top / gh-proxy.com).
func IsHubMirror(mirrorPrefix string) bool {
	return HubBaseURL(mirrorPrefix) != ""
}

// HubBaseURL returns the normalized Hub origin (without trailing slash) if mirrorPrefix
// is a Hub mirror, or empty string for direct GitHub / prefix-concatenation proxies.
func HubBaseURL(mirrorPrefix string) string {
	p := strings.TrimRight(strings.TrimSpace(mirrorPrefix), "/")
	if p == "" {
		return ""
	}
	u, err := url.Parse(p)
	if err != nil || (u.Scheme != "http" && u.Scheme != "https") || u.Host == "" {
		return ""
	}
	if u.Path != "" && u.Path != "/" {
		return ""
	}
	host := strings.ToLower(u.Hostname())
	switch host {
	case "ghfast.top", "gh-proxy.com", "ghproxy.com", "ghproxy.net", "mirror.ghproxy.com", "ghp.ci":
		return ""
	}
	if strings.HasSuffix(host, ".ghfast.top") || strings.HasSuffix(host, ".gh-proxy.com") {
		return ""
	}
	return p
}

func hubHTTPClient(base *http.Client, timeout time.Duration) *http.Client {
	if timeout <= 0 {
		timeout = hubFastTimeout
	}
	if base == nil {
		return updateHTTPClient(timeout)
	}
	cp := *base
	if cp.Timeout <= 0 || cp.Timeout > timeout {
		cp.Timeout = timeout
	}
	return &cp
}

func (c UpdaterConfig) normalized() UpdaterConfig {
	out := c
	out.Repo = strings.Trim(strings.TrimSpace(out.Repo), "/")
	if out.Repo == "" {
		out.Repo = DefaultGitHubRepo
	}
	out.MirrorPrefix = strings.TrimSpace(out.MirrorPrefix)
	if out.MirrorPrefix != "" {
		if IsHubMirror(out.MirrorPrefix) {
			out.MirrorPrefix = strings.TrimRight(out.MirrorPrefix, "/")
		} else if !strings.HasSuffix(out.MirrorPrefix, "/") {
			out.MirrorPrefix += "/"
		}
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
	out.ThemesBranch = strings.Trim(strings.TrimSpace(out.ThemesBranch), "/")
	if out.ThemesBranch == "" {
		out.ThemesBranch = DefaultThemesBranch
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

// ToolboxUpdateInfo describes the latest desktop toolbox package (.zip or legacy .exe).
type ToolboxUpdateInfo struct {
	Version string `json:"version"`
	Asset   string `json:"asset"`
	URL     string `json:"url"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	Notes   string `json:"notes"`
}

// AndroidUpdateInfo describes the latest Android companion APK.
type AndroidUpdateInfo struct {
	Version     string `json:"version"`
	VersionCode int    `json:"version_code,omitempty"`
	Asset       string `json:"asset"`
	URL         string `json:"url"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
	Notes       string `json:"notes"`
}

// FirmwareVariantManifest describes one firmware variant (standard / lite) in the cloud manifest.
type FirmwareVariantManifest struct {
	ID     string     `json:"id"`
	Label  string     `json:"label"`
	Desc   string     `json:"desc"`
	FWTag  string     `json:"fw_tag"`
	Bundle *AssetInfo `json:"bundle,omitempty"`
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
	Android     AndroidUpdateInfo  `json:"android,omitempty"`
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
	ID        string     `json:"id"`
	Label     string     `json:"label"`
	Desc      string     `json:"desc"`
	FWTag     string     `json:"fw_tag"`
	Bundle    *AssetInfo `json:"bundle,omitempty"`
	EPU       *AssetInfo `json:"epu,omitempty"`
	SDCard    *AssetInfo `json:"sdcard,omitempty"`
	EPUCached bool       `json:"epu_cached"`
	SDCached  bool       `json:"sd_cached"`
	EPUPath   string     `json:"epu_path,omitempty"`
	SDPath    string     `json:"sd_path,omitempty"`
}

// UpdateSnapshot is serialized into /api/state for the WebUI.
type UpdateSnapshot struct {
	AppVersion          string                `json:"app_version"`
	AppCommit           string                `json:"app_commit,omitempty"`
	Config              UpdaterConfig         `json:"config"`
	MirrorPresets       []BuiltinMirrorPreset `json:"mirror_presets"`
	Checking            bool                  `json:"checking"`
	Downloading         bool                  `json:"downloading"`
	DownloadTask        string                `json:"download_task"`
	DownloadPct         int                   `json:"download_pct"`
	DownloadSpeedKB     int                   `json:"download_speed_kb"`
	DownloadStage       string                `json:"download_stage"`
	LastChecked         string                `json:"last_checked"`
	LastError           string                `json:"last_error"`
	ManifestReady       bool                  `json:"manifest_ready"`
	ManifestSource      string                `json:"manifest_source"`
	PublishedAt         string                `json:"published_at"`
	ReleaseURL          string                `json:"release_url"`
	ToolboxUpdateAvail  bool                  `json:"toolbox_update_available"`
	ToolboxLatest       ToolboxUpdateInfo     `json:"toolbox_latest"`
	AndroidUpdateAvail  bool                  `json:"android_update_available"`
	AndroidLatest       AndroidUpdateInfo     `json:"android_latest"`
	AppUpdateAvail      bool                  `json:"app_update_available"`
	AndroidCached       bool                  `json:"android_cached"`
	AndroidCachedSize   int64                 `json:"android_cached_size,omitempty"`
	FirmwareLatestVer   string                `json:"firmware_latest_version"`
	FirmwareNotes       string                `json:"firmware_notes"`
	FirmwareVariants    []RemoteVariantView   `json:"firmware_variants"`
	FirmwareUpdateAvail bool                  `json:"firmware_update_available"`
	DeviceFirmware      DeviceFirmwareStatus  `json:"device_firmware"`
	Cached              []CachedFirmwareEntry `json:"cached"`
	CacheDir            string                `json:"cache_dir"`
	CacheTotalBytes     int64                 `json:"cache_total_bytes"`
	RestartPending      bool                  `json:"restart_pending"`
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

// ApplyMirrorURL rewrites GitHub download URLs using an optional prefix-proxy mirror.
// Hub mirrors and non-GitHub URLs (such as Server B direct HTTPS links) pass through untouched.
func ApplyMirrorURL(rawURL, mirrorPrefix string) string {
	u := strings.TrimSpace(rawURL)
	p := strings.TrimSpace(mirrorPrefix)
	if u == "" || p == "" || IsHubMirror(p) {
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
	// Migrate deprecated ghfast.top mirror from older persisted configs to the official Hub.
	if strings.Contains(strings.ToLower(cfg.MirrorPrefix), "ghfast.top") {
		cfg.MirrorPrefix = DefaultOfficialHubURL
	}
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
		case strings.HasSuffix(low, ".zip") && strings.Contains(low, "desktop") && strings.Contains(low, "win"):
			m.Toolbox.Asset = a.Name
			m.Toolbox.URL = a.BrowserDownloadURL
			m.Toolbox.Size = a.Size
			m.Toolbox.SHA256 = sums[a.Name]
		case strings.HasSuffix(low, ".exe") && strings.Contains(low, "flasher") && m.Toolbox.URL == "":
			m.Toolbox.Asset = a.Name
			m.Toolbox.URL = a.BrowserDownloadURL
			m.Toolbox.Size = a.Size
			m.Toolbox.SHA256 = sums[a.Name]
		case strings.HasSuffix(low, ".apk") && (strings.Contains(low, "arkepass") || strings.Contains(low, "android") || strings.Contains(low, "companion")):
			m.Android = AndroidUpdateInfo{
				Version: ver,
				Asset:   a.Name,
				URL:     a.BrowserDownloadURL,
				Size:    a.Size,
				SHA256:  sums[a.Name],
				Notes:   truncateNotes(rel.Body, 1200),
			}
		case strings.HasSuffix(low, ".zip") && strings.Contains(low, "firmware") && strings.Contains(low, "lite"):
			liteVar.Bundle = info
		case strings.HasSuffix(low, ".zip") && strings.Contains(low, "firmware"):
			stdVar.Bundle = info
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

	if stdVar.Bundle != nil || stdVar.EPU != nil || stdVar.SDCard != nil {
		m.Firmware.Variants = append(m.Firmware.Variants, stdVar)
	}
	if liteVar.Bundle != nil || liteVar.EPU != nil || liteVar.SDCard != nil {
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

	// 1.5. Self-hosted Hub mirror (fast timeout, seamless fallback to GitHub on error).
	if hubBase := HubBaseURL(cfg.MirrorPrefix); hubBase != "" {
		if !(strings.EqualFold(hubBase, DefaultOfficialHubURL) && (overrideGitHubBase != "" || overrideAPIBase != "")) {
			hubURL := hubBase + "/api/v1/update-manifest.json"
			if body, status, herr := httpGetBytes(hubHTTPClient(client, hubFastTimeout), hubURL, 2*1024*1024); herr == nil && status == http.StatusOK {
				if m, perr := parseUpdateManifestBytes(body, cfg.Repo); perr == nil {
					m.Source = "manifest"
					return m, nil
				}
			}
		}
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
	if m.Toolbox.Version == "" && m.Android.Version == "" && m.Firmware.Version == "" {
		return nil, errors.New("update-manifest.json 未包含软件或固件版本信息")
	}
	if m.Android.Version != "" && m.Android.Notes == "" {
		if m.Firmware.Notes != "" {
			m.Android.Notes = m.Firmware.Notes
		} else {
			m.Android.Notes = m.Toolbox.Notes
		}
	}
	if m.ReleaseURL == "" && repo != "" {
		tag := m.Firmware.Version
		if tag == "" {
			tag = m.Toolbox.Version
		}
		if tag == "" {
			tag = m.Android.Version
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

func fileSHA256(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return strings.ToLower(hex.EncodeToString(h.Sum(nil))), nil
}

// ExtractToolboxExeFromZip extracts ArkEPass-Flasher.exe from a Windows Desktop ZIP package.
func ExtractToolboxExeFromZip(zipPath, outExePath string) error {
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return fmt.Errorf("打开桌面更新包失败: %w", err)
	}
	defer zr.Close()

	var target *zip.File
	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		base := strings.ToLower(filepath.Base(strings.ReplaceAll(f.Name, "\\", "/")))
		if base == "arkepass-flasher.exe" {
			target = f
			break
		}
		if target == nil && strings.HasSuffix(base, ".exe") && strings.Contains(base, "flasher") {
			target = f
		}
	}
	if target == nil {
		return errors.New("桌面更新 ZIP 中未找到 ArkEPass-Flasher.exe")
	}
	if err := os.MkdirAll(filepath.Dir(outExePath), 0755); err != nil {
		return err
	}
	rc, err := target.Open()
	if err != nil {
		return err
	}
	defer rc.Close()

	part := outExePath + ".part"
	_ = os.Remove(part)
	out, err := os.OpenFile(part, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0755)
	if err != nil {
		return err
	}
	n, err := io.Copy(out, io.LimitReader(rc, 256*1024*1024))
	if err != nil {
		_ = out.Close()
		_ = os.Remove(part)
		return fmt.Errorf("解压新版程序失败: %w", err)
	}
	if err := out.Close(); err != nil {
		_ = os.Remove(part)
		return err
	}
	if n == 0 {
		_ = os.Remove(part)
		return errors.New("解压出的新版程序为空文件")
	}
	_ = os.Remove(outExePath)
	return os.Rename(part, outExePath)
}

// seedDesktopCompanionTools copies missing xfel.exe / libusb-1.0.dll / Drivers/zadig*
// from a Desktop ZIP into targetDir on a best-effort basis (never overwrites existing files).
func seedDesktopCompanionTools(zipPath, targetDir string) {
	if targetDir == "" {
		return
	}
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return
	}
	defer zr.Close()
	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		norm := strings.TrimPrefix(strings.ReplaceAll(f.Name, "\\", "/"), "/")
		if strings.Contains(norm, "..") {
			continue
		}
		low := strings.ToLower(norm)
		want := low == "xfel.exe" || low == "libusb-1.0.dll" || strings.HasPrefix(low, "drivers/zadig")
		if !want {
			continue
		}
		dst := filepath.Join(targetDir, filepath.FromSlash(norm))
		if _, err := os.Stat(dst); err == nil {
			continue
		}
		if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
			continue
		}
		rc, err := f.Open()
		if err != nil {
			continue
		}
		part := dst + ".part"
		out, err := os.OpenFile(part, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0755)
		if err == nil {
			_, cerr := io.Copy(out, io.LimitReader(rc, 64*1024*1024))
			_ = out.Close()
			if cerr == nil {
				_ = os.Rename(part, dst)
			} else {
				_ = os.Remove(part)
			}
		}
		_ = rc.Close()
	}
}

// UnpackFirmwareBundleToCache extracts `.epu` and/or wraps `.img` (via zero-recompression zip copy)
// from a unified ArkEPass-RTOS-Firmware-<variant>-<ver>.zip into the deterministic cache layout.
func UnpackFirmwareBundleToCache(bundleZipPath, cacheRoot, version, variantID string, includeEPU, includeSD bool) (string, string, error) {
	zr, err := zip.OpenReader(bundleZipPath)
	if err != nil {
		return "", "", fmt.Errorf("打开固件包 ZIP 失败: %w", err)
	}
	defer zr.Close()

	var epuEntry, imgEntry *zip.File
	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		low := strings.ToLower(filepath.Base(strings.ReplaceAll(f.Name, "\\", "/")))
		if epuEntry == nil && strings.HasSuffix(low, ".epu") {
			epuEntry = f
		}
		if imgEntry == nil && strings.HasSuffix(low, ".img") {
			imgEntry = f
		}
	}

	var epuPath, sdPath string
	if includeEPU {
		if epuEntry == nil {
			return "", "", errors.New("固件包中未找到 .epu 板载固件")
		}
		dst := CachedFirmwareFilePath(cacheRoot, version, variantID, "epu")
		if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
			return "", "", err
		}
		rc, err := epuEntry.Open()
		if err != nil {
			return "", "", err
		}
		part := dst + ".part"
		_ = os.Remove(part)
		out, err := os.Create(part)
		if err != nil {
			_ = rc.Close()
			return "", "", err
		}
		_, cerr := io.Copy(out, io.LimitReader(rc, 128*1024*1024))
		_ = rc.Close()
		if cerr != nil {
			_ = out.Close()
			_ = os.Remove(part)
			return "", "", fmt.Errorf("提取 .epu 失败: %w", cerr)
		}
		if err := out.Close(); err != nil {
			_ = os.Remove(part)
			return "", "", err
		}
		_ = os.Remove(dst)
		if err := os.Rename(part, dst); err != nil {
			_ = os.Remove(part)
			return "", "", err
		}
		epuPath = dst
	}

	if includeSD {
		if imgEntry == nil {
			return epuPath, "", errors.New("固件包中未找到 epass-sdcard.img 镜像")
		}
		dst := CachedFirmwareFilePath(cacheRoot, version, variantID, "sdcard")
		if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
			return epuPath, "", err
		}
		part := dst + ".part"
		_ = os.Remove(part)
		out, err := os.Create(part)
		if err != nil {
			return epuPath, "", err
		}
		zw := zip.NewWriter(out)
		// Copy raw compressed stream directly without decompress/recompress overhead.
		if err := zw.Copy(imgEntry); err != nil {
			_ = zw.Close()
			_ = out.Close()
			_ = os.Remove(part)
			return epuPath, "", fmt.Errorf("缓存 TF 卡镜像失败: %w", err)
		}
		if err := zw.Close(); err != nil {
			_ = out.Close()
			_ = os.Remove(part)
			return epuPath, "", err
		}
		if err := out.Close(); err != nil {
			_ = os.Remove(part)
			return epuPath, "", err
		}
		_ = os.Remove(dst)
		if err := os.Rename(part, dst); err != nil {
			_ = os.Remove(part)
			return epuPath, "", err
		}
		sdPath = dst
	}

	return epuPath, sdPath, nil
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

	// Lightweight cache for local Android APK SHA-256 verification during 900ms Snapshot polls
	apkCachePath  string
	apkCacheSize  int64
	apkCacheModNs int64
	apkCacheWant  string
	apkCacheValid bool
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

// DownloadFirmwareAsync downloads a unified firmware bundle (`.zip`) or legacy `.epu` / `.img.zip`
// for a cloud firmware variant into local cache.
func (m *UpdateManager) DownloadFirmwareAsync(variantID, part string, onReady func(variantID, part, filePath string), onLog func(string)) error {
	variantID = strings.ToLower(strings.TrimSpace(variantID))
	part = strings.ToLower(strings.TrimSpace(part))
	if part == "" {
		part = "epu"
	}
	if part != "epu" && part != "sdcard" && part != "both" && part != "bundle" {
		return fmt.Errorf("不支持的下载类型: %s", part)
	}

	ver, vman, err := m.findManifestVariant(variantID)
	if err != nil {
		return err
	}

	// Determine whether to pull the streamlined unified bundle ZIP or legacy separate assets.
	useBundle := false
	if vman.Bundle != nil && vman.Bundle.URL != "" {
		switch part {
		case "bundle", "both":
			useBundle = true
		case "epu":
			useBundle = (vman.EPU == nil || vman.EPU.URL == "")
		case "sdcard":
			useBundle = (vman.SDCard == nil || vman.SDCard.URL == "")
		}
	}

	type dlItem struct {
		part  string
		label string
		asset *AssetInfo
	}
	var items []dlItem
	if !useBundle {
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
		if len(items) == 0 {
			return fmt.Errorf("%s 缺少可用的固件包下载地址", vman.Label)
		}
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

		if useBundle {
			tmpBundle := filepath.Join(m.updateDir, fmt.Sprintf("fw-%s-%s.bundle.zip", sanitizePathSegment(ver), sanitizePathSegment(variantID)))
			dlURL := ApplyMirrorURL(vman.Bundle.URL, cfg.MirrorPrefix)
			if onLog != nil {
				onLog(fmt.Sprintf("[固件下载] 开始下载融合固件包 %s %s (%s)...", ver, vman.Label, vman.Bundle.Name))
			}
			_, hash, derr := DownloadFileVerified(dlClient, dlURL, tmpBundle, vman.Bundle.SHA256, vman.Bundle.Size, func(done, total int64, pct, spd int) {
				m.mu.Lock()
				m.downloadPct = minInt(pct, 96)
				m.downloadSpeedKB = spd
				m.downloadStage = fmt.Sprintf("正在下载 %s 固件包 (%.1f / %.1f MB · %d KB/s)",
					ver, float64(done)/(1024*1024), float64(total)/(1024*1024), spd)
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
			m.mu.Lock()
			m.downloadPct = 98
			m.downloadStage = "SHA-256 校验通过，正在提取固件至本地缓存..."
			m.mu.Unlock()

			includeEPU := true
			includeSD := part != "epu"
			epuPath, sdPath, uerr := UnpackFirmwareBundleToCache(tmpBundle, m.cacheRoot, ver, variantID, includeEPU, includeSD)
			_ = os.Remove(tmpBundle)
			if uerr != nil {
				m.mu.Lock()
				m.lastErr = uerr.Error()
				m.downloadStage = "解包失败: " + uerr.Error()
				m.mu.Unlock()
				if onLog != nil {
					onLog("[固件下载] 解包失败: " + uerr.Error())
				}
				return
			}
			if epuPath != "" {
				lastFile = epuPath
			} else {
				lastFile = sdPath
			}
			if onLog != nil {
				onLog(fmt.Sprintf("[固件下载] 校验并提取完成 (SHA-256: %s...)", hash[:minInt(12, len(hash))]))
			}
		} else {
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
					onLog(fmt.Sprintf("[固件下载] 校验通过: %s (SHA-256: %s...)", it.label, hash[:minInt(12, len(hash))]))
				}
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

// DownloadToolboxUpdateAsync downloads the latest Windows desktop package (.zip or legacy .exe),
// verifies SHA-256, extracts ArkEPass-Flasher.exe if zipped, swaps the current executable safely,
// and invokes onSwapReady to trigger relaunch.
func (m *UpdateManager) DownloadToolboxUpdateAsync(currentExe string, onSwapReady func(exePath, newVer string), onLog func(string)) error {
	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return errors.New("正在执行其他下载任务，请稍候")
	}
	if m.manifest == nil || m.manifest.Toolbox.URL == "" {
		m.mu.Unlock()
		return errors.New("当前云端清单未提供桌面工具箱安装包地址，请前往 GitHub Release 页面下载")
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
			if strings.HasSuffix(strings.ToLower(tb.URL), ".zip") {
				assetName = "ArkEPass-Desktop-Win64-" + sanitizePathSegment(tb.Version) + ".zip"
			} else {
				assetName = "ArkEPass-Flasher-" + sanitizePathSegment(tb.Version) + ".exe"
			}
		}
		isZip := strings.HasSuffix(strings.ToLower(assetName), ".zip") || strings.HasSuffix(strings.ToLower(tb.URL), ".zip")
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
			onLog(fmt.Sprintf("[软件更新] 下载并校验通过 (SHA-256: %s...)，正在准备替换程序...", hash[:minInt(12, len(hash))]))
		}

		swapSrc := stagedPath
		extractedExe := ""
		if isZip {
			m.mu.Lock()
			m.downloadStage = "SHA-256 校验通过，正在解压新版 ArkEPass-Flasher.exe..."
			m.mu.Unlock()
			extractedExe = filepath.Join(m.updateDir, "ArkEPass-Flasher-"+sanitizePathSegment(tb.Version)+".extracted.exe")
			if err := ExtractToolboxExeFromZip(stagedPath, extractedExe); err != nil {
				_ = os.Remove(stagedPath)
				m.mu.Lock()
				m.lastErr = err.Error()
				m.downloadStage = "解压更新包失败: " + err.Error()
				m.mu.Unlock()
				if onLog != nil {
					onLog("[软件更新] 解压失败: " + err.Error())
				}
				return
			}
			seedDesktopCompanionTools(stagedPath, filepath.Dir(currentExe))
			swapSrc = extractedExe
		}

		m.mu.Lock()
		m.downloadStage = "SHA-256 校验通过，正在原地替换程序..."
		m.mu.Unlock()

		if _, err := SwapExecutableFile(currentExe, swapSrc); err != nil {
			_ = os.Remove(extractedExe)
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
		if extractedExe != "" {
			_ = os.Remove(extractedExe)
		}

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

func androidAPKAssetName(apk AndroidUpdateInfo) string {
	assetName := strings.TrimSpace(apk.Asset)
	if assetName == "" {
		assetName = "ArkEPass-Android-" + sanitizePathSegment(apk.Version) + ".apk"
	}
	if !strings.HasSuffix(strings.ToLower(assetName), ".apk") {
		assetName += ".apk"
	}
	return assetName
}

func (m *UpdateManager) checkAndroidAPKCacheLocked(apk AndroidUpdateInfo) (bool, int64) {
	if apk.URL == "" || m.updateDir == "" {
		return false, 0
	}
	stagedPath := filepath.Join(m.updateDir, androidAPKAssetName(apk))
	st, err := os.Stat(stagedPath)
	if err != nil || st.IsDir() || st.Size() <= 0 {
		m.apkCachePath = ""
		m.apkCacheSize = 0
		m.apkCacheModNs = 0
		m.apkCacheWant = ""
		m.apkCacheValid = false
		return false, 0
	}
	wantHash := strings.ToLower(strings.TrimSpace(apk.SHA256))
	modNs := st.ModTime().UnixNano()
	if m.apkCachePath == stagedPath &&
		m.apkCacheSize == st.Size() &&
		m.apkCacheModNs == modNs &&
		m.apkCacheWant == wantHash {
		if m.apkCacheValid {
			return true, st.Size()
		}
		return false, 0
	}

	valid := true
	if wantHash != "" {
		gotHash, herr := fileSHA256(stagedPath)
		valid = (herr == nil && gotHash == wantHash)
	} else if apk.Size > 0 && st.Size() != apk.Size {
		valid = false
	}
	m.apkCachePath = stagedPath
	m.apkCacheSize = st.Size()
	m.apkCacheModNs = modNs
	m.apkCacheWant = wantHash
	m.apkCacheValid = valid
	if !valid {
		return false, 0
	}
	return true, st.Size()
}

// DownloadAndroidAPKAsync downloads the latest Android APK with mirror acceleration & SHA-256
// verification (reusing an already-verified local APK if present) and invokes onAPKReady to
// launch the Android system package installer.
func (m *UpdateManager) DownloadAndroidAPKAsync(onAPKReady func(apkPath, newVer string) error, onLog func(string)) error {
	return m.DownloadAndroidAPKWithOptionsAsync(false, onAPKReady, onLog)
}

// DownloadAndroidAPKWithOptionsAsync downloads the latest Android APK using the shared firmware
// download engine (ApplyMirrorURL + DownloadFileVerified + SHA-256 verification). When force is
// true, any existing cached APK is bypassed and freshly re-downloaded.
func (m *UpdateManager) DownloadAndroidAPKWithOptionsAsync(force bool, onAPKReady func(apkPath, newVer string) error, onLog func(string)) error {
	m.mu.Lock()
	if m.downloading {
		m.mu.Unlock()
		return errors.New("正在执行其他下载任务，请稍候")
	}
	if m.manifest == nil || m.manifest.Android.URL == "" {
		m.mu.Unlock()
		return errors.New("当前云端清单暂未包含新版 APK 下载地址（若刚发版请等待 Android 流水线完成，或点击「下载页」查看）")
	}
	apk := m.manifest.Android
	cfg := m.cfg
	m.downloading = true
	m.downloadTask = "android_apk"
	m.downloadPct = 0
	m.downloadSpeedKB = 0
	if force {
		m.downloadStage = fmt.Sprintf("准备重新下载 Android APK %s...", apk.Version)
	} else {
		m.downloadStage = fmt.Sprintf("准备下载 Android 新版 %s...", apk.Version)
	}
	m.lastErr = ""
	m.mu.Unlock()

	go func() {
		defer func() {
			m.mu.Lock()
			m.downloading = false
			m.mu.Unlock()
		}()

		assetName := androidAPKAssetName(apk)
		stagedPath := filepath.Join(m.updateDir, assetName)

		// Reuse already-downloaded APK if not forced and verified on disk
		needDownload := true
		if !force {
			wantHash := strings.ToLower(strings.TrimSpace(apk.SHA256))
			if st, serr := os.Stat(stagedPath); serr == nil && !st.IsDir() && st.Size() > 0 {
				if wantHash != "" {
					if gotHash, err := fileSHA256(stagedPath); err == nil && gotHash == wantHash {
						needDownload = false
						m.mu.Lock()
						m.apkCachePath = stagedPath
						m.apkCacheSize = st.Size()
						m.apkCacheModNs = st.ModTime().UnixNano()
						m.apkCacheWant = wantHash
						m.apkCacheValid = true
						m.mu.Unlock()
						if onLog != nil {
							onLog(fmt.Sprintf("[应用更新] 命中已校验本地 APK 缓存: %s", assetName))
						}
					}
				} else if apk.Size <= 0 || st.Size() == apk.Size {
					needDownload = false
					m.mu.Lock()
					m.apkCachePath = stagedPath
					m.apkCacheSize = st.Size()
					m.apkCacheModNs = st.ModTime().UnixNano()
					m.apkCacheWant = ""
					m.apkCacheValid = true
					m.mu.Unlock()
					if onLog != nil {
						onLog(fmt.Sprintf("[应用更新] 命中本地 APK 缓存: %s", assetName))
					}
				}
			}
		}

		if needDownload {
			// Remove stale APKs in updateDir so private storage stays clean
			if entries, err := os.ReadDir(m.updateDir); err == nil {
				for _, e := range entries {
					if !e.IsDir() && strings.HasSuffix(strings.ToLower(e.Name()), ".apk") && e.Name() != assetName {
						_ = os.Remove(filepath.Join(m.updateDir, e.Name()))
					}
				}
			}
			dlURL := ApplyMirrorURL(apk.URL, cfg.MirrorPrefix)
			if onLog != nil {
				if force {
					onLog(fmt.Sprintf("[应用更新] 强制重新下载 Android APK %s (%s)...", apk.Version, assetName))
				} else {
					onLog(fmt.Sprintf("[应用更新] 开始下载 Android 新版 %s (%s)...", apk.Version, assetName))
				}
			}
			dlClient := updateHTTPClient(0)
			_, hash, err := DownloadFileVerified(dlClient, dlURL, stagedPath, apk.SHA256, apk.Size, func(done, total int64, pct, spd int) {
				m.mu.Lock()
				m.downloadPct = pct
				m.downloadSpeedKB = spd
				m.downloadStage = fmt.Sprintf("正在下载 APK %s (%.1f / %.1f MB · %d KB/s)",
					apk.Version, float64(done)/(1024*1024), float64(total)/(1024*1024), spd)
				m.mu.Unlock()
			})
			if err != nil {
				m.mu.Lock()
				m.lastErr = err.Error()
				m.downloadStage = "APK 下载失败: " + err.Error()
				m.apkCachePath = ""
				m.apkCacheValid = false
				m.mu.Unlock()
				if onLog != nil {
					onLog("[应用更新] APK 下载失败: " + err.Error())
				}
				return
			}
			if st, serr := os.Stat(stagedPath); serr == nil && !st.IsDir() && st.Size() > 0 {
				m.mu.Lock()
				m.apkCachePath = stagedPath
				m.apkCacheSize = st.Size()
				m.apkCacheModNs = st.ModTime().UnixNano()
				m.apkCacheWant = strings.ToLower(strings.TrimSpace(apk.SHA256))
				m.apkCacheValid = true
				m.mu.Unlock()
			}
			if onLog != nil {
				onLog(fmt.Sprintf("[应用更新] APK 校验通过 (SHA-256: %s...)，正在拉起系统安装界面...", hash[:minInt(12, len(hash))]))
			}
		}

		m.mu.Lock()
		m.downloadPct = 100
		m.downloadStage = "SHA-256 校验通过，正在拉起系统安装器..."
		m.mu.Unlock()

		if onAPKReady != nil {
			if err := onAPKReady(stagedPath, apk.Version); err != nil {
				m.mu.Lock()
				m.lastErr = err.Error()
				m.downloadStage = err.Error()
				m.mu.Unlock()
				if onLog != nil {
					onLog("[应用更新] 拉起安装提示: " + err.Error())
				}
				return
			}
		}

		m.mu.Lock()
		m.downloadPct = 100
		m.downloadStage = fmt.Sprintf("已拉起系统安装界面（%s），请在系统弹窗确认更新", apk.Version)
		m.mu.Unlock()
	}()
	return nil
}

// Snapshot builds the JSON-serializable state snapshot for the WebUI.
func (m *UpdateManager) Snapshot(localAppVer string, ota OTAStatusInfo, activeFWTag string) UpdateSnapshot {
	return m.SnapshotWithOptions(localAppVer, ota, activeFWTag, false)
}

// SnapshotWithOptions builds the state snapshot with optional mobile-mode filtering
// (mobile mode retains only Standard firmware OTA variants and excludes Lite).
func (m *UpdateManager) SnapshotWithOptions(localAppVer string, ota OTAStatusInfo, activeFWTag string, mobileMode bool) UpdateSnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	if strings.TrimSpace(localAppVer) == "" {
		localAppVer = DisplayAppVersion()
	}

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
		if m.manifest.Toolbox.Version != "" && IsNewerVersion(localAppVer, m.manifest.Toolbox.Version) {
			if lv := ParseSemVer(localAppVer); !lv.Valid || CompareSemVer(m.manifest.Toolbox.Version, localAppVer) > 0 {
				snap.ToolboxUpdateAvail = true
			}
		}
		snap.AndroidLatest = m.manifest.Android
		if m.manifest.Android.Version != "" && IsNewerVersion(localAppVer, m.manifest.Android.Version) {
			if lv := ParseSemVer(localAppVer); !lv.Valid || CompareSemVer(m.manifest.Android.Version, localAppVer) > 0 {
				snap.AndroidUpdateAvail = true
			}
		}
		if mobileMode {
			snap.AppUpdateAvail = snap.AndroidUpdateAvail
		} else {
			snap.AppUpdateAvail = snap.ToolboxUpdateAvail
		}
		if m.manifest.Android.URL != "" {
			snap.AndroidCached, snap.AndroidCachedSize = m.checkAndroidAPKCacheLocked(m.manifest.Android)
		}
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
			if mobileMode && strings.EqualFold(strings.TrimSpace(v.ID), "lite") {
				continue
			}
			rv := RemoteVariantView{
				ID:     v.ID,
				Label:  v.Label,
				Desc:   v.Desc,
				FWTag:  v.FWTag,
				Bundle: v.Bundle,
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
