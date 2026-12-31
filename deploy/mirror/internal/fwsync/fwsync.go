package fwsync

import (
	"archive/zip"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const (
	UpdateManifestSchema            = 1
	maxExtractedFileSize            = 256 * 1024 * 1024 // 256 MiB safety cap
	DefaultLargeAssetThresholdBytes = 64 * 1024 * 1024  // 64 MiB default offload threshold
)

// AssetInfo matches tools/flasher_gui/core/updater.go AssetInfo.
type AssetInfo struct {
	Name   string `json:"name"`
	URL    string `json:"url"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256"`
}

// ToolboxUpdateInfo matches tools/flasher_gui/core/updater.go ToolboxUpdateInfo.
type ToolboxUpdateInfo struct {
	Version string `json:"version"`
	Asset   string `json:"asset"`
	URL     string `json:"url"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	Notes   string `json:"notes"`
}

// AndroidUpdateInfo matches tools/flasher_gui/core/updater.go AndroidUpdateInfo.
type AndroidUpdateInfo struct {
	Version     string `json:"version"`
	VersionCode int    `json:"version_code,omitempty"`
	Asset       string `json:"asset"`
	URL         string `json:"url"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
	Notes       string `json:"notes"`
}

// FirmwareVariantManifest matches tools/flasher_gui/core/updater.go FirmwareVariantManifest.
type FirmwareVariantManifest struct {
	ID     string     `json:"id"`
	Label  string     `json:"label"`
	Desc   string     `json:"desc"`
	FWTag  string     `json:"fw_tag"`
	Bundle *AssetInfo `json:"bundle,omitempty"`
	EPU    *AssetInfo `json:"epu,omitempty"`
	SDCard *AssetInfo `json:"sdcard,omitempty"`
}

// FirmwareUpdateInfo matches tools/flasher_gui/core/updater.go FirmwareUpdateInfo.
type FirmwareUpdateInfo struct {
	Version  string                    `json:"version"`
	Notes    string                    `json:"notes"`
	Variants []FirmwareVariantManifest `json:"variants"`
}

// UpdateManifest is 100% schema-compatible with tools/flasher_gui/core/updater.go (schema=1).
type UpdateManifest struct {
	Schema      int                `json:"schema"`
	PublishedAt string             `json:"published_at"`
	ReleaseURL  string             `json:"release_url"`
	Source      string             `json:"source,omitempty"`
	Toolbox     ToolboxUpdateInfo  `json:"toolbox"`
	Android     AndroidUpdateInfo  `json:"android,omitempty"`
	Firmware    FirmwareUpdateInfo `json:"firmware"`
}

// ReleaseFile describes a single downloadable file in /api/v1/releases.json.
type ReleaseFile struct {
	Name      string `json:"name"`
	Kind      string `json:"kind"` // "epu" | "sdcard" | "apk" | "toolbox" | "studio" | "bundle" | "metadata" | "other"
	Variant   string `json:"variant,omitempty"`
	Extracted bool   `json:"extracted,omitempty"`
	Size      int64  `json:"size"`
	SHA256    string `json:"sha256"`
	URL       string `json:"url"`
}

// ReleaseRecord represents one retained firmware release in /api/v1/releases.json.
type ReleaseRecord struct {
	Tag         string        `json:"tag"`
	Name        string        `json:"name"`
	PublishedAt string        `json:"published_at"`
	ReleaseURL  string        `json:"release_url"`
	Notes       string        `json:"notes,omitempty"`
	Files       []ReleaseFile `json:"files"`
}

// ReleasesIndex is served at GET /api/v1/releases.json.
type ReleasesIndex struct {
	Schema         int             `json:"schema"`
	GeneratedAt    string          `json:"generated_at"`
	RetainVersions int             `json:"retain_versions"`
	LatestTag      string          `json:"latest_tag"`
	Releases       []ReleaseRecord `json:"releases"`
}

// Status summarizes firmware sync state for /api/admin/sync/status.
type Status struct {
	LastSyncAt   string   `json:"last_sync_at"`
	LastError    string   `json:"last_error,omitempty"`
	RetainedTags []string `json:"retained_tags"`
	TotalBytes   int64    `json:"total_bytes"`
}

// Options configures the firmware sync engine.
type Options struct {
	DataDir                  string
	GitHubRepo               string
	GitHubToken              string
	GitHubAPIBase            string
	UpstreamMirrorPrefix     string
	HubPublicURL             string
	AssetNodePublicURL       string
	LargeAssetThresholdBytes int64
	RetainVersions           int
	HTTPClient               *http.Client
}

type githubRelease struct {
	TagName     string `json:"tag_name"`
	Name        string `json:"name"`
	HTMLURL     string `json:"html_url"`
	Draft       bool   `json:"draft"`
	Prerelease  bool   `json:"prerelease"`
	PublishedAt string `json:"published_at"`
	Body        string `json:"body"`
	Assets      []struct {
		Name               string `json:"name"`
		Size               int64  `json:"size"`
		BrowserDownloadURL string `json:"browser_download_url"`
	} `json:"assets"`
}

// Syncer synchronizes the latest N official firmware releases to local disk.
type Syncer struct {
	opts   Options
	client *http.Client

	mu           sync.RWMutex
	lastSyncAt   time.Time
	lastError    string
	retainedTags []string
	totalBytes   int64
	fileHashes   map[string]string // "<tag>/<filename>" -> sha256
	offloaded    map[string]string // "<tag>/<filename>" -> Server B public URL
}

func New(opts Options) *Syncer {
	if opts.RetainVersions <= 0 {
		opts.RetainVersions = 2
	}
	if opts.GitHubAPIBase == "" {
		opts.GitHubAPIBase = "https://api.github.com"
	}
	if opts.LargeAssetThresholdBytes <= 0 {
		opts.LargeAssetThresholdBytes = DefaultLargeAssetThresholdBytes
	}
	opts.GitHubAPIBase = strings.TrimRight(opts.GitHubAPIBase, "/")
	opts.HubPublicURL = strings.TrimRight(opts.HubPublicURL, "/")
	opts.AssetNodePublicURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodePublicURL), "/")
	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 5 * time.Minute}
	}
	return &Syncer{
		opts:       opts,
		client:     c,
		fileHashes: make(map[string]string),
		offloaded:  make(map[string]string),
	}
}

