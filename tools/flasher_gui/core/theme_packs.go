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
	"net/http"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

// OfficialThemeMeta describes one official, cloud store, or custom imported ArkEPass-RTOS visual theme.
type OfficialThemeMeta struct {
	ID        string `json:"id"`
	Index     uint8  `json:"index"`
	Name      string `json:"name"`
	Accent    string `json:"accent"`
	IsDark    bool   `json:"is_dark"`
	EasterEgg string `json:"easter_egg"`
}

// CloudThemeItem mirrors an entry in store-themes/index.json.
type CloudThemeItem struct {
	ID               string   `json:"id"`
	Name             string   `json:"name"`
	Author           string   `json:"author,omitempty"`
	Version          string   `json:"version,omitempty"`
	Description      string   `json:"description,omitempty"`
	IsDark           bool     `json:"is_dark"`
	Accent           string   `json:"accent,omitempty"`
	EasterEggName    string   `json:"easter_egg_name,omitempty"`
	LaunchDurationMS int      `json:"launch_duration_ms,omitempty"`
	Tags             []string `json:"tags,omitempty"`
	PreviewPath      string   `json:"preview_path,omitempty"`
	PreviewURL       string   `json:"preview_url,omitempty"`
	PackPath         string   `json:"pack_path,omitempty"`
	PackSize         int64    `json:"pack_size,omitempty"`
	PackSHA256       string   `json:"pack_sha256,omitempty"`
	UncompressedSize int64    `json:"uncompressed_size,omitempty"`
	FileCount        int      `json:"file_count,omitempty"`
	DownloadURL      string   `json:"download_url,omitempty"`
}

// CloudThemeIndex represents store-themes/index.json.
type CloudThemeIndex struct {
	Schema      int              `json:"schema"`
	Kind        string           `json:"kind"`
	Branch      string           `json:"branch"`
	Repo        string           `json:"repo"`
	GeneratedAt string           `json:"generated_at"`
	Total       int              `json:"total"`
	Themes      []CloudThemeItem `json:"themes"`
}

// ThemePackStatus enriches OfficialThemeMeta with local/cache/store/custom readiness status.
type ThemePackStatus struct {
	OfficialThemeMeta
	Author       string `json:"author,omitempty"`
	Version      string `json:"version,omitempty"`
	Description  string `json:"description,omitempty"`
	IsCustom     bool   `json:"is_custom"`
	IsBuiltin    bool   `json:"is_builtin"`
	IsStoreTheme bool   `json:"is_store_theme"`
	Cached       bool   `json:"cached"`
	Ready        bool   `json:"ready"`
	Downloadable bool   `json:"downloadable"`
	FileCount    int    `json:"file_count"`
	TotalBytes   int64  `json:"total_bytes"`
	PreviewURL   string `json:"preview_url,omitempty"`
	Source       string `json:"source,omitempty"`
}

var officialThemes = []OfficialThemeMeta{
	{ID: "rhine", Index: 0, Name: "莱茵生命", Accent: "#E8722A", IsDark: false, EasterEgg: "克丽斯腾"},
	{ID: "prts", Index: 1, Name: "明日方舟 PRTS", Accent: "#23ADE5", IsDark: true, EasterEgg: "普瑞赛斯"},
	{ID: "endfield", Index: 2, Name: "明日方舟：终末地", Accent: "#E0B800", IsDark: false, EasterEgg: "佩丽卡"},
	{ID: "starrail", Index: 3, Name: "崩坏：星穹铁道", Accent: "#E6C775", IsDark: true, EasterEgg: "开拓星神"},
	{ID: "zzz", Index: 4, Name: "绝区零", Accent: "#C8F900", IsDark: true, EasterEgg: "挽昼"},
	{ID: "genshin", Index: 5, Name: "原神", Accent: "#B89862", IsDark: false, EasterEgg: "天理维系者"},
	{ID: "eva", Index: 6, Name: "新世纪福音战士 · NERV", Accent: "#FF7A00", IsDark: true, EasterEgg: "初号机觉醒"},
}

var themePackCoreFiles = []string{
	"boot_logo.png",
	"intro.mp4",
	"quick_intro.mp4",
	"loop.mp4",
	"intro.jpg",
	"easter_egg.jpg",
	"epconfig.json",
	"theme.json",
}

var (
	themePacksRootMu         sync.RWMutex
	themePacksRootOverride   string
	themeCacheBaseOverride   string
	themeHTTPClientOverride  *http.Client
	themeDownloadRawBaseHook string

	cloudThemeMu        sync.RWMutex
	cloudThemeIndex     *CloudThemeIndex
	cloudThemeFetchedAt time.Time
	cloudThemeRepo      string
	cloudThemeBranch    string
	cloudThemeMirror    string
)

// ResetCloudThemeIndexCache clears the in-memory store-themes index cache.
func ResetCloudThemeIndexCache() {
	cloudThemeMu.Lock()
	cloudThemeIndex = nil
	cloudThemeFetchedAt = time.Time{}
	cloudThemeRepo = ""
	cloudThemeBranch = ""
	cloudThemeMirror = ""
	cloudThemeMu.Unlock()
}

// SetThemePacksRootOverride overrides local repo theme packs root discovery (used in tests or custom installs).
func SetThemePacksRootOverride(dir string) {
	themePacksRootMu.Lock()
	themePacksRootOverride = strings.TrimSpace(dir)
	themePacksRootMu.Unlock()
}

// SetThemeCacheRootOverride overrides the user cache base directory for official & custom theme packs (used in tests).
// When set to <dir>, official & store packs cache in <dir>/theme_packs and custom packs in <dir>/custom_themes.
func SetThemeCacheRootOverride(dir string) {
	themePacksRootMu.Lock()
	themeCacheBaseOverride = strings.TrimSpace(dir)
	themePacksRootMu.Unlock()
	ResetCloudThemeIndexCache()
}

// SetThemeDownloadTestHooks injects an HTTP client and raw GitHub base URL for deterministic unit tests.
func SetThemeDownloadTestHooks(client *http.Client, rawBase string) {
	themePacksRootMu.Lock()
	themeHTTPClientOverride = client
	themeDownloadRawBaseHook = strings.TrimSpace(rawBase)
	themePacksRootMu.Unlock()
	ResetCloudThemeIndexCache()
}

func themeCacheBaseDir() string {
	themePacksRootMu.RLock()
	ov := themeCacheBaseOverride
	themePacksRootMu.RUnlock()
	if ov != "" {
		return ov
	}
	if dir, err := os.UserCacheDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPass")
	}
	if dir, err := os.UserConfigDir(); err == nil && dir != "" {
		return filepath.Join(dir, "ArkEPass")
	}
	return filepath.Join(exeDir(), "ThemeCache")
}

// OfficialThemeCacheRoot returns the user cache directory for on-demand downloaded official & store themes.
func OfficialThemeCacheRoot() string {
	return filepath.Join(themeCacheBaseDir(), "theme_packs")
}

// CustomThemesCacheRoot returns the user cache directory for imported custom .zip themes.
func CustomThemesCacheRoot() string {
	return filepath.Join(themeCacheBaseDir(), "custom_themes")
}

// OfficialThemes returns a copy of the 6 canonical official themes in index order (0..5).
func OfficialThemes() []OfficialThemeMeta {
	out := make([]OfficialThemeMeta, len(officialThemes))
	copy(out, officialThemes)
	return out
}

// OfficialThemeByID looks up one official theme by string ID ("rhine", "prts", ...).
func OfficialThemeByID(id string) (OfficialThemeMeta, bool) {
	low := strings.ToLower(strings.TrimSpace(id))
	for _, t := range officialThemes {
		if t.ID == low {
			return t, true
		}
	}
	return OfficialThemeMeta{}, false
}

// OfficialThemeByIndex looks up one official theme by legacy index (0..5).
func OfficialThemeByIndex(idx uint8) (OfficialThemeMeta, bool) {
	for _, t := range officialThemes {
		if t.Index == idx {
			return t, true
		}
	}
	return OfficialThemeMeta{}, false
}

