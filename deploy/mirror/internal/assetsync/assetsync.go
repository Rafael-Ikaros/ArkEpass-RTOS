package assetsync

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/fwsync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const (
	indexFetchTimeout       = 30 * time.Second
	maxCommunityUploadBytes = 64 * 1024 * 1024
)

// CommunityAssetRecord tracks a Server A reviewed community asset published to Server B.
type CommunityAssetRecord struct {
	Store        string   `json:"store"`
	RelPath      string   `json:"rel_path"`
	ServedSize   int64    `json:"served_size"`
	ServedSHA256 string   `json:"served_sha256"`
	Transcoded   bool     `json:"transcoded"`
	Codecs       []string `json:"codecs,omitempty"`
	PublishedAt  string   `json:"published_at"`
}

// TranscodeZipFunc inspects and optionally transcodes an operator .zip in place.
type TranscodeZipFunc func(ctx context.Context, zipPath string) (transcoded bool, servedSize int64, servedSHA256 string, codecs []string, err error)

// Options configures Server B's incremental large-asset synchronization and static distribution.
type Options struct {
	DataDir                  string
	GitHubRepo               string
	GitHubToken              string
	GitHubAPIBase            string
	GitHubRawBase            string
	UpstreamMirrorPrefix     string
	InternalSyncToken        string
	RetainReleaseVersions    int
	LargeAssetThresholdBytes int64
	SyncConcurrency          int
	SyncInterval             time.Duration
	AutoTranscodeHEVC        bool
	TranscodeConcurrency     int
	FFmpegPath               string
	FFprobePath              string
	TranscodeZipFn           TranscodeZipFunc
	OperatorsBranch          string
	AppsBranch               string
	ThemesBranch             string
	HTTPClient               *http.Client
}

// SyncReport summarizes one completed sync cycle.
type SyncReport struct {
	Indexed    int      `json:"indexed"`
	Downloaded int      `json:"downloaded"`
	Skipped    int      `json:"skipped"`
	Transcoded int      `json:"transcoded"`
	Pruned     int      `json:"pruned"`
	Errors     []string `json:"errors,omitempty"`
}

// Status is returned by GET /internal/status.
type Status struct {
	Running         bool       `json:"running"`
	LastSyncAt      string     `json:"last_sync_at,omitempty"`
	LastError       string     `json:"last_error,omitempty"`
	FileCount       int        `json:"file_count"`
	TotalBytes      int64      `json:"total_bytes"`
	TranscodedCount int        `json:"transcoded_count"`
	LastReport      SyncReport `json:"last_report"`
}

// Node manages incremental large-asset sync and static file serving with 302 upstream fallback.
type Node struct {
	opts         Options
	client       *http.Client
	baseCtx      context.Context
	transcodeSem chan struct{}

	mu         sync.RWMutex
	running    bool
	pending    bool
	lastSyncAt time.Time
	lastError  string
	fileCount  int
	totalBytes int64
	lastReport SyncReport
	// catalog maps "<store>/<relpath>" -> upstream download URL (with mirror prefix applied if configured).
	catalog map[string]string
	// manifest maps "<store>/<relpath>" -> persisted transcode/served metadata.
	manifest map[string]storeutil.AssetOverride
	// community maps "<store>/<relpath>" -> persisted community-published asset records protected from orphan pruning.
	community map[string]CommunityAssetRecord
}

func New(baseCtx context.Context, opts Options) *Node {
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	if opts.SyncConcurrency <= 0 {
		opts.SyncConcurrency = 4
	}
	if opts.TranscodeConcurrency <= 0 {
		opts.TranscodeConcurrency = 1
	} else if opts.TranscodeConcurrency > 4 {
		opts.TranscodeConcurrency = 4
	}
	if opts.SyncInterval <= 0 {
		opts.SyncInterval = 6 * time.Hour
	}
	if opts.RetainReleaseVersions <= 0 {
		opts.RetainReleaseVersions = 2
	}
	if opts.LargeAssetThresholdBytes <= 0 {
		opts.LargeAssetThresholdBytes = fwsync.DefaultLargeAssetThresholdBytes
	}
	rawWasCustom := strings.TrimSpace(opts.GitHubRawBase) != "" &&
		strings.TrimRight(strings.TrimSpace(opts.GitHubRawBase), "/") != "https://raw.githubusercontent.com"
	if opts.GitHubRawBase == "" {
		opts.GitHubRawBase = "https://raw.githubusercontent.com"
	}
	if opts.GitHubAPIBase == "" && !rawWasCustom {
		opts.GitHubAPIBase = "https://api.github.com"
	}
	if opts.OperatorsBranch == "" {
		opts.OperatorsBranch = "store-operators"
	}
	if opts.AppsBranch == "" {
		opts.AppsBranch = "store-apps"
	}
	if opts.ThemesBranch == "" {
		opts.ThemesBranch = "store-themes"
	}
	opts.GitHubAPIBase = strings.TrimRight(strings.TrimSpace(opts.GitHubAPIBase), "/")
	opts.GitHubRawBase = strings.TrimRight(opts.GitHubRawBase, "/")
	opts.InternalSyncToken = strings.TrimSpace(opts.InternalSyncToken)

	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 10 * time.Minute}
	}
	n := &Node{
		opts:         opts,
		client:       c,
		baseCtx:      baseCtx,
		transcodeSem: make(chan struct{}, opts.TranscodeConcurrency),
		catalog:      make(map[string]string),
		manifest:     make(map[string]storeutil.AssetOverride),
		community:    make(map[string]CommunityAssetRecord),
	}
	n.loadManifest()
	n.loadCommunityManifest()
	return n
}