// IsLargeReleaseAsset reports whether a GitHub Release asset should be offloaded to Server B
// (arkepass-asset-node) rather than mirrored on Server A's small-bandwidth VPS.
// Metadata files (update-manifest.json, SHA256SUMS) are never offloaded.
func IsLargeReleaseAsset(name string, size int64, threshold int64) bool {
	low := strings.ToLower(filepath.Base(strings.TrimSpace(name)))
	if low == "" || low == "update-manifest.json" || low == "sha256sums" {
		return false
	}
	if strings.HasPrefix(low, "arkepass-studio-") {
		return true
	}
	return threshold > 0 && size >= threshold
}

func (s *Syncer) fwRoot() string {
	return filepath.Join(s.opts.DataDir, "firmware")
}

// Status returns a snapshot of the last sync state.
func (s *Syncer) Status() Status {
	s.mu.RLock()
	defer s.mu.RUnlock()
	tags := make([]string, len(s.retainedTags))
	copy(tags, s.retainedTags)
	st := Status{
		LastError:    s.lastError,
		RetainedTags: tags,
		TotalBytes:   s.totalBytes,
	}
	if !s.lastSyncAt.IsZero() {
		st.LastSyncAt = s.lastSyncAt.UTC().Format(time.RFC3339)
	}
	return st
}

// Sync fetches the latest RetainVersions official releases, extracts missing single files from
// bundle zips, writes update-manifest.json and releases.json atomically, and prunes older versions.
func (s *Syncer) Sync(ctx context.Context) error {
	err := s.syncOnce(ctx)
	s.mu.Lock()
	s.lastSyncAt = time.Now().UTC()
	if err != nil {
		s.lastError = err.Error()
	} else {
		s.lastError = ""
	}
	s.mu.Unlock()
	return err
}