func resolveFlashThemeSelection(themeID string, legacyIdx *uint8) (string, uint8) {
	tid := strings.ToLower(strings.TrimSpace(themeID))
	if tid != "" {
		if IsValidThemeID(tid) {
			if meta, ok := OfficialThemeByID(tid); ok {
				return meta.ID, meta.Index
			}
			return tid, 0xFF
		}
	}
	if legacyIdx != nil {
		if meta, ok := OfficialThemeByIndex(*legacyIdx); ok {
			return meta.ID, meta.Index
		}
	}
	return "prts", 1
}

func hasThemePackDir(dir string) bool {
	if dir == "" {
		return false
	}
	st, err := os.Stat(dir)
	if err != nil || !st.IsDir() {
		return false
	}
	for _, t := range officialThemes {
		if st2, err2 := os.Stat(filepath.Join(dir, t.ID)); err2 == nil && st2.IsDir() {
			return true
		}
	}
	return false
}

// FindThemePacksRoot locates local dev/offline assets/theme_packs next to the executable or walking up from cwd.
func FindThemePacksRoot() string {
	themePacksRootMu.RLock()
	ov := themePacksRootOverride
	themePacksRootMu.RUnlock()
	if ov != "" {
		if hasThemePackDir(ov) {
			return ov
		}
		return ""
	}

	candidates := make([]string, 0, 12)
	if exe, err := os.Executable(); err == nil && exe != "" {
		eDir := filepath.Dir(exe)
		candidates = append(candidates,
			filepath.Join(eDir, "assets", "theme_packs"),
			filepath.Join(eDir, "theme_packs"),
			filepath.Join(eDir, "..", "assets", "theme_packs"),
			filepath.Join(eDir, "..", "..", "assets", "theme_packs"),
		)
	}
	if cwd, err := os.Getwd(); err == nil && cwd != "" {
		cur := cwd
		for i := 0; i < 6; i++ {
			candidates = append(candidates, filepath.Join(cur, "assets", "theme_packs"))
			parent := filepath.Dir(cur)
			if parent == cur {
				break
			}
			cur = parent
		}
	}
	for _, c := range candidates {
		if abs, err := filepath.Abs(c); err == nil && hasThemePackDir(abs) {
			return abs
		}
	}
	return ""
}

func inspectOfficialThemeDir(tdir, themeID string) (ready bool, fileCount int, totalBytes int64) {
	if tdir == "" {
		return false, 0, 0
	}
	for _, fname := range themePackCoreFiles {
		if fi, err := os.Stat(filepath.Join(tdir, fname)); err == nil && !fi.IsDir() && fi.Size() > 0 {
			fileCount++
			totalBytes += fi.Size()
		}
	}
	if themeID == "prts" {
		if fi, err := os.Stat(filepath.Join(tdir, "pr_glitch.jpg")); err == nil && !fi.IsDir() && fi.Size() > 0 {
			totalBytes += fi.Size()
		}
	}
	ready = fileCount == len(themePackCoreFiles)
	return ready, fileCount, totalBytes
}

func readThemeDirFiles(tdir string) (map[string][]byte, int64, error) {
	entries, err := os.ReadDir(tdir)
	if err != nil {
		return nil, 0, err
	}
	files := make(map[string][]byte, len(entries))
	var total int64
	for _, e := range entries {
		if e.IsDir() {
			continue
		}
		name := e.Name()
		if !isSafeThemeFilename(name) {
			continue
		}
		data, rerr := os.ReadFile(filepath.Join(tdir, name))
		if rerr != nil {
			return nil, 0, rerr
		}
		files[name] = data
		total += int64(len(data))
	}
	return files, total, nil
}

func parseThemeMetaFromJSON(themeID string, raw []byte) OfficialThemeMeta {
	meta := OfficialThemeMeta{
		ID:        themeID,
		Index:     0xFF,
		Name:      themeID,
		Accent:    "#23ADE5",
		IsDark:    true,
		EasterEgg: "",
	}
	if off, ok := OfficialThemeByID(themeID); ok {
		meta = off
	}
	if len(raw) == 0 {
		return meta
	}
	var doc struct {
		Name      string `json:"name"`
		Accent    string `json:"accent"`
		Primary   string `json:"primary"`
		IsDark    *bool  `json:"is_dark"`
		EasterEgg string `json:"easter_egg_name"`
	}
	if err := json.Unmarshal(raw, &doc); err == nil {
		if s := strings.TrimSpace(doc.Name); s != "" {
			meta.Name = s
		}
		if s := strings.TrimSpace(doc.Accent); s != "" {
			meta.Accent = s
		} else if s := strings.TrimSpace(doc.Primary); s != "" {
			meta.Accent = s
		}
		if doc.IsDark != nil {
			meta.IsDark = *doc.IsDark
		}
		if s := strings.TrimSpace(doc.EasterEgg); s != "" {
			meta.EasterEgg = s
		}
	}
	return meta
}

func sanitizeThemeID(raw string) string {
	low := strings.ToLower(strings.TrimSpace(raw))
	var b strings.Builder
	for i := 0; i < len(low) && b.Len() < 23; i++ {
		c := low[i]
		if (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' {
			b.WriteByte(c)
		} else if c == ' ' || c == '.' {
			b.WriteByte('_')
		}
	}
	out := strings.Trim(b.String(), "_-")
	if len(out) > 23 {
		out = out[:23]
	}
	return out
}

func resolveCloudThemePreviewURL(item CloudThemeItem, repo, branch, mirrorPrefix, overrideRawBase string) string {
	if strings.TrimSpace(item.PreviewURL) == "" && strings.TrimSpace(item.PreviewPath) == "" {
		return ""
	}
	return ResolveStoreAssetURL(repo, branch, item.PreviewPath, item.PreviewURL, mirrorPrefix, overrideRawBase)
}

func cachedCloudThemeSnapshot() (*CloudThemeIndex, string, string, string) {
	cloudThemeMu.RLock()
	defer cloudThemeMu.RUnlock()
	return cloudThemeIndex, cloudThemeRepo, cloudThemeBranch, cloudThemeMirror
}