func (n *Node) filesRoot() string {
	return filepath.Join(n.opts.DataDir, "files")
}

func (n *Node) manifestPath() string {
	return filepath.Join(n.opts.DataDir, "transcode_manifest.json")
}

func (n *Node) communityManifestPath() string {
	return filepath.Join(n.opts.DataDir, "community_manifest.json")
}

func (n *Node) loadManifest() {
	raw, err := os.ReadFile(n.manifestPath())
	if err != nil {
		return
	}
	var m map[string]storeutil.AssetOverride
	if err := json.Unmarshal(raw, &m); err == nil && m != nil {
		n.manifest = m
	}
}

func (n *Node) loadCommunityManifest() {
	raw, err := os.ReadFile(n.communityManifestPath())
	if err != nil {
		return
	}
	var m map[string]CommunityAssetRecord
	if err := json.Unmarshal(raw, &m); err == nil && m != nil {
		n.community = m
	}
}

func (n *Node) saveManifestLocked() error {
	if n.opts.DataDir == "" {
		return nil
	}
	data, err := json.MarshalIndent(n.manifest, "", "  ")
	if err != nil {
		return err
	}
	return storeutil.AtomicWriteFile(n.manifestPath(), append(data, '\n'), 0o644)
}

func (n *Node) saveCommunityManifestLocked() error {
	if n.opts.DataDir == "" {
		return nil
	}
	data, err := json.MarshalIndent(n.community, "", "  ")
	if err != nil {
		return err
	}
	return storeutil.AtomicWriteFile(n.communityManifestPath(), append(data, '\n'), 0o644)
}

func (n *Node) getManifestEntry(key string) (storeutil.AssetOverride, bool) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	ov, ok := n.manifest[key]
	return ov, ok
}

func (n *Node) setManifestEntry(key string, ov storeutil.AssetOverride) {
	n.mu.Lock()
	n.manifest[key] = ov
	_ = n.saveManifestLocked()
	n.mu.Unlock()
}

func (n *Node) pruneManifestOrphans(succeededStores map[string]bool, keepKeys map[string]bool) {
	n.mu.Lock()
	changed := false
	for k := range n.manifest {
		slash := strings.IndexByte(k, '/')
		if slash <= 0 {
			delete(n.manifest, k)
			changed = true
			continue
		}
		storeKind := k[:slash]
		if succeededStores[storeKind] && !keepKeys[k] {
			delete(n.manifest, k)
			changed = true
		}
	}
	if changed {
		_ = n.saveManifestLocked()
	}
	n.mu.Unlock()
}

func (n *Node) activeOverridesSnapshot() map[string]storeutil.AssetOverride {
	n.mu.RLock()
	copied := make(map[string]storeutil.AssetOverride, len(n.manifest)+len(n.community))
	for k, v := range n.manifest {
		if v.Transcoded {
			copied[k] = v
		}
	}
	for k, rec := range n.community {
		if rec.Transcoded {
			if _, exists := copied[k]; !exists {
				copied[k] = storeutil.AssetOverride{
					ServedSHA256: rec.ServedSHA256,
					ServedSize:   rec.ServedSize,
					Transcoded:   true,
					Codecs:       rec.Codecs,
					UpdatedAt:    rec.PublishedAt,
				}
			}
		}
	}
	n.mu.RUnlock()

	out := make(map[string]storeutil.AssetOverride, len(copied))
	for k, v := range copied {
		fullPath := filepath.Join(n.filesRoot(), filepath.FromSlash(k))
		if st, err := os.Stat(fullPath); err == nil && !st.IsDir() && st.Size() > 0 {
			out[k] = v
		}
	}
	return out
}

func (n *Node) shouldTranscodeAsset(asset storeutil.StoreAsset) bool {
	if !n.opts.AutoTranscodeHEVC && n.opts.TranscodeZipFn == nil {
		return false
	}
	return asset.Store == storeutil.StoreOperators && strings.HasSuffix(strings.ToLower(asset.RelPath), ".zip")
}

func (n *Node) runTranscodeZip(ctx context.Context, zipPath string) (bool, int64, string, []string, error) {
	select {
	case n.transcodeSem <- struct{}{}:
		defer func() { <-n.transcodeSem }()
	case <-ctx.Done():
		return false, 0, "", nil, ctx.Err()
	}
	if n.opts.TranscodeZipFn != nil {
		return n.opts.TranscodeZipFn(ctx, zipPath)
	}
	return EnsureF1CCompatibleOperatorZip(ctx, zipPath, n.opts.FFmpegPath, n.opts.FFprobePath)
}

func (n *Node) rawBranchBase(storeKind string) string {
	var branch string
	switch storeKind {
	case storeutil.StoreOperators:
		branch = n.opts.OperatorsBranch
	case storeutil.StoreApps:
		branch = n.opts.AppsBranch
	case storeutil.StoreThemes:
		branch = n.opts.ThemesBranch
	default:
		return ""
	}
	return fmt.Sprintf("%s/%s/%s", n.opts.GitHubRawBase, n.opts.GitHubRepo, branch)
}