func (s *Syncer) syncOnce(ctx context.Context) error {
	apiURL := fmt.Sprintf("%s/repos/%s/releases?per_page=30", s.opts.GitHubAPIBase, s.opts.GitHubRepo)
	raw, code, err := storeutil.FetchBytes(ctx, s.client, apiURL, 8*1024*1024, s.opts.GitHubToken)
	if err != nil {
		return fmt.Errorf("fetch github releases: %w", err)
	}
	if code != http.StatusOK {
		return fmt.Errorf("github releases API returned HTTP %d", code)
	}

	var all []githubRelease
	if err := json.Unmarshal(raw, &all); err != nil {
		return fmt.Errorf("parse github releases JSON: %w", err)
	}

	var selected []githubRelease
	for _, r := range all {
		if !isEligibleFirmwareRelease(r) {
			continue
		}
		selected = append(selected, r)
		if len(selected) >= s.opts.RetainVersions {
			break
		}
	}
	if len(selected) == 0 {
		return errors.New("no eligible official firmware releases found")
	}

	if err := os.MkdirAll(s.fwRoot(), 0o755); err != nil {
		return err
	}

	keepTags := make(map[string]bool, len(selected))
	newHashes := make(map[string]string)
	newOffloaded := make(map[string]string)
	var records []ReleaseRecord
	var latestManifest *UpdateManifest
	var totalBytes int64

	for idx, rel := range selected {
		tag, err := sanitizeTag(rel.TagName)
		if err != nil {
			continue
		}
		keepTags[tag] = true
		tagDir := filepath.Join(s.fwRoot(), tag)
		if err := os.MkdirAll(tagDir, 0o755); err != nil {
			return err
		}

		// Step 1: Fetch SHA256SUMS first (if present) for download verification.
		sums := make(map[string]string)
		for _, a := range rel.Assets {
			if strings.EqualFold(a.Name, "SHA256SUMS") {
				dlURL := storeutil.ApplyMirrorURL(a.BrowserDownloadURL, s.opts.UpstreamMirrorPrefix)
				dst := filepath.Join(tagDir, "SHA256SUMS")
				if _, _, derr := storeutil.DownloadFileVerified(ctx, s.client, dlURL, dst, "", s.opts.GitHubToken); derr == nil {
					if b, rerr := os.ReadFile(dst); rerr == nil {
						sums = ParseSHA256Sums(string(b))
					}
				}
				break
			}
		}

		// Step 2: Download all relevant release assets.
		filesByName := make(map[string]ReleaseFile)
		var upstreamManifestBytes []byte

		for _, a := range rel.Assets {
			safeName := filepath.Base(strings.TrimSpace(a.Name))
			if safeName == "" || safeName == "." || safeName == ".." || !shouldDownloadAsset(safeName) {
				continue
			}
			dst := filepath.Join(tagDir, safeName)
			expectedHash := sums[safeName]

			if s.opts.AssetNodePublicURL != "" && IsLargeReleaseAsset(safeName, a.Size, s.opts.LargeAssetThresholdBytes) {
				// Offload large release asset to Server B: never download on Server A,
				// and remove any stale local file to reclaim VPS disk space.
				_ = os.Remove(dst)
				offloadURL := s.offloadedAssetURL(tag, safeName)
				newOffloaded[tag+"/"+safeName] = offloadURL
				filesByName[safeName] = ReleaseFile{
					Name:    safeName,
					Kind:    classifyAssetKind(safeName),
					Variant: classifyAssetVariant(safeName),
					Size:    a.Size,
					SHA256:  expectedHash,
					URL:     offloadURL,
				}
				continue
			}

			var size int64
			var hash string
			if existingSize, existingHash, serr := storeutil.SHA256File(dst); serr == nil && existingSize > 0 {
				if (expectedHash != "" && strings.EqualFold(existingHash, expectedHash)) ||
					(expectedHash == "" && (a.Size <= 0 || existingSize == a.Size)) {
					size, hash = existingSize, existingHash
				}
			}
			if hash == "" {
				dlURL := storeutil.ApplyMirrorURL(a.BrowserDownloadURL, s.opts.UpstreamMirrorPrefix)
				size, hash, err = storeutil.DownloadFileVerified(ctx, s.client, dlURL, dst, expectedHash, s.opts.GitHubToken)
				if err != nil {
					return fmt.Errorf("release %s asset %s: %w", tag, safeName, err)
				}
			}

			if strings.EqualFold(safeName, "update-manifest.json") {
				if b, rerr := os.ReadFile(dst); rerr == nil {
					upstreamManifestBytes = b
				}
			}

			filesByName[safeName] = ReleaseFile{
				Name:    safeName,
				Kind:    classifyAssetKind(safeName),
				Variant: classifyAssetVariant(safeName),
				Size:    size,
				SHA256:  hash,
				URL:     s.assetPublicURL(tag, safeName),
			}
		}

		// Step 3: If bundle .zip exists and outer single .epu / .img.zip is missing, extract locally.
		if err := s.extractMissingFromBundles(tag, tagDir, filesByName); err != nil {
			return fmt.Errorf("release %s local extract: %w", tag, err)
		}

		// Collect sorted file list & hashes (offloaded Server B files do not count toward Server A disk bytes).
		var fileList []ReleaseFile
		for _, f := range filesByName {
			fileList = append(fileList, f)
			key := tag + "/" + f.Name
			newHashes[key] = f.SHA256
			if _, isOffloaded := newOffloaded[key]; !isOffloaded {
				totalBytes += f.Size
			}
		}
		sort.Slice(fileList, func(i, j int) bool { return fileList[i].Name < fileList[j].Name })

		records = append(records, ReleaseRecord{
			Tag:         tag,
			Name:        rel.Name,
			PublishedAt: rel.PublishedAt,
			ReleaseURL:  rel.HTMLURL,
			Notes:       truncateNotes(rel.Body, 1200),
			Files:       fileList,
		})

		if idx == 0 {
			latestManifest = s.buildLatestManifest(tag, rel, upstreamManifestBytes, fileList)
		}
	}

	if latestManifest == nil {
		return errors.New("failed to construct update-manifest.json")
	}

	// Step 4: Atomically persist update-manifest.json and releases.json.
	manifestJSON, err := json.MarshalIndent(latestManifest, "", "  ")
	if err != nil {
		return err
	}
	if err := storeutil.AtomicWriteFile(filepath.Join(s.fwRoot(), "update-manifest.json"), append(manifestJSON, '\n'), 0o644); err != nil {
		return err
	}

	releasesIdx := ReleasesIndex{
		Schema:         UpdateManifestSchema,
		GeneratedAt:    time.Now().UTC().Format(time.RFC3339),
		RetainVersions: s.opts.RetainVersions,
		LatestTag:      records[0].Tag,
		Releases:       records,
	}
	releasesJSON, err := json.MarshalIndent(releasesIdx, "", "  ")
	if err != nil {
		return err
	}
	if err := storeutil.AtomicWriteFile(filepath.Join(s.fwRoot(), "releases.json"), append(releasesJSON, '\n'), 0o644); err != nil {
		return err
	}

	// Step 5: Prune older version directories beyond RetainVersions.
	entries, err := os.ReadDir(s.fwRoot())
	if err == nil {
		for _, e := range entries {
			if !e.IsDir() {
				continue
			}
			if !keepTags[e.Name()] {
				_ = os.RemoveAll(filepath.Join(s.fwRoot(), e.Name()))
			}
		}
	}

	retained := make([]string, 0, len(records))
	for _, r := range records {
		retained = append(retained, r.Tag)
	}

	s.mu.Lock()
	s.retainedTags = retained
	s.totalBytes = totalBytes
	s.fileHashes = newHashes
	s.offloaded = newOffloaded
	s.mu.Unlock()
	return nil
}