// InspectLocalThemePacks scans local repo/cache official theme packs, cached/remote store-themes community packs,
// and locally imported custom .zip themes.
func InspectLocalThemePacks() (root string, list []ThemePackStatus, allReady bool) {
	root = FindThemePacksRoot()
	cacheRoot := OfficialThemeCacheRoot()
	customRoot := CustomThemesCacheRoot()

	storeIdx, storeRepo, storeBranch, storeMirror := cachedCloudThemeSnapshot()
	themePacksRootMu.RLock()
	rawBaseOv := themeDownloadRawBaseHook
	themePacksRootMu.RUnlock()

	storeByID := make(map[string]CloudThemeItem)
	if storeIdx != nil {
		for _, it := range storeIdx.Themes {
			tid := strings.ToLower(strings.TrimSpace(it.ID))
			if IsValidThemeID(tid) {
				storeByID[tid] = it
			}
		}
	}

	list = make([]ThemePackStatus, 0, len(officialThemes)+len(storeByID)+4)
	readyCount := 0
	seen := make(map[string]bool, len(officialThemes)+len(storeByID)+4)

	// 1. Official 6 themes
	for _, meta := range officialThemes {
		seen[meta.ID] = true
		st := ThemePackStatus{
			OfficialThemeMeta: meta,
			IsCustom:          false,
			IsBuiltin:         meta.ID == "prts",
			Downloadable:      true,
		}
		if si, ok := storeByID[meta.ID]; ok {
			st.IsStoreTheme = true
			st.Author = si.Author
			st.Version = si.Version
			st.Description = si.Description
			st.PreviewURL = resolveCloudThemePreviewURL(si, storeRepo, storeBranch, storeMirror, rawBaseOv)
		}
		if root != "" {
			rdy, cnt, sz := inspectOfficialThemeDir(filepath.Join(root, meta.ID), meta.ID)
			if rdy || cnt > 0 {
				st.Ready = rdy
				st.Cached = rdy
				st.FileCount = cnt
				st.TotalBytes = sz
				if rdy {
					st.Source = "repo"
				}
			}
		}
		if !st.Ready {
			rdy, cnt, sz := inspectOfficialThemeDir(filepath.Join(cacheRoot, meta.ID), meta.ID)
			if rdy || cnt > st.FileCount {
				st.Ready = rdy
				st.Cached = rdy
				st.FileCount = cnt
				st.TotalBytes = sz
				if rdy {
					st.Source = "cache"
				}
			}
		}
		if !st.Ready && st.IsBuiltin {
			st.Source = "builtin"
		} else if !st.Ready {
			st.Source = "remote"
		}
		if st.Ready {
			readyCount++
		}
		list = append(list, st)
	}

	// 2. Non-official community themes already cached under <cacheBase>/theme_packs/<id>/
	if entries, err := os.ReadDir(cacheRoot); err == nil {
		sort.Slice(entries, func(i, j int) bool { return entries[i].Name() < entries[j].Name() })
		for _, e := range entries {
			if !e.IsDir() {
				continue
			}
			tid := e.Name()
			if !IsValidThemeID(tid) || seen[tid] {
				continue
			}
			tdir := filepath.Join(cacheRoot, tid)
			files, total, rerr := readThemeDirFiles(tdir)
			if rerr != nil || len(files) == 0 {
				continue
			}
			_, hasTJ := files["theme.json"]
			_, hasEP := files["epconfig.json"]
			if !hasTJ && !hasEP {
				continue
			}
			meta := parseThemeMetaFromJSON(tid, files["theme.json"])
			st := ThemePackStatus{
				OfficialThemeMeta: meta,
				IsCustom:          false,
				IsBuiltin:         false,
				IsStoreTheme:      true,
				Cached:            true,
				Ready:             true,
				Downloadable:      true,
				FileCount:         len(files),
				TotalBytes:        total,
				Source:            "store-cache",
			}
			if si, ok := storeByID[tid]; ok {
				if si.Name != "" {
					st.Name = si.Name
				}
				if si.Accent != "" {
					st.Accent = si.Accent
				}
				st.IsDark = si.IsDark
				if si.EasterEggName != "" {
					st.EasterEgg = si.EasterEggName
				}
				st.Author = si.Author
				st.Version = si.Version
				st.Description = si.Description
				st.PreviewURL = resolveCloudThemePreviewURL(si, storeRepo, storeBranch, storeMirror, rawBaseOv)
			}
			list = append(list, st)
			seen[tid] = true
		}
	}

	// 3. Uncached community themes discovered from store-themes/index.json
	if storeIdx != nil {
		for _, si := range storeIdx.Themes {
			tid := strings.ToLower(strings.TrimSpace(si.ID))
			if !IsValidThemeID(tid) || seen[tid] {
				continue
			}
			accent := strings.TrimSpace(si.Accent)
			if accent == "" {
				accent = "#23ADE5"
			}
			name := strings.TrimSpace(si.Name)
			if name == "" {
				name = tid
			}
			list = append(list, ThemePackStatus{
				OfficialThemeMeta: OfficialThemeMeta{
					ID:        tid,
					Index:     0xFF,
					Name:      name,
					Accent:    accent,
					IsDark:    si.IsDark,
					EasterEgg: si.EasterEggName,
				},
				Author:       si.Author,
				Version:      si.Version,
				Description:  si.Description,
				IsCustom:     false,
				IsBuiltin:    false,
				IsStoreTheme: true,
				Cached:       false,
				Ready:        false,
				Downloadable: true,
				FileCount:    si.FileCount,
				TotalBytes:   si.PackSize,
				PreviewURL:   resolveCloudThemePreviewURL(si, storeRepo, storeBranch, storeMirror, rawBaseOv),
				Source:       "store",
			})
			seen[tid] = true
		}
	}

	// 4. Locally imported custom .zip themes under <cacheBase>/custom_themes/<id>/
	if entries, err := os.ReadDir(customRoot); err == nil {
		sort.Slice(entries, func(i, j int) bool { return entries[i].Name() < entries[j].Name() })
		for _, e := range entries {
			if !e.IsDir() {
				continue
			}
			tid := e.Name()
			if !IsValidThemeID(tid) || seen[tid] {
				continue
			}
			tdir := filepath.Join(customRoot, tid)
			files, total, rerr := readThemeDirFiles(tdir)
			if rerr != nil || len(files) == 0 {
				continue
			}
			_, hasTJ := files["theme.json"]
			_, hasEP := files["epconfig.json"]
			if !hasTJ && !hasEP {
				continue
			}
			meta := parseThemeMetaFromJSON(tid, files["theme.json"])
			list = append(list, ThemePackStatus{
				OfficialThemeMeta: meta,
				IsCustom:          true,
				IsBuiltin:         false,
				IsStoreTheme:      false,
				Cached:            true,
				Ready:             true,
				Downloadable:      false,
				FileCount:         len(files),
				TotalBytes:        total,
				Source:            "custom",
			})
			seen[tid] = true
		}
	}

	return root, list, readyCount == len(officialThemes)
}

func themeStoreDownloadCandidates(repo, branch, relPath, downloadURL, mirrorPrefix, overrideRawBase string) []string {
	repo = strings.Trim(strings.TrimSpace(repo), "/")
	if repo == "" {
		repo = DefaultGitHubRepo
	}
	branch = strings.Trim(strings.TrimSpace(branch), "/")
	if branch == "" {
		branch = DefaultThemesBranch
	}
	relPath = strings.TrimLeft(strings.ReplaceAll(strings.TrimSpace(relPath), "\\", "/"), "/")

	urls := make([]string, 0, 6)
	add := func(u string) {
		u = strings.TrimSpace(u)
		if u == "" {
			return
		}
		for _, existing := range urls {
			if existing == u {
				return
			}
		}
		urls = append(urls, u)
	}

	dl := strings.TrimSpace(downloadURL)
	if dl == "" && (strings.HasPrefix(relPath, "http://") || strings.HasPrefix(relPath, "https://")) {
		dl = relPath
	}
	if dl != "" {
		if overrideRawBase != "" {
			add(dl)
			return urls
		}
		if strings.TrimSpace(mirrorPrefix) != "" && !IsHubMirror(mirrorPrefix) {
			add(ApplyMirrorURL(dl, mirrorPrefix))
		}
		add(dl)
		for _, preset := range BuiltinMirrorPresets() {
			if preset.Prefix != "" && !IsHubMirror(preset.Prefix) {
				add(ApplyMirrorURL(dl, preset.Prefix))
			}
		}
		return urls
	}

	if overrideRawBase != "" {
		add(ResolveStoreAssetURL(repo, branch, relPath, "", "", overrideRawBase))
		return urls
	}
	if strings.TrimSpace(mirrorPrefix) != "" && !IsHubMirror(mirrorPrefix) {
		add(ResolveStoreAssetURL(repo, branch, relPath, "", mirrorPrefix, ""))
	}
	rawURL := BuildRawGitHubURL(repo, branch, relPath, "")
	add(rawURL)
	for _, preset := range BuiltinMirrorPresets() {
		if preset.Prefix != "" && !IsHubMirror(preset.Prefix) {
			add(ApplyMirrorURL(rawURL, preset.Prefix))
		}
	}
	jsdHost := "cdn." + "jsdelivr.net"
	add("https://" + jsdHost + "/gh/" + repo + "@" + branch + "/" + relPath)
	return urls
}

func themeDownloadCandidates(repo, relPath, mirrorPrefix, overrideRawBase string) []string {
	return themeStoreDownloadCandidates(repo, "main", relPath, "", mirrorPrefix, overrideRawBase)
}