func (n *Node) fetchIndexWithTimeout(ctx context.Context, indexURL string) ([]byte, int, error) {
	reqCtx, cancel := context.WithTimeout(ctx, indexFetchTimeout)
	defer cancel()
	return storeutil.FetchBytes(reqCtx, n.client, indexURL, 16*1024*1024, n.opts.GitHubToken)
}

// Register mounts Server B endpoints onto mux.
func (n *Node) Register(mux *http.ServeMux) {
	mux.HandleFunc("/healthz", n.HandleHealthz)
	mux.HandleFunc("/internal/sync", n.HandleInternalSync)
	mux.HandleFunc("/internal/status", n.HandleInternalStatus)
	mux.HandleFunc("/internal/asset-overrides.json", n.HandleInternalOverrides)
	mux.HandleFunc("/internal/community/publish", n.HandleInternalCommunityPublish)
	mux.HandleFunc("/internal/community/asset", n.HandleInternalCommunityAsset)
	mux.HandleFunc("/files/", n.HandleFiles)
}

// StartScheduler runs periodic fallback reconciliation.
func (n *Node) StartScheduler(ctx context.Context) {
	ticker := time.NewTicker(n.opts.SyncInterval)
	go func() {
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
				n.TriggerAsync()
			}
		}
	}()
}

// TriggerAsync schedules a single-flight asynchronous sync run.
func (n *Node) TriggerAsync() {
	n.mu.Lock()
	if n.running {
		n.pending = true
		n.mu.Unlock()
		return
	}
	n.running = true
	n.mu.Unlock()

	go func() {
		for {
			_, _ = n.Sync(n.baseCtx)
			n.mu.Lock()
			if n.pending && n.baseCtx.Err() == nil {
				n.pending = false
				n.mu.Unlock()
				continue
			}
			n.running = false
			n.mu.Unlock()
			return
		}
	}()
}