func (s *Syncer) extractMissingFromBundles(tag, tagDir string, filesByName map[string]ReleaseFile) error {
	hasKind := func(kind, variant string) bool {
		for _, f := range filesByName {
			if f.Kind == kind && f.Variant == variant {
				return true
			}
		}
		return false
	}

	// Collect candidate bundle zips.
	var bundles []ReleaseFile
	for _, f := range filesByName {
		if f.Kind == "bundle" {
			bundles = append(bundles, f)
		}
	}

	for _, b := range bundles {
		variant := b.Variant
		if variant == "" {
			variant = "standard"
		}
		needEPU := !hasKind("epu", variant)
		needSD := !hasKind("sdcard", variant)
		if !needEPU && !needSD {
			continue
		}

		bundlePath := filepath.Join(tagDir, b.Name)
		if _, serr := os.Stat(bundlePath); serr != nil {
			// Skip bundles offloaded to Server B (not stored locally on Server A).
			continue
		}
		zr, err := zip.OpenReader(bundlePath)
		if err != nil {
			return fmt.Errorf("open bundle %s: %w", b.Name, err)
		}
		for _, zf := range zr.File {
			if zf.FileInfo().IsDir() {
				continue
			}
			base := filepath.Base(zf.Name)
			low := strings.ToLower(base)
			var targetKind, targetName string
			switch {
			case needEPU && strings.HasSuffix(low, ".epu"):
				targetKind = "epu"
				targetName = normalizedExtractedName(base, variant, ".epu")
				needEPU = false
			case needSD && strings.HasSuffix(low, ".img.zip"):
				targetKind = "sdcard"
				targetName = normalizedExtractedName(base, variant, ".img.zip")
				needSD = false
			default:
				continue
			}

			dst := filepath.Join(tagDir, targetName)
			size, hash, xerr := extractZipEntryAtomic(zf, dst)
			if xerr != nil {
				_ = zr.Close()
				return fmt.Errorf("extract %s from %s: %w", base, b.Name, xerr)
			}
			filesByName[targetName] = ReleaseFile{
				Name:      targetName,
				Kind:      targetKind,
				Variant:   variant,
				Extracted: true,
				Size:      size,
				SHA256:    hash,
				URL:       s.assetPublicURL(tag, targetName),
			}
		}
		_ = zr.Close()
	}
	return nil
}