func fetchURLWithFallback(client *http.Client, urls []string, maxBytes int64, requireJSON bool) ([]byte, error) {
	if client == nil {
		client = updateHTTPClient(30 * time.Second)
	}
	var lastErr error
	for _, u := range urls {
		body, status, err := httpGetBytes(client, u, maxBytes)
		if err != nil {
			lastErr = err
			continue
		}
		if status != http.StatusOK {
			lastErr = fmt.Errorf("HTTP %d (%s)", status, u)
			continue
		}
		if len(body) == 0 {
			lastErr = fmt.Errorf("空文件响应 (%s)", u)
			continue
		}
		if requireJSON && !json.Valid(body) {
			lastErr = fmt.Errorf("JSON 校验失败 (%s)", u)
			continue
		}
		return body, nil
	}
	if lastErr == nil {
		lastErr = errors.New("无可用下载源")
	}
	return nil, lastErr
}

func fetchThemeAssetWithFallback(client *http.Client, repo, relPath, mirrorPrefix, overrideRawBase string) ([]byte, error) {
	urls := themeDownloadCandidates(repo, relPath, mirrorPrefix, overrideRawBase)
	body, err := fetchURLWithFallback(client, urls, rfjThemeMaxSize, strings.HasSuffix(strings.ToLower(relPath), ".json"))
	if err != nil {
		return nil, fmt.Errorf("下载 %s 失败: %w", relPath, err)
	}
	return body, nil
}

// FetchCloudThemeIndex fetches and caches store-themes/index.json (with mirror & jsDelivr fallback).
func FetchCloudThemeIndex(repo, branch, mirrorPrefix string, force bool) (*CloudThemeIndex, error) {
	repo = strings.Trim(strings.TrimSpace(repo), "/")
	if repo == "" {
		repo = DefaultGitHubRepo
	}
	branch = strings.Trim(strings.TrimSpace(branch), "/")
	if branch == "" {
		branch = DefaultThemesBranch
	}

	if !force {
		cloudThemeMu.RLock()
		if cloudThemeIndex != nil &&
			cloudThemeRepo == repo &&
			cloudThemeBranch == branch &&
			time.Since(cloudThemeFetchedAt) < 5*time.Minute {
			cached := cloudThemeIndex
			cloudThemeMu.RUnlock()
			return cached, nil
		}
		cloudThemeMu.RUnlock()
	}

	themePacksRootMu.RLock()
	client := themeHTTPClientOverride
	rawBaseOv := themeDownloadRawBaseHook
	themePacksRootMu.RUnlock()

	var body []byte
	var err error
	if hubBase := HubBaseURL(mirrorPrefix); hubBase != "" {
		if !(strings.EqualFold(hubBase, DefaultOfficialHubURL) && rawBaseOv != "") {
			hubURL := hubBase + "/api/v1/store/themes/index.json"
			if b, status, herr := httpGetBytes(hubHTTPClient(client, hubFastTimeout), hubURL, 4*1024*1024); herr == nil && status == http.StatusOK && json.Valid(b) {
				body = b
			}
		}
	}
	if len(body) == 0 {
		urls := themeStoreDownloadCandidates(repo, branch, "index.json", "", mirrorPrefix, rawBaseOv)
		body, err = fetchURLWithFallback(client, urls, 4*1024*1024, true)
		if err != nil {
			return nil, fmt.Errorf("拉取 %s/index.json 失败: %w", branch, err)
		}
	}

	var idx CloudThemeIndex
	if err := json.Unmarshal(body, &idx); err != nil {
		return nil, fmt.Errorf("解析 %s/index.json 失败: %w", branch, err)
	}
	if idx.Themes == nil {
		idx.Themes = []CloudThemeItem{}
	}

	cloudThemeMu.Lock()
	cloudThemeIndex = &idx
	cloudThemeFetchedAt = time.Now()
	cloudThemeRepo = repo
	cloudThemeBranch = branch
	cloudThemeMirror = mirrorPrefix
	cloudThemeMu.Unlock()
	return &idx, nil
}

// extractThemeZipFiles safely extracts flat theme files from a zip blob (with single top-level dir stripping,
// zip-slip rejection, 7 MiB uncompressed cap, and theme.json/epconfig.json validation).
func extractThemeZipFiles(zipBytes []byte) (files map[string][]byte, commonTop string, canStrip bool, err error) {
	if len(zipBytes) == 0 {
		return nil, "", false, errors.New("主题压缩包为空")
	}
	zr, err := zip.NewReader(bytes.NewReader(zipBytes), int64(len(zipBytes)))
	if err != nil {
		return nil, "", false, fmt.Errorf("无效的 ZIP 主题压缩包: %w", err)
	}

	type rawEntry struct {
		normPath string
		zf       *zip.File
	}
	rawEntries := make([]rawEntry, 0, len(zr.File))
	for _, zf := range zr.File {
		name := strings.ReplaceAll(zf.Name, "\\", "/")
		if strings.HasPrefix(name, "/") || (len(name) >= 2 && name[1] == ':') {
			return nil, "", false, fmt.Errorf("ZIP 包含非法绝对路径: %q", zf.Name)
		}
		parts := strings.Split(name, "/")
		for _, seg := range parts {
			if seg == ".." {
				return nil, "", false, fmt.Errorf("ZIP 包含非法路径穿越 (..): %q", zf.Name)
			}
		}
		if zf.FileInfo().IsDir() || strings.HasSuffix(name, "/") {
			continue
		}
		clean := path.Clean(name)
		if clean == "." || clean == "" || strings.HasPrefix(clean, "../") || strings.HasPrefix(clean, "/") {
			return nil, "", false, fmt.Errorf("ZIP 包含非法路径: %q", zf.Name)
		}
		if strings.HasPrefix(clean, "__MACOSX/") || path.Base(clean) == ".DS_Store" || strings.HasPrefix(path.Base(clean), "._") {
			continue
		}
		rawEntries = append(rawEntries, rawEntry{normPath: clean, zf: zf})
	}
	if len(rawEntries) == 0 {
		return nil, "", false, errors.New("ZIP 主题包内未找到任何有效文件")
	}

	canStrip = true
	for _, re := range rawEntries {
		idx := strings.IndexByte(re.normPath, '/')
		if idx <= 0 {
			canStrip = false
			break
		}
		top := re.normPath[:idx]
		if commonTop == "" {
			commonTop = top
		} else if commonTop != top {
			canStrip = false
			break
		}
	}

	files = make(map[string][]byte, len(rawEntries))
	var totalBytes uint64
	for _, re := range rawEntries {
		rel := re.normPath
		if canStrip && commonTop != "" {
			rel = strings.TrimPrefix(rel, commonTop+"/")
		}
		if strings.Contains(rel, "/") {
			return nil, "", false, fmt.Errorf("主题包仅支持扁平文件结构（不支持嵌套子目录: %q）", rel)
		}
		if !isSafeThemeFilename(rel) {
			return nil, "", false, fmt.Errorf("主题包包含非法文件名: %q", rel)
		}
		if len(files) >= tpkMaxFiles {
			return nil, "", false, fmt.Errorf("主题包文件数超出上限 (%d)", tpkMaxFiles)
		}
		rc, oerr := re.zf.Open()
		if oerr != nil {
			return nil, "", false, fmt.Errorf("读取 ZIP 条目 %s 失败: %w", rel, oerr)
		}
		limited := io.LimitReader(rc, int64(rfjThemeMaxSize)+1)
		data, rerr := io.ReadAll(limited)
		_ = rc.Close()
		if rerr != nil {
			return nil, "", false, fmt.Errorf("解压 ZIP 条目 %s 失败: %w", rel, rerr)
		}
		totalBytes += uint64(len(data))
		if totalBytes > rfjThemeMaxSize {
			return nil, "", false, fmt.Errorf("主题包解压总大小超出 7 MiB 限制（无法通过 FEL TPK1 刷入）")
		}
		if strings.HasSuffix(strings.ToLower(rel), ".json") && !json.Valid(data) {
			return nil, "", false, fmt.Errorf("主题包中的 %s 不是合法 JSON", rel)
		}
		files[rel] = data
	}

	_, hasTJ := files["theme.json"]
	_, hasEP := files["epconfig.json"]
	if !hasTJ && !hasEP {
		return nil, "", false, errors.New("主题包缺少必需的 theme.json 或 epconfig.json")
	}
	return files, commonTop, canStrip, nil
}