// Sync fetches the three store indexes, updates the known-valid catalog immediately (for 302 fallback),
// incrementally downloads new/changed large files concurrently, and prunes orphan files.
func (n *Node) Sync(ctx context.Context) (SyncReport, error) {
	var allAssets []storeutil.StoreAsset
	var indexErrs []string
	succeededStores := make(map[string]bool)

	// Initialize current on-disk metrics and reset live cycle counters so Status() shows real-time progress.
	initFiles, initBytes := scanDiskUsage(n.filesRoot())
	n.mu.Lock()
	n.fileCount = initFiles
	n.totalBytes = initBytes
	n.lastReport = SyncReport{}
	n.mu.Unlock()

	for _, kind := range []string{storeutil.StoreOperators, storeutil.StoreApps, storeutil.StoreThemes} {
		rawBranchBase := n.rawBranchBase(kind)
		indexURL := storeutil.ApplyMirrorURL(rawBranchBase+"/index.json", n.opts.UpstreamMirrorPrefix)

		raw, code, err := n.fetchIndexWithTimeout(ctx, indexURL)
		if err != nil {
			indexErrs = append(indexErrs, fmt.Sprintf("%s index fetch: %v", kind, err))
			continue
		}
		if code != http.StatusOK {
			indexErrs = append(indexErrs, fmt.Sprintf("%s index HTTP %d", kind, code))
			continue
		}
		_, assets, _, err := storeutil.RewriteIndexAndExtract(kind, raw, rawBranchBase, "", "")
		if err != nil {
			indexErrs = append(indexErrs, fmt.Sprintf("%s parse: %v", kind, err))
			continue
		}
		succeededStores[kind] = true
		storeCatalog := make(map[string]string, len(assets))
		for _, a := range assets {
			key := a.Store + "/" + a.RelPath
			storeCatalog[key] = storeutil.ApplyMirrorURL(a.UpstreamURL, n.opts.UpstreamMirrorPrefix)
			allAssets = append(allAssets, a)
		}

		// Immediately merge this store's catalog and update Indexed count so 302 fallback & /internal/status
		// work right away without waiting for other stores or large downloads.
		n.mu.Lock()
		for k, v := range storeCatalog {
			n.catalog[k] = v
		}
		prefix := kind + "/"
		for k := range n.catalog {
			if strings.HasPrefix(k, prefix) {
				if _, ok := storeCatalog[k]; !ok {
					delete(n.catalog, k)
				}
			}
		}
		n.lastReport.Indexed = len(allAssets)
		n.mu.Unlock()
	}

	// Also index large GitHub Release assets (e.g. ArkEPass-Studio-* or >= LargeAssetThresholdBytes)
	// offloaded from Server A so Server B serves /files/releases/<tag>/<filename> at full bandwidth.
	if n.opts.GitHubAPIBase != "" && n.opts.GitHubRepo != "" {
		relAssets, relErr := n.fetchLargeReleaseAssets(ctx)
		if relErr != nil {
			indexErrs = append(indexErrs, fmt.Sprintf("%s index fetch: %v", storeutil.StoreReleases, relErr))
		} else {
			succeededStores[storeutil.StoreReleases] = true
			relCatalog := make(map[string]string, len(relAssets))
			for _, a := range relAssets {
				key := a.Store + "/" + a.RelPath
				relCatalog[key] = storeutil.ApplyMirrorURL(a.UpstreamURL, n.opts.UpstreamMirrorPrefix)
				allAssets = append(allAssets, a)
			}
			n.mu.Lock()
			for k, v := range relCatalog {
				n.catalog[k] = v
			}
			prefix := storeutil.StoreReleases + "/"
			for k := range n.catalog {
				if strings.HasPrefix(k, prefix) {
					if _, ok := relCatalog[k]; !ok {
						delete(n.catalog, k)
					}
				}
			}
			n.lastReport.Indexed = len(allAssets)
			n.mu.Unlock()
		}
	}

	var downloaded, skipped, transcoded atomic.Int64
	var dlErrsMu sync.Mutex
	var dlErrs []string

	jobs := make(chan storeutil.StoreAsset, len(allAssets))
	for _, a := range allAssets {
		jobs <- a
	}
	close(jobs)

	var wg sync.WaitGroup
	workers := n.opts.SyncConcurrency
	if workers > len(allAssets) && len(allAssets) > 0 {
		workers = len(allAssets)
	}
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for asset := range jobs {
				if ctx.Err() != nil {
					return
				}
				key := asset.Store + "/" + asset.RelPath
				dst := filepath.Join(n.filesRoot(), asset.Store, filepath.FromSlash(asset.RelPath))
				wantTranscode := n.shouldTranscodeAsset(asset)

				// 1. Idempotent manifest check: if upstream_sha256 matches and served file on disk matches
				//    (served_size, served_sha256), skip both download and transcode.
				if wantTranscode {
					if ov, ok := n.getManifestEntry(key); ok {
						upstreamMatch := (asset.SHA256 != "" && strings.EqualFold(ov.UpstreamSHA256, asset.SHA256)) ||
							(asset.SHA256 == "" && ov.UpstreamSHA256 != "")
						if upstreamMatch && isUpToDate(dst, ov.ServedSize, ov.ServedSHA256) {
							curSkipped := int(skipped.Add(1))
							n.mu.Lock()
							n.lastReport.Skipped = curSkipped
							n.mu.Unlock()
							continue
						}
					}
				}

				// 2. Existing disk file matches upstream (Size, SHA256):
				//    skip download; if operator zip transcode is enabled, inspect/transcode in-place.
				if isUpToDate(dst, asset.Size, asset.SHA256) {
					if !wantTranscode {
						curSkipped := int(skipped.Add(1))
						n.mu.Lock()
						n.lastReport.Skipped = curSkipped
						n.mu.Unlock()
						continue
					}
					preSize, preSHA, _ := storeutil.SHA256File(dst)
					upSHA := strings.ToLower(strings.TrimSpace(asset.SHA256))
					if upSHA == "" {
						upSHA = preSHA
					}
					didTranscode, servedSize, servedSHA, codecs, terr := n.runTranscodeZip(ctx, dst)
					if terr != nil {
						dlErrsMu.Lock()
						dlErrs = append(dlErrs, fmt.Sprintf("%s transcode: %v", key, terr))
						dlErrsMu.Unlock()
						continue
					}
					n.setManifestEntry(key, storeutil.AssetOverride{
						UpstreamSHA256: upSHA,
						ServedSHA256:   strings.ToLower(servedSHA),
						ServedSize:     servedSize,
						Transcoded:     didTranscode,
						Codecs:         codecs,
						UpdatedAt:      time.Now().UTC().Format(time.RFC3339),
					})
					if didTranscode {
						curTr := int(transcoded.Add(1))
						n.mu.Lock()
						n.lastReport.Transcoded = curTr
						n.totalBytes += servedSize - preSize
						n.mu.Unlock()
					} else {
						curSkipped := int(skipped.Add(1))
						n.mu.Lock()
						n.lastReport.Skipped = curSkipped
						n.mu.Unlock()
					}
					continue
				}

				// 3. Download from upstream, verify upstream SHA-256, then optionally transcode in-place.
				var oldSize int64
				var existed bool
				if st, serr := os.Stat(dst); serr == nil && !st.IsDir() {
					existed = true
					oldSize = st.Size()
				}
				dlURL := storeutil.ApplyMirrorURL(asset.UpstreamURL, n.opts.UpstreamMirrorPrefix)
				written, gotHash, err := storeutil.DownloadFileVerified(ctx, n.client, dlURL, dst, asset.SHA256, n.opts.GitHubToken)
				if err != nil {
					dlErrsMu.Lock()
					dlErrs = append(dlErrs, fmt.Sprintf("%s/%s: %v", asset.Store, asset.RelPath, err))
					dlErrsMu.Unlock()
					continue
				}
				curDownloaded := int(downloaded.Add(1))
				n.mu.Lock()
				n.lastReport.Downloaded = curDownloaded
				if !existed {
					n.fileCount++
					n.totalBytes += written
				} else {
					n.totalBytes += written - oldSize
				}
				n.mu.Unlock()

				if wantTranscode {
					didTranscode, servedSize, servedSHA, codecs, terr := n.runTranscodeZip(ctx, dst)
					if terr != nil {
						// Preserve the verified downloaded original file on disk; record transcode error.
						dlErrsMu.Lock()
						dlErrs = append(dlErrs, fmt.Sprintf("%s transcode: %v", key, terr))
						dlErrsMu.Unlock()
						continue
					}
					upSHA := strings.ToLower(strings.TrimSpace(asset.SHA256))
					if upSHA == "" {
						upSHA = gotHash
					}
					n.setManifestEntry(key, storeutil.AssetOverride{
						UpstreamSHA256: upSHA,
						ServedSHA256:   strings.ToLower(servedSHA),
						ServedSize:     servedSize,
						Transcoded:     didTranscode,
						Codecs:         codecs,
						UpdatedAt:      time.Now().UTC().Format(time.RFC3339),
					})
					if didTranscode {
						curTr := int(transcoded.Add(1))
						n.mu.Lock()
						n.lastReport.Transcoded = curTr
						n.totalBytes += servedSize - written
						n.mu.Unlock()
					}
				}
			}
		}()
	}
	wg.Wait()

	// Prune orphan files and stale manifest entries only for stores whose index was successfully fetched.
	// Always protect all community-published assets recorded in community_manifest.json.
	keepFiles := make(map[string]bool, len(allAssets))
	keepKeys := make(map[string]bool, len(allAssets))
	for _, a := range allAssets {
		p := filepath.Clean(filepath.Join(n.filesRoot(), a.Store, filepath.FromSlash(a.RelPath)))
		keepFiles[p] = true
		keepKeys[a.Store+"/"+a.RelPath] = true
	}
	n.mu.RLock()
	for k, rec := range n.community {
		storeKind := rec.Store
		relPath := rec.RelPath
		if storeKind == "" || relPath == "" {
			if slash := strings.IndexByte(k, '/'); slash > 0 {
				storeKind = k[:slash]
				relPath = k[slash+1:]
			}
		}
		if storeKind == "" || relPath == "" {
			continue
		}
		p := filepath.Clean(filepath.Join(n.filesRoot(), storeKind, filepath.FromSlash(relPath)))
		keepFiles[p] = true
		keepKeys[storeKind+"/"+relPath] = true
		keepKeys[k] = true
	}
	n.mu.RUnlock()
	pruned := 0
	for kind := range succeededStores {
		pruned += pruneStoreOrphans(filepath.Join(n.filesRoot(), kind), keepFiles)
	}
	n.pruneManifestOrphans(succeededStores, keepKeys)

	fileCount, totalBytes := scanDiskUsage(n.filesRoot())
	allErrs := append(indexErrs, dlErrs...)
	report := SyncReport{
		Indexed:    len(allAssets),
		Downloaded: int(downloaded.Load()),
		Skipped:    int(skipped.Load()),
		Transcoded: int(transcoded.Load()),
		Pruned:     pruned,
		Errors:     allErrs,
	}

	var combinedErr error
	if len(allErrs) > 0 {
		combinedErr = fmt.Errorf("%s", strings.Join(allErrs, "; "))
	}

	n.mu.Lock()
	n.lastSyncAt = time.Now().UTC()
	if combinedErr != nil {
		n.lastError = combinedErr.Error()
	} else {
		n.lastError = ""
	}
	n.fileCount = fileCount
	n.totalBytes = totalBytes
	n.lastReport = report
	n.mu.Unlock()
	return report, combinedErr
}