func normalizedExtractedName(base, variant, suffix string) string {
	clean := filepath.Base(strings.TrimSpace(base))
	if variant == "lite" && !strings.Contains(strings.ToLower(clean), "lite") {
		stem := strings.TrimSuffix(clean, suffix)
		return stem + "-lite" + suffix
	}
	return clean
}

func extractZipEntryAtomic(zf *zip.File, dst string) (int64, string, error) {
	rc, err := zf.Open()
	if err != nil {
		return 0, "", err
	}
	defer rc.Close()

	tmp := dst + ".tmp"
	_ = os.Remove(tmp)
	f, err := os.Create(tmp)
	if err != nil {
		return 0, "", err
	}
	h := sha256.New()
	written, copyErr := io.Copy(io.MultiWriter(f, h), io.LimitReader(rc, maxExtractedFileSize+1))
	closeErr := f.Close()
	if copyErr != nil {
		_ = os.Remove(tmp)
		return 0, "", copyErr
	}
	if closeErr != nil {
		_ = os.Remove(tmp)
		return 0, "", closeErr
	}
	if written > maxExtractedFileSize {
		_ = os.Remove(tmp)
		return 0, "", fmt.Errorf("extracted file exceeds limit (%d bytes)", maxExtractedFileSize)
	}
	if err := os.Rename(tmp, dst); err != nil {
		_ = os.Remove(tmp)
		return 0, "", err
	}
	return written, hex.EncodeToString(h.Sum(nil)), nil
}

