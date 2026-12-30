package assetsync

import (
	"context"
	"crypto/hmac"
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const indexFetchTimeout = 30 * time.Second

// Options configures Server B's incremental large-asset synchronization and static distribution.
type Options struct {
	DataDir              string
	GitHubRepo           string
	GitHubToken          string
	GitHubRawBase        string
	UpstreamMirrorPrefix string
	InternalSyncToken    string
	SyncConcurrency      int
	SyncInterval         time.Duration
	OperatorsBranch      string
	AppsBranch           string
	ThemesBranch         string
	HTTPClient           *http.Client
}

// SyncReport summarizes one completed sync cycle.
type SyncReport struct {
	Indexed    int      `json:"indexed"`
	Downloaded int      `json:"downloaded"`
	Skipped    int      `json:"skipped"`
	Pruned     int      `json:"pruned"`
	Errors     []string `json:"errors,omitempty"`
}

// Status is returned by GET /internal/status.
type Status struct {
	Running    bool       `json:"running"`
	LastSyncAt string     `json:"last_sync_at,omitempty"`
	LastError  string     `json:"last_error,omitempty"`
	FileCount  int        `json:"file_count"`
	TotalBytes int64      `json:"total_bytes"`
	LastReport SyncReport `json:"last_report"`
}

// Node manages incremental large-asset sync and static file serving with 302 upstream fallback.
type Node struct {
	opts    Options
	client  *http.Client
	baseCtx context.Context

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
}

func New(baseCtx context.Context, opts Options) *Node {
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	if opts.SyncConcurrency <= 0 {
		opts.SyncConcurrency = 4
	}
	if opts.SyncInterval <= 0 {
		opts.SyncInterval = 6 * time.Hour
	}
	if opts.GitHubRawBase == "" {
		opts.GitHubRawBase = "https://raw.githubusercontent.com"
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
	opts.GitHubRawBase = strings.TrimRight(opts.GitHubRawBase, "/")
	opts.InternalSyncToken = strings.TrimSpace(opts.InternalSyncToken)

	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 10 * time.Minute}
	}
	return &Node{
		opts:    opts,
		client:  c,
		baseCtx: baseCtx,
		catalog: make(map[string]string),
	}
}

func (n *Node) filesRoot() string {
	return filepath.Join(n.opts.DataDir, "files")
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

	var downloaded, skipped atomic.Int64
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
				dst := filepath.Join(n.filesRoot(), asset.Store, filepath.FromSlash(asset.RelPath))
				if isUpToDate(dst, asset.Size, asset.SHA256) {
					curSkipped := int(skipped.Add(1))
					n.mu.Lock()
					n.lastReport.Skipped = curSkipped
					n.mu.Unlock()
					continue
				}
				var oldSize int64
				var existed bool
				if st, serr := os.Stat(dst); serr == nil && !st.IsDir() {
					existed = true
					oldSize = st.Size()
				}
				dlURL := storeutil.ApplyMirrorURL(asset.UpstreamURL, n.opts.UpstreamMirrorPrefix)
				written, _, err := storeutil.DownloadFileVerified(ctx, n.client, dlURL, dst, asset.SHA256, n.opts.GitHubToken)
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
			}
		}()
	}
	wg.Wait()

	// Prune orphan files only for stores whose index was successfully fetched.
	keepFiles := make(map[string]bool, len(allAssets))
	for _, a := range allAssets {
		p := filepath.Clean(filepath.Join(n.filesRoot(), a.Store, filepath.FromSlash(a.RelPath)))
		keepFiles[p] = true
	}
	pruned := 0
	for kind := range succeededStores {
		pruned += pruneStoreOrphans(filepath.Join(n.filesRoot(), kind), keepFiles)
	}

	fileCount, totalBytes := scanDiskUsage(n.filesRoot())
	allErrs := append(indexErrs, dlErrs...)
	report := SyncReport{
		Indexed:    len(allAssets),
		Downloaded: int(downloaded.Load()),
		Skipped:    int(skipped.Load()),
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
	_ = filepath.WalkDir(storeDir, func(p string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() {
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
	return pruned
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

// Status returns the current asset node metrics.
func (n *Node) Status() Status {
	n.mu.RLock()
	defer n.mu.RUnlock()
	st := Status{
		Running:    n.running,
		LastError:  n.lastError,
		FileCount:  n.fileCount,
		TotalBytes: n.totalBytes,
		LastReport: n.lastReport,
	}
	if !n.lastSyncAt.IsZero() {
		st.LastSyncAt = n.lastSyncAt.UTC().Format(time.RFC3339)
	}
	return st
}

// HandleFiles serves GET /files/{operators,apps,themes}/<relpath> with Range, immutable cache, CORS,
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
	if storeKind != storeutil.StoreOperators && storeKind != storeutil.StoreApps && storeKind != storeutil.StoreThemes {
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
	}

	http.NotFound(w, r)
}