// SetCatalogForTest registers a valid index entry without downloading, useful for testing 302 fallback.
func (n *Node) SetCatalogEntry(storeKind, relPath, upstreamURL string) error {
	cleaned, err := storeutil.CleanRelPath(relPath)
	if err != nil {
		return err
	}
	n.mu.Lock()
	n.catalog[storeKind+"/"+cleaned] = storeutil.ApplyMirrorURL(upstreamURL, n.opts.UpstreamMirrorPrefix)
	n.mu.Unlock()
	return nil
}

func isUpToDate(dst string, expectedSize int64, expectedSHA256 string) bool {
	info, err := os.Stat(dst)
	if err != nil || info.IsDir() {
		return false
	}
	if expectedSize > 0 && info.Size() != expectedSize {
		return false
	}
	want := strings.ToLower(strings.TrimSpace(expectedSHA256))
	if want != "" {
		_, got, err := storeutil.SHA256File(dst)
		if err != nil || !strings.EqualFold(got, want) {
			return false
		}
		return true
	}
	return info.Size() > 0
}

func pruneStoreOrphans(storeDir string, keep map[string]bool) int {
	pruned := 0
	var dirs []string
	cleanRoot := filepath.Clean(storeDir)
	_ = filepath.WalkDir(storeDir, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		if d.IsDir() {
			if filepath.Clean(p) != cleanRoot {
				dirs = append(dirs, p)
			}
			return nil
		}
		if strings.HasSuffix(p, ".tmp") {
			return nil
		}
		if !keep[filepath.Clean(p)] {
			if os.Remove(p) == nil {
				pruned++
			}
		}
		return nil
	})
	for i := len(dirs) - 1; i >= 0; i-- {
		_ = os.Remove(dirs[i])
	}
	return pruned
}

type githubReleaseEntry struct {
	TagName    string `json:"tag_name"`
	Draft      bool   `json:"draft"`
	Prerelease bool   `json:"prerelease"`
	Assets     []struct {
		Name               string `json:"name"`
		Size               int64  `json:"size"`
		BrowserDownloadURL string `json:"browser_download_url"`
	} `json:"assets"`
}