func downloadAndUnpackStoreThemePack(item CloudThemeItem, repo, branch, mirrorPrefix string, onLog func(string)) (string, map[string][]byte, error) {
	tid := strings.ToLower(strings.TrimSpace(item.ID))
	if !IsValidThemeID(tid) {
		return "", nil, fmt.Errorf("无效的云端主题 ID: %q", item.ID)
	}
	packRel := strings.TrimSpace(item.PackPath)
	if packRel == "" && strings.TrimSpace(item.DownloadURL) == "" {
		packRel = fmt.Sprintf("themes/%s/pack.zip", tid)
	}

	themePacksRootMu.RLock()
	client := themeHTTPClientOverride
	rawBaseOv := themeDownloadRawBaseHook
	themePacksRootMu.RUnlock()

	if onLog != nil {
		onLog(fmt.Sprintf("[云端主题库] 正在从 %s 下载主题包 %s (%s)...", branch, item.Name, tid))
	}

	urls := themeStoreDownloadCandidates(repo, branch, packRel, item.DownloadURL, mirrorPrefix, rawBaseOv)
	zipBytes, err := fetchURLWithFallback(client, urls, rfjThemeMaxSize+1024*1024, false)
	if err != nil {
		return "", nil, fmt.Errorf("下载云端主题包 %s 失败: %w", tid, err)
	}

	wantSHA := strings.ToLower(strings.TrimSpace(item.PackSHA256))
	if wantSHA != "" {
		sum := sha256.Sum256(zipBytes)
		gotSHA := hex.EncodeToString(sum[:])
		if gotSHA != wantSHA {
			return "", nil, fmt.Errorf("云端主题包 %s SHA-256 校验失败 (got=%s want=%s)", tid, gotSHA[:12], wantSHA[:12])
		}
	}

	files, _, _, err := extractThemeZipFiles(zipBytes)
	if err != nil {
		return "", nil, fmt.Errorf("校验云端主题包 %s 失败: %w", tid, err)
	}
	if _, err := BuildThemePackTPK1(tid, files); err != nil {
		return "", nil, fmt.Errorf("主题包 %s TPK1 兼容性校验失败: %w", tid, err)
	}

	cacheDir := filepath.Join(OfficialThemeCacheRoot(), tid)
	_ = os.RemoveAll(cacheDir)
	if err := os.MkdirAll(cacheDir, 0o755); err != nil {
		return "", nil, fmt.Errorf("创建主题缓存目录失败: %w", err)
	}
	var totalBytes int64
	for fname, data := range files {
		if err := os.WriteFile(filepath.Join(cacheDir, fname), data, 0o644); err != nil {
			return "", nil, fmt.Errorf("写入主题缓存文件 %s 失败: %w", fname, err)
		}
		totalBytes += int64(len(data))
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[云端主题库] 已下载校验并缓存 %s (%d 文件, %.1f KiB) -> %s", tid, len(files), float64(totalBytes)/1024, cacheDir))
	}
	return cacheDir, files, nil
}

func ensureThemePackLocalWithStoreConfig(themeID, repo, themesBranch, mirrorPrefix string, onLog func(string)) (string, map[string][]byte, error) {
	tid := strings.ToLower(strings.TrimSpace(themeID))
	if !IsValidThemeID(tid) {
		return "", nil, fmt.Errorf("无效的主题 ID: %q", themeID)
	}
	if strings.TrimSpace(themesBranch) == "" {
		themesBranch = DefaultThemesBranch
	}

	_, isOfficial := OfficialThemeByID(tid)

	// 1. Local repo directory (assets/theme_packs/<id>/)
	if root := FindThemePacksRoot(); root != "" {
		tdir := filepath.Join(root, tid)
		if isOfficial {
			if rdy, _, _ := inspectOfficialThemeDir(tdir, tid); rdy {
				files, _, err := readThemeDirFiles(tdir)
				if err == nil && len(files) > 0 {
					return tdir, files, nil
				}
			}
		} else if files, _, err := readThemeDirFiles(tdir); err == nil && len(files) > 0 {
			_, hasTJ := files["theme.json"]
			_, hasEP := files["epconfig.json"]
			if hasTJ || hasEP {
				return tdir, files, nil
			}
		}
	}

	// 2. User cache (<cacheBase>/theme_packs/<id>/) — covers both official & community store themes
	cdir := filepath.Join(OfficialThemeCacheRoot(), tid)
	if isOfficial {
		if rdy, _, _ := inspectOfficialThemeDir(cdir, tid); rdy {
			files, _, err := readThemeDirFiles(cdir)
			if err == nil && len(files) > 0 {
				return cdir, files, nil
			}
		}
	} else if files, _, err := readThemeDirFiles(cdir); err == nil && len(files) > 0 {
		_, hasTJ := files["theme.json"]
		_, hasEP := files["epconfig.json"]
		if hasTJ || hasEP {
			return cdir, files, nil
		}
	}

	// 3. Imported custom theme cache (<cacheBase>/custom_themes/<id>/)
	customDir := filepath.Join(CustomThemesCacheRoot(), tid)
	if files, _, err := readThemeDirFiles(customDir); err == nil && len(files) > 0 {
		_, hasTJ := files["theme.json"]
		_, hasEP := files["epconfig.json"]
		if hasTJ || hasEP {
			return customDir, files, nil
		}
	}

	// 4. Primary online path: fetch store-themes/index.json and download themes/<id>/pack.zip
	var storeErr error
	if idx, err := FetchCloudThemeIndex(repo, themesBranch, mirrorPrefix, false); err == nil && idx != nil {
		for _, item := range idx.Themes {
			if strings.ToLower(strings.TrimSpace(item.ID)) == tid {
				dir, files, derr := downloadAndUnpackStoreThemePack(item, repo, themesBranch, mirrorPrefix, onLog)
				if derr == nil {
					return dir, files, nil
				}
				storeErr = derr
				break
			}
		}
	} else {
		storeErr = err
	}

	// 5. Fallback ONLY for official themes when store-themes is unreachable or lacks the entry
	if !isOfficial {
		if storeErr != nil {
			return "", nil, fmt.Errorf("无法获取云端主题包 %q: %w", tid, storeErr)
		}
		return "", nil, fmt.Errorf("未找到本地或云端主题包: %q", tid)
	}

	themePacksRootMu.RLock()
	client := themeHTTPClientOverride
	rawBaseOv := themeDownloadRawBaseHook
	themePacksRootMu.RUnlock()

	if onLog != nil {
		onLog(fmt.Sprintf("[主题包] store-themes 暂不可用，回退至 main 分支按需拉取官方主题 %s...", tid))
	}
	downloaded := make(map[string][]byte, len(themePackCoreFiles)+1)
	var totalBytes int64
	for _, fname := range themePackCoreFiles {
		relPath := fmt.Sprintf("assets/theme_packs/%s/%s", tid, fname)
		data, err := fetchThemeAssetWithFallback(client, repo, relPath, mirrorPrefix, rawBaseOv)
		if err != nil {
			return "", nil, fmt.Errorf("在线拉取官方主题 %s 失败: %w", tid, err)
		}
		downloaded[fname] = data
		totalBytes += int64(len(data))
	}
	if tid == "prts" {
		relPath := "assets/theme_packs/prts/pr_glitch.jpg"
		if data, err := fetchThemeAssetWithFallback(client, repo, relPath, mirrorPrefix, rawBaseOv); err == nil && len(data) > 0 {
			downloaded["pr_glitch.jpg"] = data
			totalBytes += int64(len(data))
		}
	}

	if err := os.MkdirAll(cdir, 0o755); err != nil {
		return "", nil, fmt.Errorf("创建主题缓存目录失败: %w", err)
	}
	for fname, data := range downloaded {
		if err := os.WriteFile(filepath.Join(cdir, fname), data, 0o644); err != nil {
			return "", nil, fmt.Errorf("写入主题缓存文件 %s 失败: %w", fname, err)
		}
	}
	if onLog != nil {
		onLog(fmt.Sprintf("[主题包] 已在线缓存官方主题 %s (%d 文件, %.1f KiB) -> %s", tid, len(downloaded), float64(totalBytes)/1024, cdir))
	}
	return cdir, downloaded, nil
}

