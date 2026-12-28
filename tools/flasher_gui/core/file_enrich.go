package core

import (
	"container/list"
	"encoding/json"
	"fmt"
	"net/http"
	"net/url"
	"path"
	"strings"
	"sync"
	"time"
)

const (
	fileMetaCacheTTL   = 60 * time.Second
	thumbCacheMaxItems = 64
	thumbMaxBytes      = 2 * 1024 * 1024 // 2 MiB max single thumbnail
)

type cachedDirMeta struct {
	DisplayName string
	Subtitle    string
	Kind        string
	ThumbPath   string
	ExpiresAt   time.Time
}

type thumbCacheEntry struct {
	key         string
	contentType string
	data        []byte
}

// DeviceFileCache holds thread-safe metadata TTL cache and bounded 64-item LRU thumbnail cache.
type DeviceFileCache struct {
	mu        sync.Mutex
	meta      map[string]cachedDirMeta
	thumbList *list.List
	thumbMap  map[string]*list.Element
}

func NewDeviceFileCache() *DeviceFileCache {
	return &DeviceFileCache{
		meta:      make(map[string]cachedDirMeta),
		thumbList: list.New(),
		thumbMap:  make(map[string]*list.Element),
	}
}

func (c *DeviceFileCache) InvalidateAll() {
	if c == nil {
		return
	}
	c.mu.Lock()
	c.meta = make(map[string]cachedDirMeta)
	c.thumbList.Init()
	c.thumbMap = make(map[string]*list.Element)
	c.mu.Unlock()
}

func (c *DeviceFileCache) getMeta(key string) (cachedDirMeta, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	m, ok := c.meta[key]
	if !ok || time.Now().After(m.ExpiresAt) {
		if ok {
			delete(c.meta, key)
		}
		return cachedDirMeta{}, false
	}
	return m, true
}

func (c *DeviceFileCache) setMeta(key string, m cachedDirMeta) {
	m.ExpiresAt = time.Now().Add(fileMetaCacheTTL)
	c.mu.Lock()
	c.meta[key] = m
	c.mu.Unlock()
}

func (c *DeviceFileCache) getThumb(key string) ([]byte, string, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if elem, ok := c.thumbMap[key]; ok {
		c.thumbList.MoveToFront(elem)
		ent := elem.Value.(*thumbCacheEntry)
		return ent.data, ent.contentType, true
	}
	return nil, "", false
}

func (c *DeviceFileCache) putThumb(key, contentType string, data []byte) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if elem, ok := c.thumbMap[key]; ok {
		c.thumbList.MoveToFront(elem)
		ent := elem.Value.(*thumbCacheEntry)
		ent.contentType = contentType
		ent.data = data
		return
	}
	ent := &thumbCacheEntry{key: key, contentType: contentType, data: data}
	elem := c.thumbList.PushFront(ent)
	c.thumbMap[key] = elem
	for c.thumbList.Len() > thumbCacheMaxItems {
		back := c.thumbList.Back()
		if back == nil {
			break
		}
		old := back.Value.(*thumbCacheEntry)
		delete(c.thumbMap, old.key)
		c.thumbList.Remove(back)
	}
}

var builtinAppDisplayNames = map[string]string{
	"quick_start":        "快速上手",
	"system_maintenance": "系统维护",
	"fido_key":           "物理安全密钥",
	"video_player":       "视频播放器",
	"image_viewer":       "图片查看器",
	"ebook_reader":       "电子书阅读器",
	"usb_cast":           "USB 副屏投屏",
	"pc_monitor":         "电脑性能监控",
	"bilibili":           "bilibili",
	"bambu_panel":        "拓竹副屏",
	"flappy_bird":        "Flappy Bird",
	"game_2048":          "2048",
	"snake":              "贪吃蛇",
	"tetris":             "俄罗斯方块",
	"epniccc":            "EP-NICCC",
	"lilith_pet":         "莉莉丝桌宠",
}

