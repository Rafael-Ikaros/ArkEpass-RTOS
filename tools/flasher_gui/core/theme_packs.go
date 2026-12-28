package core

import (
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
)

// OfficialThemeMeta describes one of the 6 official ArkEPass-RTOS visual themes.
type OfficialThemeMeta struct {
	ID        string `json:"id"`
	Index     uint8  `json:"index"`
	Name      string `json:"name"`
	Accent    string `json:"accent"`
	IsDark    bool   `json:"is_dark"`
	EasterEgg string `json:"easter_egg"`
}

// ThemePackStatus enriches OfficialThemeMeta with local pack readiness on disk.
type ThemePackStatus struct {
	OfficialThemeMeta
	Ready      bool  `json:"ready"`
	FileCount  int   `json:"file_count"`
	TotalBytes int64 `json:"total_bytes"`
}

var officialThemes = []OfficialThemeMeta{
	{ID: "rhine", Index: 0, Name: "莱茵生命", Accent: "#E8722A", IsDark: false, EasterEgg: "克丽斯腾"},
	{ID: "prts", Index: 1, Name: "明日方舟 PRTS", Accent: "#23ADE5", IsDark: true, EasterEgg: "普瑞赛斯"},
	{ID: "endfield", Index: 2, Name: "明日方舟：终末地", Accent: "#E0B800", IsDark: false, EasterEgg: "佩丽卡"},
	{ID: "starrail", Index: 3, Name: "崩坏：星穹铁道", Accent: "#E6C775", IsDark: true, EasterEgg: "开拓星神"},
	{ID: "zzz", Index: 4, Name: "绝区零", Accent: "#C8F900", IsDark: true, EasterEgg: "挽昼"},
	{ID: "genshin", Index: 5, Name: "原神", Accent: "#B89862", IsDark: false, EasterEgg: "天理维系者"},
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
	themePacksRootMu       sync.RWMutex
	themePacksRootOverride string
)