func ensureThemePackLocalWithConfig(themeID, repo, mirrorPrefix string, onLog func(string)) (string, map[string][]byte, error) {
	return ensureThemePackLocalWithStoreConfig(themeID, repo, DefaultThemesBranch, mirrorPrefix, onLog)
}

// EnsureThemePackLocal returns a theme pack's local directory and files, downloading from store-themes (or main fallback) if absent.
func EnsureThemePackLocal(themeID string, onLog func(string)) (string, map[string][]byte, error) {
	return ensureThemePackLocalWithStoreConfig(themeID, DefaultGitHubRepo, DefaultThemesBranch, "", onLog)
}

func (a *AppState) themeStoreConfig() (repo, branch, mirror string) {
	repo = DefaultGitHubRepo
	branch = DefaultThemesBranch
	mirror = ""
	if a != nil && a.updater != nil {
		cfg := a.updater.Config()
		if cfg.Repo != "" {
			repo = cfg.Repo
		}
		if cfg.ThemesBranch != "" {
			branch = cfg.ThemesBranch
		}
		mirror = cfg.MirrorPrefix
	}
	return repo, branch, mirror
}

func (a *AppState) ensureThemePackLocal(themeID string, onLog func(string)) (string, map[string][]byte, error) {
	repo, branch, mirror := a.themeStoreConfig()
	return ensureThemePackLocalWithStoreConfig(themeID, repo, branch, mirror, onLog)
}

// prepareFlashThemePack attaches a TPK1 ThemePack to opts when a non-PRTS external theme is selected for FEL flash.
func (a *AppState) prepareFlashThemePack(opts *FlashOptions) error {
	if opts == nil {
		return nil
	}
	tid := strings.ToLower(strings.TrimSpace(opts.ThemeID))
	if tid == "" {
		tid = "prts"
		opts.ThemeID = tid
	}
	if tid == "prts" && len(opts.ThemePack) == 0 {
		opts.ThemePack = nil
		opts.UITheme = 1
		return nil
	}
	if len(opts.ThemePack) > 0 {
		if len(opts.ThemePack) > rfjThemeMaxSize {
			return fmt.Errorf("外置主题包超出 7 MiB 限制")
		}
		return nil
	}
	a.setProgress(2, fmt.Sprintf("准备外置主题包 %s...", tid), fmt.Sprintf("[主题包] 准备打包外置主题 %s (TPK1)...", tid))
	_, files, err := a.ensureThemePackLocal(tid, a.appendLog)
	if err != nil {
		return fmt.Errorf("获取外置主题包 %s 失败: %w", tid, err)
	}
	tpk, err := BuildThemePackTPK1(tid, files)
	if err != nil {
		return fmt.Errorf("封装外置主题包 %s (TPK1) 失败: %w", tid, err)
	}
	opts.ThemeID = tid
	opts.ThemePack = tpk
	a.appendLog(fmt.Sprintf("[主题包] 已封装 TPK1 主题包 %s (%d 文件, %d KiB)，将随 FEL 写入 1:/themes/%s/",
		tid, len(files), (len(tpk)+1023)/1024, tid))
	return nil
}

// ImportThemeZip validates, extracts, and caches a custom .zip theme pack under <cacheBase>/custom_themes/<id>/.
func ImportThemeZip(zipBytes []byte, fallbackID string) (OfficialThemeMeta, map[string][]byte, error) {
	files, commonTop, canStrip, err := extractThemeZipFiles(zipBytes)
	if err != nil {
		return OfficialThemeMeta{}, nil, err
	}

	rawID := ""
	if tj, ok := files["theme.json"]; ok {
		var doc struct {
			ID string `json:"id"`
		}
		if err := json.Unmarshal(tj, &doc); err == nil && strings.TrimSpace(doc.ID) != "" {
			rawID = doc.ID
		}
	}
	if rawID == "" && strings.TrimSpace(fallbackID) != "" {
		base := strings.TrimSuffix(filepath.Base(strings.TrimSpace(fallbackID)), filepath.Ext(strings.TrimSpace(fallbackID)))
		rawID = base
	}
	if rawID == "" && canStrip && commonTop != "" {
		rawID = commonTop
	}
	themeID := sanitizeThemeID(rawID)
	if !IsValidThemeID(themeID) {
		return OfficialThemeMeta{}, nil, fmt.Errorf("无法确定合法主题 ID（原始值 %q，需 1..23 位 [a-z0-9_-]）", rawID)
	}

	if _, err := BuildThemePackTPK1(themeID, files); err != nil {
		return OfficialThemeMeta{}, nil, err
	}

	dstDir := filepath.Join(CustomThemesCacheRoot(), themeID)
	_ = os.RemoveAll(dstDir)
	if err := os.MkdirAll(dstDir, 0o755); err != nil {
		return OfficialThemeMeta{}, nil, fmt.Errorf("创建自定义主题目录失败: %w", err)
	}
	for fname, data := range files {
		if err := os.WriteFile(filepath.Join(dstDir, fname), data, 0o644); err != nil {
			return OfficialThemeMeta{}, nil, fmt.Errorf("保存自定义主题文件 %s 失败: %w", fname, err)
		}
	}

	meta := parseThemeMetaFromJSON(themeID, files["theme.json"])
	return meta, files, nil
}

// DeleteCustomTheme deletes a cached custom theme directory (never touches repo assets/theme_packs/).
func DeleteCustomTheme(themeID string) error {
	tid := strings.ToLower(strings.TrimSpace(themeID))
	if !IsValidThemeID(tid) {
		return fmt.Errorf("无效的主题 ID: %q", themeID)
	}
	dstDir := filepath.Join(CustomThemesCacheRoot(), tid)
	if _, err := os.Stat(dstDir); err != nil {
		return fmt.Errorf("未找到已导入的自定义主题: %s", tid)
	}
	return os.RemoveAll(dstDir)
}

var (
	reUIThemeLine   = regexp.MustCompile(`(?i)UI\s+theme\s*[:->]+\s*(\d+)`)
	reUIThemeWithID = regexp.MustCompile(`(?i)UI\s+theme\s*[:->]+\s*(\d+)\s*\(\s*([a-z0-9_-]+)`)
)

// QueryDeviceThemeInfo queries the connected EPM device's active UI theme index and string ID.
func (s *AppStoreService) QueryDeviceThemeInfo() (int, string) {
	if s == nil {
		return -1, ""
	}
	out, err := s.ExecCommandTimeout("ui theme", 2500)
	if err != nil {
		return -1, ""
	}
	if m := reUIThemeWithID.FindStringSubmatch(out); len(m) >= 3 {
		idx, _ := strconv.Atoi(m[1])
		return idx, strings.ToLower(strings.TrimSpace(m[2]))
	}
	if m := reUIThemeLine.FindStringSubmatch(out); len(m) >= 2 {
		if v, perr := strconv.Atoi(m[1]); perr == nil && v >= 0 {
			if meta, ok := OfficialThemeByIndex(uint8(v)); ok {
				return v, meta.ID
			}
			return v, ""
		}
	}
	return -1, ""
}

// QueryDeviceTheme queries the connected EPM device's active UI theme index, or -1 if unavailable.
func (s *AppStoreService) QueryDeviceTheme() int {
	idx, _ := s.QueryDeviceThemeInfo()
	return idx
}