func lookupAppDisplayName(slug string, appStore *AppStoreService) string {
	low := strings.ToLower(strings.TrimSpace(slug))
	if name, ok := builtinAppDisplayNames[low]; ok {
		return name
	}
	if appStore != nil {
		cat, _, _, _, _ := appStore.Snapshot()
		for _, item := range cat {
			if strings.EqualFold(item.Manifest.Slug, low) && strings.TrimSpace(item.Manifest.Name) != "" {
				return strings.TrimSpace(item.Manifest.Name)
			}
		}
	}
	return ""
}

func thumbContentType(p string) (string, bool) {
	switch strings.ToLower(path.Ext(p)) {
	case ".jpg", ".jpeg":
		return "image/jpeg", true
	case ".png":
		return "image/png", true
	case ".bmp":
		return "image/bmp", true
	case ".gif":
		return "image/gif", true
	case ".webp":
		return "image/webp", true
	default:
		return "", false
	}
}

func isVideoExt(p string) bool {
	switch strings.ToLower(path.Ext(p)) {
	case ".mp4", ".avi", ".mkv", ".mov", ".h264":
		return true
	default:
		return false
	}
}

func makeThumbURL(devicePath string) string {
	if strings.TrimSpace(devicePath) == "" {
		return ""
	}
	return "/api/files/thumb?path=" + url.QueryEscape(devicePath)
}

func normalizedParentSection(dispPath string) string {
	p := strings.TrimSuffix(strings.ToLower(strings.TrimSpace(dispPath)), "/")
	if strings.HasPrefix(p, "1:/") {
		p = strings.TrimPrefix(p, "1:/")
	} else if strings.HasPrefix(p, "0:/") {
		p = strings.TrimPrefix(p, "0:/")
	}
	return p
}