// SetThemePacksRootOverride overrides local theme packs root discovery (used in tests or custom installs).
func SetThemePacksRootOverride(dir string) {
	themePacksRootMu.Lock()
	themePacksRootOverride = strings.TrimSpace(dir)
	themePacksRootMu.Unlock()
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

// OfficialThemeByIndex looks up one official theme by index (0..5).
func OfficialThemeByIndex(idx uint8) (OfficialThemeMeta, bool) {
	for _, t := range officialThemes {
		if t.Index == idx {
			return t, true
		}
	}
	return OfficialThemeMeta{}, false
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

// FindThemePacksRoot locates assets/theme_packs next to the executable or walking up from cwd.
func FindThemePacksRoot() string {
	themePacksRootMu.RLock()
	ov := themePacksRootOverride
	themePacksRootMu.RUnlock()
	if ov != "" && hasThemePackDir(ov) {
		return ov
	}

	candidates := make([]string, 0, 12)
	if exe, err := os.Executable(); err == nil && exe != "" {
		exeDir := filepath.Dir(exe)
		candidates = append(candidates,
			filepath.Join(exeDir, "assets", "theme_packs"),
			filepath.Join(exeDir, "theme_packs"),
			filepath.Join(exeDir, "..", "assets", "theme_packs"),
			filepath.Join(exeDir, "..", "..", "assets", "theme_packs"),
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

// InspectLocalThemePacks scans the local theme packs root and returns readiness status for all 6 themes.
func InspectLocalThemePacks() (root string, list []ThemePackStatus, allReady bool) {
	root = FindThemePacksRoot()
	list = make([]ThemePackStatus, 0, len(officialThemes))
	readyCount := 0
	for _, meta := range officialThemes {
		st := ThemePackStatus{OfficialThemeMeta: meta}
		if root != "" {
			tdir := filepath.Join(root, meta.ID)
			foundCore := 0
			var totalBytes int64
			for _, fname := range themePackCoreFiles {
				if fi, err := os.Stat(filepath.Join(tdir, fname)); err == nil && !fi.IsDir() && fi.Size() > 0 {
					foundCore++
					totalBytes += fi.Size()
				}
			}
			if meta.ID == "prts" {
				if fi, err := os.Stat(filepath.Join(tdir, "pr_glitch.jpg")); err == nil && !fi.IsDir() && fi.Size() > 0 {
					totalBytes += fi.Size()
				}
			}
			st.FileCount = foundCore
			st.TotalBytes = totalBytes
			st.Ready = foundCore == len(themePackCoreFiles)
			if st.Ready {
				readyCount++
			}
		}
		list = append(list, st)
	}
	return root, list, readyCount == len(officialThemes)
}

var reUIThemeLine = regexp.MustCompile(`(?i)UI\s+theme\s*[:->]+\s*(\d+)`)

// QueryDeviceTheme queries the connected EPM device's active UI theme index (0..5), or -1 if unavailable.
func (s *AppStoreService) QueryDeviceTheme() int {
	if s == nil {
		return -1
	}
	out, err := s.ExecCommandTimeout("ui theme", 2500)
	if err != nil {
		return -1
	}
	if m := reUIThemeLine.FindStringSubmatch(out); len(m) >= 2 {
		if v, perr := strconv.Atoi(m[1]); perr == nil && v >= 0 && v < len(officialThemes) {
			return v
		}
	}
	return -1
}

// ApplyDeviceTheme switches the connected EPM device to theme index 0..5 immediately.
func (s *AppStoreService) ApplyDeviceTheme(themeIdx uint8) (string, error) {
	if s == nil {
		return "", fmt.Errorf("EPM 服务未初始化")
	}
	meta, ok := OfficialThemeByIndex(themeIdx)
	if !ok {
		return "", fmt.Errorf("无效的主题编号: %d（仅支持 0..5）", themeIdx)
	}
	out, err := s.ExecCommandTimeout(fmt.Sprintf("ui theme %d", meta.Index), 5000)
	if err != nil {
		return out, fmt.Errorf("切换设备主题失败: %w", err)
	}
	return out, nil
}

// InstallThemePack uploads one theme pack ("rhine".."genshin") or "all" from local disk
// to 1:/themes/<id>/ over EPM. When apply==true and a single theme is installed, also runs
// `ui theme <idx>` and `prts reload`.
func (s *AppStoreService) InstallThemePack(themeID string, apply bool, onLog func(string)) ([]string, int, error) {
	if s == nil {
		return nil, -1, fmt.Errorf("EPM 服务未初始化")
	}
	root := FindThemePacksRoot()
	if root == "" {
		return nil, -1, fmt.Errorf("未找到本地主题包目录 assets/theme_packs/")
	}

	targetID := strings.ToLower(strings.TrimSpace(themeID))
	var targets []OfficialThemeMeta
	if targetID == "all" {
		targets = OfficialThemes()
	} else {
		meta, ok := OfficialThemeByID(targetID)
		if !ok {
			return nil, -1, fmt.Errorf("未知主题 ID: %q（支持 rhine/prts/endfield/starrail/zzz/genshin/all）", themeID)
		}
		targets = []OfficialThemeMeta{meta}
	}

	installed := make([]string, 0, len(targets))
	err := s.withClient(func(c *EPMClient) error {
		_ = c.Mkdir("themes")
		for _, meta := range targets {
			localDir := filepath.Join(root, meta.ID)
			files := append([]string(nil), themePackCoreFiles...)
			if meta.ID == "prts" {
				if _, serr := os.Stat(filepath.Join(localDir, "pr_glitch.jpg")); serr == nil {
					files = append(files, "pr_glitch.jpg")
				}
			}
			remoteDir := "themes/" + meta.ID
			if merr := c.Mkdir(remoteDir); merr != nil {
				return fmt.Errorf("创建设备目录 1:/%s 失败: %w", remoteDir, merr)
			}
			for _, fname := range files {
				localPath := filepath.Join(localDir, fname)
				data, rerr := os.ReadFile(localPath)
				if rerr != nil {
					return fmt.Errorf("读取本地主题文件 %s/%s 失败: %w", meta.ID, fname, rerr)
				}
				remotePath := remoteDir + "/" + fname
				if perr := c.PutFile(remotePath, data); perr != nil {
					return fmt.Errorf("推送 1:/%s 失败: %w", remotePath, perr)
				}
			}
			installed = append(installed, meta.ID)
			if onLog != nil {
				onLog(fmt.Sprintf("[主题包] 已推送 %s (%s) 共 %d 个文件到 1:/themes/%s/", meta.Name, meta.ID, len(files), meta.ID))
			}
		}

		if apply && len(targets) == 1 {
			meta := targets[0]
			if _, cerr := c.ExecCommandTimeout(fmt.Sprintf("ui theme %d", meta.Index), 5000); cerr != nil {
				return fmt.Errorf("主题包已推送，但切换主题失败: %w", cerr)
			}
			_, _ = c.ExecCommandTimeout("prts reload", 8000)
			if onLog != nil {
				onLog(fmt.Sprintf("[主题包] 已切换并重载主题: %s (%d)", meta.Name, meta.Index))
			}
		}
		return nil
	})
	if err != nil {
		return installed, -1, err
	}

	appliedIdx := -1
	if apply && len(targets) == 1 {
		appliedIdx = int(targets[0].Index)
	}
	return installed, appliedIdx, nil
}

func (a *AppState) registerThemePackRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/api/themes/list", func(w http.ResponseWriter, r *http.Request) {
		root, list, allReady := InspectLocalThemePacks()
		deviceTheme := -1
		if a.appStore != nil {
			_, dev, _, _, _ := a.appStore.Snapshot()
			if dev.Connected {
				deviceTheme = a.appStore.QueryDeviceTheme()
			}
		}
		a.mu.Lock()
		flashTheme := a.singleUITheme
		a.mu.Unlock()
		writeJSON(w, map[string]any{
			"ok":           true,
			"packs_root":   root,
			"packs_ready":  allReady,
			"device_theme": deviceTheme,
			"flash_theme":  flashTheme,
			"themes":       list,
		})
	})

	mux.HandleFunc("/api/themes/install", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ThemeID string `json:"theme_id"`
			Apply   bool   `json:"apply"`
		}
		readJSON(r, &req)
		if strings.TrimSpace(req.ThemeID) == "" {
			writeJSON(w, map[string]any{"error": "缺少 theme_id 参数（支持 rhine/prts/endfield/starrail/zzz/genshin/all）"})
			return
		}
		installed, appliedIdx, err := a.appStore.InstallThemePack(req.ThemeID, req.Apply, a.appendLog)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error(), "installed": installed})
			return
		}
		a.invalidateFileCaches()
		msg := fmt.Sprintf("已推送 %d 套主题包到设备", len(installed))
		if appliedIdx >= 0 {
			if meta, ok := OfficialThemeByIndex(uint8(appliedIdx)); ok {
				msg = fmt.Sprintf("已推送并切换主题：%s", meta.Name)
			}
		}
		writeJSON(w, map[string]any{
			"ok":            true,
			"installed":     installed,
			"applied_theme": appliedIdx,
			"message":       msg,
		})
	})

	mux.HandleFunc("/api/themes/apply", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Theme   *uint8 `json:"theme"`
			ThemeID string `json:"theme_id"`
		}
		readJSON(r, &req)
		var idx uint8
		if req.Theme != nil {
			idx = *req.Theme
		} else if meta, ok := OfficialThemeByID(req.ThemeID); ok {
			idx = meta.Index
		} else {
			writeJSON(w, map[string]any{"error": "缺少有效 theme (0..5) 或 theme_id 参数"})
			return
		}
		out, err := a.appStore.ApplyDeviceTheme(idx)
		if err != nil {
			writeJSON(w, map[string]any{"error": err.Error(), "output": out})
			return
		}
		meta, _ := OfficialThemeByIndex(idx)
		a.appendLog(fmt.Sprintf("[主题切换] 已切换设备主题 -> %d (%s)", idx, meta.Name))
		writeJSON(w, map[string]any{
			"ok":      true,
			"theme":   idx,
			"id":      meta.ID,
			"name":    meta.Name,
			"output":  strings.TrimSpace(out),
			"message": fmt.Sprintf("已切换设备主题：%s", meta.Name),
		})
	})
}