func isEligibleOfficialRelease(r githubReleaseEntry) bool {
	if r.Draft || r.Prerelease {
		return false
	}
	tag := strings.TrimSpace(r.TagName)
	if tag == "" || strings.Contains(tag, "/") || strings.Contains(tag, "\\") || strings.Contains(tag, "..") {
		return false
	}
	low := strings.ToLower(tag)
	if strings.HasPrefix(low, "operator-packs-") ||
		strings.HasPrefix(low, "app-packs-") ||
		strings.HasPrefix(low, "theme-packs-") {
		return false
	}
	return true
}

func (n *Node) fetchLargeReleaseAssets(ctx context.Context) ([]storeutil.StoreAsset, error) {
	apiURL := fmt.Sprintf("%s/repos/%s/releases?per_page=30", n.opts.GitHubAPIBase, n.opts.GitHubRepo)
	raw, code, err := n.fetchIndexWithTimeout(ctx, apiURL)
	if err != nil {
		return nil, err
	}
	if code != http.StatusOK {
		return nil, fmt.Errorf("github releases API returned HTTP %d", code)
	}
	var all []githubReleaseEntry
	if err := json.Unmarshal(raw, &all); err != nil {
		return nil, fmt.Errorf("parse github releases JSON: %w", err)
	}

	var selected []githubReleaseEntry
	for _, r := range all {
		if !isEligibleOfficialRelease(r) {
			continue
		}
		selected = append(selected, r)
		if len(selected) >= n.opts.RetainReleaseVersions {
			break
		}
	}

	var out []storeutil.StoreAsset
	for _, rel := range selected {
		tag := strings.TrimSpace(rel.TagName)
		sums := make(map[string]string)
		for _, a := range rel.Assets {
			if strings.EqualFold(strings.TrimSpace(a.Name), "SHA256SUMS") {
				sumsURL := storeutil.ApplyMirrorURL(a.BrowserDownloadURL, n.opts.UpstreamMirrorPrefix)
				if b, sc, serr := n.fetchIndexWithTimeout(ctx, sumsURL); serr == nil && sc == http.StatusOK {
					sums = fwsync.ParseSHA256Sums(string(b))
				}
				break
			}
		}

		for _, a := range rel.Assets {
			safeName := filepath.Base(strings.TrimSpace(a.Name))
			if safeName == "" || safeName == "." || safeName == ".." {
				continue
			}
			if !fwsync.IsLargeReleaseAsset(safeName, a.Size, n.opts.LargeAssetThresholdBytes) {
				continue
			}
			relPath, cerr := storeutil.CleanRelPath(tag + "/" + safeName)
			if cerr != nil {
				continue
			}
			out = append(out, storeutil.StoreAsset{
				Store:       storeutil.StoreReleases,
				RelPath:     relPath,
				UpstreamURL: a.BrowserDownloadURL,
				SHA256:      sums[safeName],
				Size:        a.Size,
			})
		}
	}
	return out, nil
}

func scanDiskUsage(root string) (int, int64) {
	var count int
	var total int64
	_ = filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() || strings.HasSuffix(p, ".tmp") {
			return nil
		}
		if info, serr := d.Info(); serr == nil {
			count++
			total += info.Size()
		}
		return nil
	})
	return count, total
}

func (n *Node) isInternalAuthorized(r *http.Request) bool {
	if n.opts.InternalSyncToken == "" {
		return false
	}
	auth := strings.TrimSpace(r.Header.Get("Authorization"))
	if !strings.HasPrefix(auth, "Bearer ") && !strings.HasPrefix(auth, "bearer ") {
		return false
	}
	tok := strings.TrimSpace(auth[len("Bearer "):])
	return hmac.Equal([]byte(tok), []byte(n.opts.InternalSyncToken))
}

func (n *Node) HandleHealthz(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "service": "arkepass-asset-node"})
}

func (n *Node) HandleInternalSync(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !n.isInternalAuthorized(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	n.TriggerAsync()
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusAccepted)
	_ = json.NewEncoder(w).Encode(map[string]any{"accepted": true})
}