// EnrichFileEntries annotates EPM file entries with human-readable Chinese display names,
// subtitles, semantic kinds, and thumbnail URLs using a TTL metadata cache.
func EnrichFileEntries(cache *DeviceFileCache, appStore *AppStoreService, dirDisplayPath string, entries []EPMFileEntry) []EPMFileEntry {
	if len(entries) == 0 {
		return entries
	}
	out := make([]EPMFileEntry, len(entries))
	copy(out, entries)

	section := normalizedParentSection(dirDisplayPath)
	needClient := false
	for i := range out {
		e := &out[i]
		if e.IsDir {
			e.Kind = "dir"
		} else if _, isImg := thumbContentType(e.Name); isImg {
			e.Kind = "image"
			e.ThumbURL = makeThumbURL(e.Path)
		} else if isVideoExt(e.Name) {
			e.Kind = "video"
		} else {
			e.Kind = "file"
		}

		switch section {
		case "assets":
			if e.IsDir {
				e.Kind = "operator"
				if cache != nil {
					if m, ok := cache.getMeta(e.Path); ok {
						e.DisplayName = m.DisplayName
						e.Subtitle = m.Subtitle
						e.ThumbURL = makeThumbURL(m.ThumbPath)
						continue
					}
				}
				needClient = true
			}
		case "apps":
			if e.IsDir {
				e.Kind = "app"
				if cache != nil {
					if m, ok := cache.getMeta(e.Path); ok {
						e.DisplayName = m.DisplayName
						e.Subtitle = m.Subtitle
						e.ThumbURL = makeThumbURL(m.ThumbPath)
						continue
					}
				}
				if dn := lookupAppDisplayName(e.Name, appStore); dn != "" {
					e.DisplayName = dn
				}
				needClient = true
			} else if strings.EqualFold(path.Ext(e.Name), ".epapp") {
				e.Kind = "app"
				slug := strings.TrimSuffix(e.Name, path.Ext(e.Name))
				if dn := lookupAppDisplayName(slug, appStore); dn != "" {
					e.DisplayName = dn
				}
			}
		case "themes":
			if e.IsDir {
				e.Kind = "theme"
				if meta, ok := OfficialThemeByID(e.Name); ok {
					e.DisplayName = meta.Name
					e.Subtitle = "彩蛋：" + meta.EasterEgg
				}
				if cache != nil {
					if m, ok := cache.getMeta(e.Path); ok {
						if m.DisplayName != "" {
							e.DisplayName = m.DisplayName
						}
						if m.Subtitle != "" {
							e.Subtitle = m.Subtitle
						}
						e.ThumbURL = makeThumbURL(m.ThumbPath)
						continue
					}
				}
				needClient = true
			}
		case "dispimg":
			if !e.IsDir {
				if _, isImg := thumbContentType(e.Name); isImg {
					e.Kind = "image"
					e.ThumbURL = makeThumbURL(e.Path)
				}
			}
		}
	}

	if !needClient || appStore == nil {
		return out
	}

	_ = appStore.withClient(func(c *EPMClient) error {
		for i := range out {
			e := &out[i]
			if !e.IsDir {
				continue
			}
			if cache != nil {
				if _, ok := cache.getMeta(e.Path); ok {
					continue
				}
			}
			_, dispDir, epmDir, nerr := NormalizeEPMFilePath(e.Path)
			if nerr != nil || epmDir == "" {
				continue
			}

			switch section {
			case "assets":
				meta := cachedDirMeta{Kind: "operator"}
				if raw, gerr := c.GetFile(epmDir + "/epconfig.json"); gerr == nil && len(raw) > 0 {
					var cfg struct {
						Name        string `json:"name"`
						Description string `json:"description"`
					}
					if json.Unmarshal(raw, &cfg) == nil {
						meta.DisplayName = strings.TrimSpace(cfg.Name)
						meta.Subtitle = strings.TrimSpace(cfg.Description)
					}
				}
				for _, cand := range []string{"intro.jpg", "icon.png", "cover.jpg"} {
					if sz, isDir, serr := c.StatPath(epmDir + "/" + cand); serr == nil && !isDir && sz > 0 && sz <= thumbMaxBytes {
						meta.ThumbPath = dispDir + "/" + cand
						break
					}
				}
				if meta.DisplayName != "" {
					e.DisplayName = meta.DisplayName
				}
				if meta.Subtitle != "" {
					e.Subtitle = meta.Subtitle
				}
				e.ThumbURL = makeThumbURL(meta.ThumbPath)
				if cache != nil {
					cache.setMeta(e.Path, meta)
				}

			case "apps":
				meta := cachedDirMeta{Kind: "app", DisplayName: e.DisplayName}
				if raw, gerr := c.GetFile(epmDir + "/manifest.json"); gerr == nil && len(raw) > 0 {
					var mf struct {
						Name    string `json:"name"`
						Desc    string `json:"desc"`
						Version string `json:"version"`
					}
					if json.Unmarshal(raw, &mf) == nil {
						if strings.TrimSpace(mf.Name) != "" {
							meta.DisplayName = strings.TrimSpace(mf.Name)
						}
						meta.Subtitle = strings.TrimSpace(mf.Desc)
						if meta.Subtitle == "" && strings.TrimSpace(mf.Version) != "" {
							meta.Subtitle = "v" + strings.TrimPrefix(strings.TrimSpace(mf.Version), "v")
						}
					}
				}
				if sz, isDir, serr := c.StatPath(epmDir + "/icon.png"); serr == nil && !isDir && sz > 0 && sz <= thumbMaxBytes {
					meta.ThumbPath = dispDir + "/icon.png"
				}
				if meta.DisplayName != "" {
					e.DisplayName = meta.DisplayName
				}
				if meta.Subtitle != "" {
					e.Subtitle = meta.Subtitle
				}
				e.ThumbURL = makeThumbURL(meta.ThumbPath)
				if cache != nil {
					cache.setMeta(e.Path, meta)
				}

			case "themes":
				meta := cachedDirMeta{Kind: "theme", DisplayName: e.DisplayName, Subtitle: e.Subtitle}
				if raw, gerr := c.GetFile(epmDir + "/theme.json"); gerr == nil && len(raw) > 0 {
					var tj struct {
						Name          string `json:"name"`
						EasterEggName string `json:"easter_egg_name"`
					}
					if json.Unmarshal(raw, &tj) == nil {
						if strings.TrimSpace(tj.Name) != "" {
							meta.DisplayName = strings.TrimSpace(tj.Name)
						}
						if strings.TrimSpace(tj.EasterEggName) != "" {
							meta.Subtitle = "彩蛋：" + strings.TrimSpace(tj.EasterEggName)
						}
					}
				}
				for _, cand := range []string{"boot_logo.png", "intro.jpg"} {
					if sz, isDir, serr := c.StatPath(epmDir + "/" + cand); serr == nil && !isDir && sz > 0 && sz <= thumbMaxBytes {
						meta.ThumbPath = dispDir + "/" + cand
						break
					}
				}
				if meta.DisplayName != "" {
					e.DisplayName = meta.DisplayName
				}
				if meta.Subtitle != "" {
					e.Subtitle = meta.Subtitle
				}
				e.ThumbURL = makeThumbURL(meta.ThumbPath)
				if cache != nil {
					cache.setMeta(e.Path, meta)
				}
			}
		}
		return nil
	})

	return out
}