func (s *Syncer) buildLatestManifest(tag string, rel githubRelease, upstreamRaw []byte, files []ReleaseFile) *UpdateManifest {
	byName := make(map[string]ReleaseFile, len(files))
	for _, f := range files {
		byName[f.Name] = f
	}

	var m UpdateManifest
	parsedUpstream := false
	if len(upstreamRaw) > 0 && json.Unmarshal(upstreamRaw, &m) == nil && m.Schema > 0 {
		parsedUpstream = true
	}

	if !parsedUpstream {
		m = UpdateManifest{
			Schema:      UpdateManifestSchema,
			PublishedAt: rel.PublishedAt,
			ReleaseURL:  rel.HTMLURL,
			Source:      "manifest",
			Toolbox: ToolboxUpdateInfo{
				Version: tag,
				Notes:   truncateNotes(rel.Body, 1200),
			},
			Firmware: FirmwareUpdateInfo{
				Version: tag,
				Notes:   truncateNotes(rel.Body, 1200),
			},
		}
		stdVar := FirmwareVariantManifest{
			ID:    "standard",
			Label: "标准完整版 (Standard)",
			Desc:  "含全部内置字体与完整功能，推荐 128MB SPI-NAND 与 TF 卡使用",
			FWTag: "ArkEPass-RTOS-" + tag,
		}
		liteVar := FirmwareVariantManifest{
			ID:    "lite",
			Label: "大屏精简版 (Lite)",
			Desc:  "专为 B0.1 10寸价签 / 拓竹副屏优化，释放更大 DMA 池",
			FWTag: "ArkEPass-Lite-" + tag,
		}
		for _, f := range files {
			ai := &AssetInfo{Name: f.Name, URL: f.URL, Size: f.Size, SHA256: f.SHA256}
			switch f.Kind {
			case "toolbox":
				m.Toolbox.Asset = f.Name
				m.Toolbox.URL = f.URL
				m.Toolbox.Size = f.Size
				m.Toolbox.SHA256 = f.SHA256
			case "apk":
				m.Android = AndroidUpdateInfo{
					Version: tag,
					Asset:   f.Name,
					URL:     f.URL,
					Size:    f.Size,
					SHA256:  f.SHA256,
					Notes:   truncateNotes(rel.Body, 1200),
				}
			case "bundle":
				if f.Variant == "lite" {
					liteVar.Bundle = ai
				} else {
					stdVar.Bundle = ai
				}
			case "epu":
				if f.Variant == "lite" {
					liteVar.EPU = ai
				} else {
					stdVar.EPU = ai
				}
			case "sdcard":
				if f.Variant == "lite" {
					liteVar.SDCard = ai
				} else {
					stdVar.SDCard = ai
				}
			}
		}
		if stdVar.Bundle != nil || stdVar.EPU != nil || stdVar.SDCard != nil {
			m.Firmware.Variants = append(m.Firmware.Variants, stdVar)
		}
		if liteVar.Bundle != nil || liteVar.EPU != nil || liteVar.SDCard != nil {
			m.Firmware.Variants = append(m.Firmware.Variants, liteVar)
		}
		return &m
	}

	// Rewrite all asset URLs in upstream update-manifest.json to Hub public URL and fill any locally extracted files.
	m.Schema = UpdateManifestSchema
	m.Source = "manifest"
	if m.PublishedAt == "" {
		m.PublishedAt = rel.PublishedAt
	}
	if m.ReleaseURL == "" {
		m.ReleaseURL = rel.HTMLURL
	}

	rewriteAsset := func(a *AssetInfo) {
		if a == nil {
			return
		}
		name := a.Name
		if name == "" && a.URL != "" {
			name = path.Base(a.URL)
		}
		if name != "" {
			a.Name = name
			a.URL = s.assetPublicURL(tag, name)
			if rf, ok := byName[name]; ok {
				if rf.URL != "" {
					a.URL = rf.URL
				}
				a.Size = rf.Size
				a.SHA256 = rf.SHA256
			}
		}
	}

	if m.Toolbox.Asset != "" {
		m.Toolbox.URL = s.assetPublicURL(tag, m.Toolbox.Asset)
		if rf, ok := byName[m.Toolbox.Asset]; ok {
			m.Toolbox.Size = rf.Size
			m.Toolbox.SHA256 = rf.SHA256
		}
	}
	if m.Android.Asset != "" {
		m.Android.URL = s.assetPublicURL(tag, m.Android.Asset)
		if rf, ok := byName[m.Android.Asset]; ok {
			m.Android.Size = rf.Size
			m.Android.SHA256 = rf.SHA256
		}
	}

	findByKindVariant := func(kind, variant string) *AssetInfo {
		for _, f := range files {
			if f.Kind == kind && f.Variant == variant {
				return &AssetInfo{Name: f.Name, URL: f.URL, Size: f.Size, SHA256: f.SHA256}
			}
		}
		return nil
	}

	for i := range m.Firmware.Variants {
		v := &m.Firmware.Variants[i]
		rewriteAsset(v.Bundle)
		rewriteAsset(v.EPU)
		rewriteAsset(v.SDCard)
		variantKey := "standard"
		if strings.Contains(strings.ToLower(v.ID), "lite") {
			variantKey = "lite"
		}
		if v.EPU == nil {
			v.EPU = findByKindVariant("epu", variantKey)
		}
		if v.SDCard == nil {
			v.SDCard = findByKindVariant("sdcard", variantKey)
		}
	}
	return &m
}