// ApplyDeviceThemeByID switches the connected EPM device to the specified string theme ID immediately.
func (s *AppStoreService) ApplyDeviceThemeByID(themeID string) (string, error) {
	if s == nil {
		return "", fmt.Errorf("EPM 服务未初始化")
	}
	tid := strings.ToLower(strings.TrimSpace(themeID))
	if !IsValidThemeID(tid) {
		return "", fmt.Errorf("无效的主题 ID: %q", themeID)
	}
	out, err := s.ExecCommandTimeout(fmt.Sprintf("ui theme %s", tid), 5000)
	if err != nil {
		return out, fmt.Errorf("切换设备主题失败: %w", err)
	}
	return out, nil
}

// ApplyDeviceTheme switches the connected EPM device to a legacy official theme index (0..5).
func (s *AppStoreService) ApplyDeviceTheme(themeIdx uint8) (string, error) {
	if s == nil {
		return "", fmt.Errorf("EPM 服务未初始化")
	}
	meta, ok := OfficialThemeByIndex(themeIdx)
	if !ok {
		return "", fmt.Errorf("无效的主题编号: %d（仅支持 0..5）", themeIdx)
	}
	return s.ApplyDeviceThemeByID(meta.ID)
}

// InstallThemePackWithStoreConfig uploads one theme pack (official, store community, or custom) or "all" official packs
// to 1:/themes/<id>/ over EPM, auto-downloading missing packs from store-themes (or main fallback) if needed.
func (s *AppStoreService) InstallThemePackWithStoreConfig(themeID string, apply bool, repo, themesBranch, mirrorPrefix string, onLog func(string)) ([]string, string, int, error) {
	if s == nil {
		return nil, "", -1, fmt.Errorf("EPM 服务未初始化")
	}
	targetID := strings.ToLower(strings.TrimSpace(themeID))
	var targetIDs []string
	if targetID == "all" {
		for _, meta := range OfficialThemes() {
			targetIDs = append(targetIDs, meta.ID)
		}
	} else {
		if !IsValidThemeID(targetID) {
			return nil, "", -1, fmt.Errorf("无效的主题 ID: %q", themeID)
		}
		targetIDs = []string{targetID}
	}

	packFiles := make(map[string]map[string][]byte, len(targetIDs))
	packNames := make(map[string]string, len(targetIDs))
	for _, tid := range targetIDs {
		_, files, err := ensureThemePackLocalWithStoreConfig(tid, repo, themesBranch, mirrorPrefix, onLog)
		if err != nil {
			return nil, "", -1, err
		}
		packFiles[tid] = files
		meta := parseThemeMetaFromJSON(tid, files["theme.json"])
		packNames[tid] = meta.Name
	}

	_, dev, _, _, _ := s.Snapshot()
	useSD := dev.SDMounted && dev.NANDTotalBytes == 0
	themesRoot := "themes"
	dispDrive := "1:"
	if useSD {
		themesRoot = "sd/themes"
		dispDrive = "0:"
	}

	installed := make([]string, 0, len(targetIDs))
	err := s.withClient(func(c *EPMClient) error {
		_ = c.Mkdir(themesRoot)
		for _, tid := range targetIDs {
			files := packFiles[tid]
			names := make([]string, 0, len(files))
			for fname := range files {
				names = append(names, fname)
			}
			sort.Strings(names)

			remoteDir := themesRoot + "/" + tid
			if merr := c.Mkdir(remoteDir); merr != nil {
				return fmt.Errorf("创建设备目录 %s/themes/%s 失败: %w", dispDrive, tid, merr)
			}
			for _, fname := range names {
				remotePath := remoteDir + "/" + fname
				if perr := c.PutFile(remotePath, files[fname]); perr != nil {
					return fmt.Errorf("推送 %s/themes/%s/%s 失败: %w", dispDrive, tid, fname, perr)
				}
			}
			installed = append(installed, tid)
			if onLog != nil {
				onLog(fmt.Sprintf("[主题包] 已推送 %s (%s) 共 %d 个文件到 %s/themes/%s/", packNames[tid], tid, len(names), dispDrive, tid))
			}
		}

		if apply && len(targetIDs) == 1 {
			tid := targetIDs[0]
			if _, cerr := c.ExecCommandTimeout(fmt.Sprintf("ui theme %s", tid), 5000); cerr != nil {
				return fmt.Errorf("主题包已推送，但切换主题失败: %w", cerr)
			}
			_, _ = c.ExecCommandTimeout("prts reload", 8000)
			if onLog != nil {
				onLog(fmt.Sprintf("[主题包] 已切换并重载主题: %s (%s)", packNames[tid], tid))
			}
		}
		return nil
	})
	if err != nil {
		return installed, "", -1, err
	}

	appliedID := ""
	appliedIdx := -1
	if apply && len(targetIDs) == 1 {
		appliedID = targetIDs[0]
		if meta, ok := OfficialThemeByID(appliedID); ok {
			appliedIdx = int(meta.Index)
		}
	}
	return installed, appliedID, appliedIdx, nil
}

// InstallThemePackWithConfig uploads one theme pack or "all" using the default themes branch.
func (s *AppStoreService) InstallThemePackWithConfig(themeID string, apply bool, repo, mirrorPrefix string, onLog func(string)) ([]string, string, int, error) {
	return s.InstallThemePackWithStoreConfig(themeID, apply, repo, DefaultThemesBranch, mirrorPrefix, onLog)
}

// InstallThemePack uploads one theme pack or "all" using default repo settings.
func (s *AppStoreService) InstallThemePack(themeID string, apply bool, onLog func(string)) ([]string, int, error) {
	installed, _, idx, err := s.InstallThemePackWithStoreConfig(themeID, apply, DefaultGitHubRepo, DefaultThemesBranch, "", onLog)
	return installed, idx, err
}