// FetchDeviceThumbnail loads a validated image thumbnail (<= 2 MiB) from 1:/ or 0:/ with LRU caching.
func FetchDeviceThumbnail(cache *DeviceFileCache, appStore *AppStoreService, rawPath string) ([]byte, string, error) {
	if appStore == nil {
		return nil, "", fmt.Errorf("EPM 服务未初始化")
	}
	_, dispPath, epmRel, err := NormalizeEPMFilePath(rawPath)
	if err != nil {
		return nil, "", err
	}
	if epmRel == "" || epmRel == "sd" {
		return nil, "", fmt.Errorf("无效的缩略图路径: %s", dispPath)
	}
	ctype, ok := thumbContentType(dispPath)
	if !ok {
		return nil, "", fmt.Errorf("不支持的缩略图文件格式: %s", path.Ext(dispPath))
	}
	if cache != nil {
		if data, cachedCT, hit := cache.getThumb(dispPath); hit {
			return data, cachedCT, nil
		}
	}

	var data []byte
	err = appStore.withClient(func(c *EPMClient) error {
		if sz, isDir, serr := c.StatPath(epmRel); serr == nil {
			if isDir {
				return &epmDeviceError{msg: "路径为目录，无法作为缩略图读取"}
			}
			if sz > thumbMaxBytes {
				return &epmDeviceError{msg: fmt.Sprintf("图片体积过大 (%d B > 2 MiB 限制)", sz)}
			}
		}
		raw, gerr := c.GetFile(epmRel)
		if gerr != nil {
			return gerr
		}
		if len(raw) > thumbMaxBytes {
			return &epmDeviceError{msg: fmt.Sprintf("图片体积过大 (%d B > 2 MiB 限制)", len(raw))}
		}
		data = raw
		return nil
	})
	if err != nil {
		return nil, "", err
	}
	if cache != nil {
		cache.putThumb(dispPath, ctype, data)
	}
	return data, ctype, nil
}

func (a *AppState) invalidateFileCaches() {
	if a != nil && a.fileCache != nil {
		a.fileCache.InvalidateAll()
	}
}

func (a *AppState) handleFileThumb(w http.ResponseWriter, r *http.Request) {
	rawPath := r.URL.Query().Get("path")
	data, ctype, err := FetchDeviceThumbnail(a.fileCache, a.appStore, rawPath)
	if err != nil {
		w.WriteHeader(http.StatusBadRequest)
		writeJSON(w, map[string]any{"error": err.Error()})
		return
	}
	w.Header().Set("Content-Type", ctype)
	w.Header().Set("Cache-Control", "public, max-age=300")
	_, _ = w.Write(data)
}