func (s *Syncer) assetPublicURL(tag, filename string) string {
	return fmt.Sprintf("%s/files/firmware/%s/%s", s.opts.HubPublicURL, url.PathEscape(tag), url.PathEscape(filename))
}

func (s *Syncer) offloadedAssetURL(tag, filename string) string {
	return fmt.Sprintf("%s/files/%s/%s/%s", s.opts.AssetNodePublicURL, storeutil.StoreReleases, url.PathEscape(tag), url.PathEscape(filename))
}

// HandleManifest serves GET /api/v1/update-manifest.json.
func (s *Syncer) HandleManifest(w http.ResponseWriter, r *http.Request) {
	setCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	data, err := os.ReadFile(filepath.Join(s.fwRoot(), "update-manifest.json"))
	if err != nil {
		http.Error(w, "update manifest not synced yet", http.StatusServiceUnavailable)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "public, max-age=60")
	w.Header().Set("ETag", `"`+storeutil.SHA256Bytes(data)+`"`)
	w.WriteHeader(http.StatusOK)
	if r.Method != http.MethodHead {
		_, _ = w.Write(data)
	}
}

// HandleReleases serves GET /api/v1/releases.json.
func (s *Syncer) HandleReleases(w http.ResponseWriter, r *http.Request) {
	setCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	data, err := os.ReadFile(filepath.Join(s.fwRoot(), "releases.json"))
	if err != nil {
		http.Error(w, "releases index not synced yet", http.StatusServiceUnavailable)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "public, max-age=60")
	w.Header().Set("ETag", `"`+storeutil.SHA256Bytes(data)+`"`)
	w.WriteHeader(http.StatusOK)
	if r.Method != http.MethodHead {
		_, _ = w.Write(data)
	}
}

// HandleFile serves GET /files/firmware/<tag>/<filename> with ETag, Accept-Ranges, and CORS.
func (s *Syncer) HandleFile(w http.ResponseWriter, r *http.Request) {
	setCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	trimmed := strings.TrimPrefix(r.URL.Path, "/files/firmware/")
	parts := strings.Split(trimmed, "/")
	if len(parts) != 2 {
		http.NotFound(w, r)
		return
	}
	tag, err := sanitizeTag(parts[0])
	if err != nil {
		http.NotFound(w, r)
		return
	}
	filename, err := storeutil.CleanRelPath(parts[1])
	if err != nil || strings.Contains(filename, "/") {
		http.NotFound(w, r)
		return
	}

	key := tag + "/" + filename
	s.mu.RLock()
	offloadURL := s.offloaded[key]
	s.mu.RUnlock()
	if offloadURL != "" {
		w.Header().Set("Cache-Control", "no-store")
		http.Redirect(w, r, offloadURL, http.StatusFound)
		return
	}

	fullPath := filepath.Join(s.fwRoot(), tag, filename)
	f, err := os.Open(fullPath)
	if err != nil {
		if s.opts.AssetNodePublicURL != "" && IsLargeReleaseAsset(filename, 0, s.opts.LargeAssetThresholdBytes) {
			w.Header().Set("Cache-Control", "no-store")
			http.Redirect(w, r, s.offloadedAssetURL(tag, filename), http.StatusFound)
			return
		}
		http.NotFound(w, r)
		return
	}
	defer f.Close()
	stat, err := f.Stat()
	if err != nil || stat.IsDir() {
		http.NotFound(w, r)
		return
	}

	s.mu.RLock()
	hash := s.fileHashes[tag+"/"+filename]
	s.mu.RUnlock()
	if hash == "" {
		if _, computed, serr := storeutil.SHA256File(fullPath); serr == nil {
			hash = computed
		}
	}
	if hash != "" {
		w.Header().Set("ETag", `"`+hash+`"`)
	}
	w.Header().Set("Accept-Ranges", "bytes")
	w.Header().Set("Cache-Control", "public, max-age=86400")
	http.ServeContent(w, r, filename, stat.ModTime(), f)
}