func (a *AppState) registerThemePackRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/api/themes/list", func(w http.ResponseWriter, r *http.Request) {
		root, list, allReady := InspectLocalThemePacks()
		deviceTheme := -1
		deviceThemeID := ""
		if a.appStore != nil {
			_, dev, _, _, _ := a.appStore.Snapshot()
			if dev.Connected {
				deviceTheme, deviceThemeID = a.appStore.QueryDeviceThemeInfo()
			}
		}
		a.mu.Lock()
		flashTheme := a.singleUITheme
		flashThemeID := a.singleThemeID
		if flashThemeID == "" {
			flashThemeID = "prts"
		}
		a.mu.Unlock()
		storeIdx, _, storeBranch, _ := cachedCloudThemeSnapshot()
		if storeBranch == "" {
			_, storeBranch, _ = a.themeStoreConfig()
		}
		writeJSON(w, map[string]any{
			"ok":              true,
			"packs_root":      root,
			"packs_ready":     allReady,
			"device_theme":    deviceTheme,
			"device_theme_id": deviceThemeID,
			"flash_theme":     flashTheme,
			"flash_theme_id":  flashThemeID,
			"store_loaded":    storeIdx != nil,
			"store_branch":    storeBranch,
			"themes":          list,
		})
	})

	mux.HandleFunc("/api/themes/refresh", func(w http.ResponseWriter, r *http.Request) {
		repo, branch, mirror := a.themeStoreConfig()
		idx, err := FetchCloudThemeIndex(repo, branch, mirror, true)
		if err != nil {
			a.appendLog("[云端主题库] 刷新失败: " + err.Error())
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		_, list, allReady := InspectLocalThemePacks()
		a.appendLog(fmt.Sprintf("[云端主题库] 已同步 %s/index.json（共 %d 套云端主题）", branch, len(idx.Themes)))
		writeJSON(w, map[string]any{
			"ok":           true,
			"branch":       branch,
			"total":        len(idx.Themes),
			"packs_ready":  allReady,
			"store_loaded": true,
			"themes":       list,
			"message":      fmt.Sprintf("已刷新云端主题库：共 %d 套可用主题", len(idx.Themes)),
		})
	})

	mux.HandleFunc("/api/themes/download", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ThemeID string `json:"theme_id"`
		}
		readJSON(r, &req)
		tid := strings.ToLower(strings.TrimSpace(req.ThemeID))
		if tid == "" {
			writeJSON(w, map[string]any{"error": "缺少 theme_id 参数"})
			return
		}
		var ids []string
		if tid == "all" {
			for _, m := range OfficialThemes() {
				ids = append(ids, m.ID)
			}
		} else {
			ids = []string{tid}
		}
		downloaded := make([]string, 0, len(ids))
		for _, id := range ids {
			if _, _, err := a.ensureThemePackLocal(id, a.appendLog); err != nil {
				writeJSON(w, map[string]any{"error": err.Error(), "downloaded": downloaded})
				return
			}
			downloaded = append(downloaded, id)
		}
		writeJSON(w, map[string]any{
			"ok":         true,
			"downloaded": downloaded,
			"message":    fmt.Sprintf("已下载并缓存 %d 套主题包", len(downloaded)),
		})
	})

	mux.HandleFunc("/api/themes/install", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ThemeID string `json:"theme_id"`
			Apply   bool   `json:"apply"`
		}
		readJSON(r, &req)
		if strings.TrimSpace(req.ThemeID) == "" {
			writeJSON(w, map[string]any{"error": "缺少 theme_id 参数（支持官方主题 ID、云端社区主题 ID、自定义主题 ID 或 all）"})
			return
		}
		repo, branch, mirror := a.themeStoreConfig()
		installed, appliedID, appliedIdx, err := a.appStore.InstallThemePackWithStoreConfig(req.ThemeID, req.Apply, repo, branch, mirror, a.appendLog)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error(), "installed": installed})
			return
		}
		a.invalidateFileCaches()
		msg := fmt.Sprintf("已推送 %d 套主题包到设备", len(installed))
		if appliedID != "" {
			label := appliedID
			if meta, ok := OfficialThemeByID(appliedID); ok {
				label = meta.Name
			}
			msg = fmt.Sprintf("已推送并切换主题：%s", label)
		}
		writeJSON(w, map[string]any{
			"ok":               true,
			"installed":        installed,
			"applied_theme":    appliedIdx,
			"applied_theme_id": appliedID,
			"message":          msg,
		})
	})

	mux.HandleFunc("/api/themes/apply", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Theme   *uint8 `json:"theme"`
			ThemeID string `json:"theme_id"`
		}
		readJSON(r, &req)
		tid := strings.ToLower(strings.TrimSpace(req.ThemeID))
		var idx uint8 = 0xFF
		name := tid
		if tid != "" {
			if !IsValidThemeID(tid) {
				writeJSON(w, map[string]any{"error": fmt.Sprintf("无效的主题 ID: %q", req.ThemeID)})
				return
			}
			if meta, ok := OfficialThemeByID(tid); ok {
				idx = meta.Index
				name = meta.Name
			}
		} else if req.Theme != nil {
			meta, ok := OfficialThemeByIndex(*req.Theme)
			if !ok {
				writeJSON(w, map[string]any{"error": fmt.Sprintf("无效的 theme 编号: %d", *req.Theme)})
				return
			}
			tid = meta.ID
			idx = meta.Index
			name = meta.Name
		} else {
			writeJSON(w, map[string]any{"error": "缺少有效 theme_id 或 theme 参数"})
			return
		}

		out, err := a.appStore.ApplyDeviceThemeByID(tid)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error(), "output": out})
			return
		}
		a.appendLog(fmt.Sprintf("[主题切换] 已切换设备主题 -> %s (%s)", tid, name))
		writeJSON(w, map[string]any{
			"ok":      true,
			"theme":   idx,
			"id":      tid,
			"name":    name,
			"output":  strings.TrimSpace(out),
			"message": fmt.Sprintf("已切换设备主题：%s", name),
		})
	})

	mux.HandleFunc("/api/themes/import", func(w http.ResponseWriter, r *http.Request) {
		if err := r.ParseMultipartForm(12 << 20); err != nil {
			writeJSON(w, map[string]any{"error": "解析上传表单失败: " + err.Error()})
			return
		}
		file, hdr, err := r.FormFile("file")
		if err != nil {
			writeJSON(w, map[string]any{"error": "缺少上传的主题包 file (.zip)"})
			return
		}
		defer file.Close()
		zipBytes, err := io.ReadAll(io.LimitReader(file, 10*1024*1024))
		if err != nil {
			writeJSON(w, map[string]any{"error": "读取上传文件失败: " + err.Error()})
			return
		}

		fallbackID := strings.TrimSpace(r.FormValue("theme_id"))
		if fallbackID == "" && hdr != nil {
			fallbackID = hdr.Filename
		}
		meta, files, err := ImportThemeZip(zipBytes, fallbackID)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}

		var totalBytes int64
		for _, b := range files {
			totalBytes += int64(len(b))
		}

		selectForFlash := strings.EqualFold(strings.TrimSpace(r.FormValue("select_for_flash")), "true") ||
			r.FormValue("select_for_flash") == "1"
		applyNow := strings.EqualFold(strings.TrimSpace(r.FormValue("apply")), "true") ||
			r.FormValue("apply") == "1"

		if selectForFlash {
			a.mu.Lock()
			a.singleThemeID = meta.ID
			a.singleUITheme = meta.Index
			a.mu.Unlock()
		}

		applied := false
		if applyNow && a.appStore != nil {
			_, dev, _, _, _ := a.appStore.Snapshot()
			if dev.Connected {
				repo, branch, mirror := a.themeStoreConfig()
				if _, _, _, ierr := a.appStore.InstallThemePackWithStoreConfig(meta.ID, true, repo, branch, mirror, a.appendLog); ierr != nil {
					writeJSON(w, map[string]any{
						"ok":                 true,
						"theme":              meta,
						"file_count":         len(files),
						"total_bytes":        totalBytes,
						"selected_for_flash": selectForFlash,
						"applied":            false,
						"error":              "已导入本地缓存，但推送到设备失败: " + ierr.Error(),
					})
					return
				}
				a.invalidateFileCaches()
				applied = true
			}
		}

		a.appendLog(fmt.Sprintf("[主题导入] 已导入自定义主题 %s (%s, %d 文件, %.1f KiB)", meta.Name, meta.ID, len(files), float64(totalBytes)/1024))
		msg := fmt.Sprintf("已导入自定义主题：%s (%s)", meta.Name, meta.ID)
		if applied {
			msg = fmt.Sprintf("已导入并推送应用主题：%s (%s)", meta.Name, meta.ID)
		} else if selectForFlash {
			msg = fmt.Sprintf("已导入并设为 FEL 烧录预置主题：%s (%s)", meta.Name, meta.ID)
		}
		writeJSON(w, map[string]any{
			"ok":                 true,
			"theme":              meta,
			"file_count":         len(files),
			"total_bytes":        totalBytes,
			"selected_for_flash": selectForFlash,
			"applied":            applied,
			"message":            msg,
		})
	})

	mux.HandleFunc("/api/themes/delete", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ThemeID string `json:"theme_id"`
		}
		readJSON(r, &req)
		tid := strings.ToLower(strings.TrimSpace(req.ThemeID))
		if err := DeleteCustomTheme(tid); err != nil {
			writeJSON(w, map[string]any{"error": err.Error()})
			return
		}
		a.mu.Lock()
		if a.singleThemeID == tid {
			a.singleThemeID = "prts"
			a.singleUITheme = 1
		}
		a.mu.Unlock()
		a.appendLog(fmt.Sprintf("[主题管理] 已删除本地自定义主题缓存: %s", tid))
		writeJSON(w, map[string]any{
			"ok":      true,
			"id":      tid,
			"message": fmt.Sprintf("已删除自定义主题：%s", tid),
		})
	})
}