func (n *Node) HandleInternalStatus(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !n.isInternalAuthorized(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(n.Status())
}

// HandleInternalOverrides serves GET /internal/asset-overrides.json protected by INTERNAL_SYNC_TOKEN.
func (n *Node) HandleInternalOverrides(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !n.isInternalAuthorized(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(storeutil.AssetOverridesResponse{
		Overrides: n.activeOverridesSnapshot(),
	})
}

func validateCommunityParams(r *http.Request, requireZip bool) (string, string, error) {
	storeKind := strings.TrimSpace(r.URL.Query().Get("store"))
	if storeKind != storeutil.StoreOperators && storeKind != storeutil.StoreThemes {
		return "", "", fmt.Errorf("invalid store %q: only operators or themes allowed", storeKind)
	}
	rel, err := storeutil.CleanRelPath(r.URL.Query().Get("rel_path"))
	if err != nil {
		return "", "", fmt.Errorf("invalid rel_path: %w", err)
	}
	if !strings.HasPrefix(rel, "community/") {
		return "", "", fmt.Errorf("rel_path must start with community/: %q", rel)
	}
	if requireZip && !strings.HasSuffix(strings.ToLower(rel), ".zip") {
		return "", "", fmt.Errorf("rel_path must end with .zip: %q", rel)
	}
	return storeKind, rel, nil
}

// HandleInternalCommunityPublish serves POST /internal/community/publish protected by INTERNAL_SYNC_TOKEN.
// It streams a raw binary community .zip (up to 64 MiB) atomically into <DataDir>/files/<store>/<rel_path>,
// automatically transcodes HEVC/incompatible MP4s for operators when enabled, persists community_manifest.json,
// and updates disk usage counters.
func (n *Node) HandleInternalCommunityPublish(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !n.isInternalAuthorized(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}

	storeKind, rel, err := validateCommunityParams(r, true)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}

	dst := filepath.Join(n.filesRoot(), storeKind, filepath.FromSlash(rel))
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		http.Error(w, fmt.Sprintf("prepare dir: %v", err), http.StatusInternalServerError)
		return
	}

	tmpF, err := os.CreateTemp(filepath.Dir(dst), ".community-*.tmp")
	if err != nil {
		http.Error(w, fmt.Sprintf("create temp file: %v", err), http.StatusInternalServerError)
		return
	}
	tmpPath := tmpF.Name()
	cleanupTmp := true
	defer func() {
		if cleanupTmp {
			_ = os.Remove(tmpPath)
		}
	}()

	h := sha256.New()
	written, copyErr := io.Copy(io.MultiWriter(tmpF, h), io.LimitReader(r.Body, maxCommunityUploadBytes+1))
	closeErr := tmpF.Close()
	if copyErr != nil {
		http.Error(w, fmt.Sprintf("read body: %v", copyErr), http.StatusBadRequest)
		return
	}
	if closeErr != nil {
		http.Error(w, fmt.Sprintf("close temp file: %v", closeErr), http.StatusInternalServerError)
		return
	}
	if written == 0 {
		http.Error(w, "empty request body", http.StatusBadRequest)
		return
	}
	if written > maxCommunityUploadBytes {
		http.Error(w, "payload exceeds 64 MiB limit", http.StatusRequestEntityTooLarge)
		return
	}

	if err := os.Rename(tmpPath, dst); err != nil {
		http.Error(w, fmt.Sprintf("publish file: %v", err), http.StatusInternalServerError)
		return
	}
	cleanupTmp = false

	origSHA := strings.ToLower(hex.EncodeToString(h.Sum(nil)))
	servedSize := written
	servedSHA := origSHA
	var didTranscode bool
	var codecs []string
	var transcodeErr string

	if storeKind == storeutil.StoreOperators && (n.opts.AutoTranscodeHEVC || n.opts.TranscodeZipFn != nil) {
		tr, trSize, trSHA, trCodecs, terr := n.runTranscodeZip(r.Context(), dst)
		codecs = trCodecs
		if terr != nil {
			// Keep the uploaded original package on disk; report non-fatal transcode_error to caller.
			transcodeErr = terr.Error()
		} else {
			didTranscode = tr
			if trSize > 0 && trSHA != "" {
				servedSize = trSize
				servedSHA = strings.ToLower(strings.TrimSpace(trSHA))
			} else if sz, sha, serr := storeutil.SHA256File(dst); serr == nil {
				servedSize = sz
				servedSHA = strings.ToLower(sha)
			}
		}
	}

	if codecs == nil {
		codecs = []string{}
	}
	nowStr := time.Now().UTC().Format(time.RFC3339)
	key := storeKind + "/" + rel
	fileCount, totalBytes := scanDiskUsage(n.filesRoot())

	n.mu.Lock()
	n.community[key] = CommunityAssetRecord{
		Store:        storeKind,
		RelPath:      rel,
		ServedSize:   servedSize,
		ServedSHA256: servedSHA,
		Transcoded:   didTranscode,
		Codecs:       codecs,
		PublishedAt:  nowStr,
	}
	_ = n.saveCommunityManifestLocked()

	if didTranscode {
		n.manifest[key] = storeutil.AssetOverride{
			UpstreamSHA256: origSHA,
			ServedSHA256:   servedSHA,
			ServedSize:     servedSize,
			Transcoded:     true,
			Codecs:         codecs,
			UpdatedAt:      nowStr,
		}
		_ = n.saveManifestLocked()
	} else if _, existed := n.manifest[key]; existed {
		delete(n.manifest, key)
		_ = n.saveManifestLocked()
	}

	n.fileCount = fileCount
	n.totalBytes = totalBytes
	n.mu.Unlock()

	resp := map[string]any{
		"ok":            true,
		"store":         storeKind,
		"rel_path":      rel,
		"served_size":   servedSize,
		"served_sha256": servedSHA,
		"transcoded":    didTranscode,
		"codecs":        codecs,
	}
	if transcodeErr != "" {
		resp["transcode_error"] = transcodeErr
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(w).Encode(resp)
}

// HandleInternalCommunityAsset serves DELETE /internal/community/asset protected by INTERNAL_SYNC_TOKEN.
// It removes the community asset from disk (idempotent if already absent), deletes its entries from
// community_manifest.json and transcode_manifest.json, and refreshes disk usage counters.
func (n *Node) HandleInternalCommunityAsset(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodDelete {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !n.isInternalAuthorized(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}

	storeKind, rel, err := validateCommunityParams(r, false)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}

	dst := filepath.Join(n.filesRoot(), storeKind, filepath.FromSlash(rel))
	if err := os.Remove(dst); err != nil && !os.IsNotExist(err) {
		http.Error(w, fmt.Sprintf("delete file: %v", err), http.StatusInternalServerError)
		return
	}
	// Best-effort cleanup of empty nested subdirectories strictly inside files/<store>/community/.
	communityBase := filepath.Clean(filepath.Join(n.filesRoot(), storeKind, "community"))
	for dir := filepath.Dir(dst); dir != communityBase && strings.HasPrefix(dir, communityBase+string(filepath.Separator)); dir = filepath.Dir(dir) {
		if os.Remove(dir) != nil {
			break
		}
	}

	key := storeKind + "/" + rel
	fileCount, totalBytes := scanDiskUsage(n.filesRoot())

	n.mu.Lock()
	if _, ok := n.community[key]; ok {
		delete(n.community, key)
		_ = n.saveCommunityManifestLocked()
	}
	if _, ok := n.manifest[key]; ok {
		delete(n.manifest, key)
		_ = n.saveManifestLocked()
	}
	n.fileCount = fileCount
	n.totalBytes = totalBytes
	n.mu.Unlock()

	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(w).Encode(map[string]any{
		"ok":      true,
		"deleted": true,
	})
}

// Status returns the current asset node metrics.
func (n *Node) Status() Status {
	activeTranscoded := len(n.activeOverridesSnapshot())
	n.mu.RLock()
	defer n.mu.RUnlock()
	st := Status{
		Running:         n.running,
		LastError:       n.lastError,
		FileCount:       n.fileCount,
		TotalBytes:      n.totalBytes,
		TranscodedCount: activeTranscoded,
		LastReport:      n.lastReport,
	}
	if !n.lastSyncAt.IsZero() {
		st.LastSyncAt = n.lastSyncAt.UTC().Format(time.RFC3339)
	}
	return st
}

// HandleFiles serves GET /files/{operators,apps,themes,releases}/<relpath> with Range, immutable cache, CORS,
// and 302 Found upstream redirect fallback when a valid indexed file has not finished syncing yet.
func (n *Node) HandleFiles(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Content-Type, Range")

	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	trimmed := strings.TrimPrefix(r.URL.Path, "/files/")
	slash := strings.IndexByte(trimmed, '/')
	if slash <= 0 {
		http.NotFound(w, r)
		return
	}
	storeKind := trimmed[:slash]
	if storeKind != storeutil.StoreOperators &&
		storeKind != storeutil.StoreApps &&
		storeKind != storeutil.StoreThemes &&
		storeKind != storeutil.StoreReleases {
		http.NotFound(w, r)
		return
	}
	rel, err := storeutil.CleanRelPath(trimmed[slash+1:])
	if err != nil {
		http.NotFound(w, r)
		return
	}

	fullPath := filepath.Join(n.filesRoot(), storeKind, filepath.FromSlash(rel))
	f, err := os.Open(fullPath)
	if err == nil {
		defer f.Close()
		if stat, serr := f.Stat(); serr == nil && !stat.IsDir() {
			w.Header().Set("Accept-Ranges", "bytes")
			w.Header().Set("Cache-Control", "public, max-age=31536000, immutable")
			http.ServeContent(w, r, filepath.Base(rel), stat.ModTime(), f)
			return
		}
	}

	// Community assets exist exclusively on Server B; never 302-redirect missing community paths to GitHub.
	if strings.HasPrefix(rel, "community/") {
		http.NotFound(w, r)
		return
	}

	// File not yet on disk: check if it is a valid indexed asset and redirect 302 to upstream.
	key := storeKind + "/" + rel
	n.mu.RLock()
	upstreamURL := n.catalog[key]
	catalogEmpty := len(n.catalog) == 0
	n.mu.RUnlock()
	if upstreamURL != "" {
		w.Header().Set("Cache-Control", "no-cache")
		http.Redirect(w, r, upstreamURL, http.StatusFound)
		return
	}
	// During very early cold start before any store catalog is loaded, fall back to upstream raw URL
	// for whitelisted storeKind + validated CleanRelPath instead of returning 404.
	if catalogEmpty {
		if rawBranchBase := n.rawBranchBase(storeKind); rawBranchBase != "" {
			fallbackURL := storeutil.ApplyMirrorURL(rawBranchBase+"/"+rel, n.opts.UpstreamMirrorPrefix)
			w.Header().Set("Cache-Control", "no-cache")
			http.Redirect(w, r, fallbackURL, http.StatusFound)
			return
		}
		if storeKind == storeutil.StoreReleases && n.opts.GitHubRepo != "" && strings.Count(rel, "/") == 1 {
			ghReleaseURL := fmt.Sprintf("https://github.com/%s/releases/download/%s", n.opts.GitHubRepo, rel)
			fallbackURL := storeutil.ApplyMirrorURL(ghReleaseURL, n.opts.UpstreamMirrorPrefix)
			w.Header().Set("Cache-Control", "no-cache")
			http.Redirect(w, r, fallbackURL, http.StatusFound)
			return
		}
	}

	http.NotFound(w, r)
}