func isEligibleFirmwareRelease(r githubRelease) bool {
	if r.Draft || r.Prerelease {
		return false
	}
	tag := strings.TrimSpace(r.TagName)
	if tag == "" {
		return false
	}
	low := strings.ToLower(tag)
	if strings.HasPrefix(low, "operator-packs-") || strings.HasPrefix(low, "app-packs-") || strings.HasPrefix(low, "theme-packs-") {
		return false
	}
	return true
}

func shouldDownloadAsset(name string) bool {
	low := strings.ToLower(name)
	return strings.HasSuffix(low, ".epu") ||
		strings.HasSuffix(low, ".img.zip") ||
		strings.HasSuffix(low, ".apk") ||
		strings.HasSuffix(low, ".zip") ||
		strings.HasSuffix(low, ".tar.gz") ||
		strings.HasSuffix(low, ".exe") ||
		low == "update-manifest.json" ||
		low == "sha256sums"
}

func classifyAssetKind(name string) string {
	low := strings.ToLower(name)
	switch {
	case low == "update-manifest.json" || low == "sha256sums":
		return "metadata"
	case strings.HasPrefix(low, "arkepass-studio-"):
		return "studio"
	case strings.HasSuffix(low, ".epu"):
		return "epu"
	case strings.HasSuffix(low, ".img.zip"):
		return "sdcard"
	case strings.HasSuffix(low, ".apk"):
		return "apk"
	case (strings.HasSuffix(low, ".zip") && strings.Contains(low, "desktop")) ||
		(strings.HasSuffix(low, ".exe") && strings.Contains(low, "flasher")):
		return "toolbox"
	case strings.HasSuffix(low, ".zip") && strings.Contains(low, "firmware"):
		return "bundle"
	default:
		return "other"
	}
}

func classifyAssetVariant(name string) string {
	low := strings.ToLower(name)
	kind := classifyAssetKind(name)
	if kind != "epu" && kind != "sdcard" && kind != "bundle" {
		return ""
	}
	if strings.Contains(low, "lite") {
		return "lite"
	}
	return "standard"
}

func sanitizeTag(tag string) (string, error) {
	t := strings.TrimSpace(tag)
	if t == "" || strings.Contains(t, "/") || strings.Contains(t, "\\") || strings.Contains(t, "..") {
		return "", fmt.Errorf("invalid release tag: %q", tag)
	}
	return t, nil
}

// ParseSHA256Sums parses standard "hex  filename" lines into a map.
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
		name := filepath.Base(strings.TrimPrefix(strings.TrimSpace(fields[1]), "*"))
		if len(sum) == 64 && name != "" {
			out[name] = sum
		}
	}
	return out
}

func truncateNotes(s string, maxRunes int) string {
	s = strings.TrimSpace(s)
	if idx := strings.Index(s, "### SHA-256"); idx > 0 {
		s = strings.TrimSpace(s[:idx])
	}
	r := []rune(s)
	if len(r) > maxRunes {
		return strings.TrimSpace(string(r[:maxRunes])) + "..."
	}
	return s
}

func setCORS(w http.ResponseWriter) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Content-Type, Range")
}
