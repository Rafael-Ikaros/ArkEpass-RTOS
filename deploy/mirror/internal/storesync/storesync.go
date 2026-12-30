package storesync

import (
	"context"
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

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const (
	indexFetchTimeout          = 30 * time.Second
	previewFetchTimeout        = 30 * time.Second
	previewWorkerCount         = 8
	overrideSyncFetchTimeout   = 8 * time.Second
	overrideQuickFetchTimeout  = 3 * time.Second
	defaultOverrideRefreshTTL  = 60 * time.Second
)

// CommunityProvider returns approved community items formatted as store index entries
// for the given store kind ("operators" or "themes").
type CommunityProvider func(kind string) ([]map[string]any, error)

// Options configures Server A's lightweight store index & preview sync.
type Options struct {
	DataDir              string
	GitHubRepo           string
	GitHubToken          string
	GitHubRawBase        string
	UpstreamMirrorPrefix string
	HubPublicURL         string
	AssetNodePublicURL   string
	AssetNodeInternalURL string
	InternalSyncToken    string
	OverrideRefreshTTL   time.Duration
	OperatorsBranch      string
	AppsBranch           string
	ThemesBranch         string
	CommunityProvider    CommunityProvider
	HTTPClient           *http.Client
}

// StoreStat summarizes one store's sync status.
type StoreStat struct {
	Assets   int    `json:"assets"`
	Previews int    `json:"previews"`
	Error    string `json:"error,omitempty"`
}

// Status summarizes overall store index sync state.
type Status struct {
	LastSyncAt string               `json:"last_sync_at"`
	LastError  string               `json:"last_error,omitempty"`
	Stores     map[string]StoreStat `json:"stores"`
}

// Syncer fetches the 3 store indexes, rewrites large-file URLs to Server B, and caches thumbnails on Server A.
type Syncer struct {
	opts   Options
	client *http.Client

	mu         sync.RWMutex
	lastSyncAt time.Time
	lastError  string
	stats      map[string]StoreStat

	overrideMu          sync.Mutex
	overrideRefreshing  bool
	lastOverrideFetch   time.Time
	lastOverridesDigest string
	lastOverrides       map[string]storeutil.AssetOverride
}

func New(opts Options) *Syncer {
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
	if opts.OverrideRefreshTTL <= 0 {
		opts.OverrideRefreshTTL = defaultOverrideRefreshTTL
	}
	opts.GitHubRawBase = strings.TrimRight(opts.GitHubRawBase, "/")
	opts.HubPublicURL = strings.TrimRight(opts.HubPublicURL, "/")
	opts.AssetNodePublicURL = strings.TrimRight(opts.AssetNodePublicURL, "/")
	opts.AssetNodeInternalURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodeInternalURL), "/")
	opts.InternalSyncToken = strings.TrimSpace(opts.InternalSyncToken)
	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 60 * time.Second}
	}
	return &Syncer{
		opts:   opts,
		client: c,
		stats:  make(map[string]StoreStat),
	}
}

func (s *Syncer) storesRoot() string {
	return filepath.Join(s.opts.DataDir, "stores")
}

func (s *Syncer) previewsRoot() string {
	return filepath.Join(s.storesRoot(), "previews")
}

func (s *Syncer) Status() Status {
	s.mu.RLock()
	defer s.mu.RUnlock()
	copied := make(map[string]StoreStat, len(s.stats))
	for k, v := range s.stats {
		copied[k] = v
	}
	st := Status{
		LastError: s.lastError,
		Stores:    copied,
	}
	if !s.lastSyncAt.IsZero() {
		st.LastSyncAt = s.lastSyncAt.UTC().Format(time.RFC3339)
	}
	return st
}

type storeIndexSyncResult struct {
	kind     string
	assets   []storeutil.StoreAsset
	previews []storeutil.PreviewAsset
	errMsg   string
}

func (s *Syncer) fetchIndexWithTimeout(ctx context.Context, indexURL string) ([]byte, int, error) {
	reqCtx, cancel := context.WithTimeout(ctx, indexFetchTimeout)
	defer cancel()
	return storeutil.FetchBytes(reqCtx, s.client, indexURL, 16*1024*1024, s.opts.GitHubToken)
}

func (s *Syncer) downloadPreviewWithTimeout(ctx context.Context, dlURL, dst, expectedSHA256 string) error {
	reqCtx, cancel := context.WithTimeout(ctx, previewFetchTimeout)
	defer cancel()
	_, _, err := storeutil.DownloadFileVerified(reqCtx, s.client, dlURL, dst, expectedSHA256, s.opts.GitHubToken)
	return err
}

func (s *Syncer) rawBranchBase(kind string) string {
	var branch string
	switch kind {
	case storeutil.StoreOperators:
		branch = s.opts.OperatorsBranch
	case storeutil.StoreApps:
		branch = s.opts.AppsBranch
	case storeutil.StoreThemes:
		branch = s.opts.ThemesBranch
	default:
		return ""
	}
	return fmt.Sprintf("%s/%s/%s", s.opts.GitHubRawBase, s.opts.GitHubRepo, branch)
}

// SetCommunityProvider wires or updates the community item provider after Syncer construction.
func (s *Syncer) SetCommunityProvider(provider CommunityProvider) {
	s.mu.Lock()
	s.opts.CommunityProvider = provider
	s.mu.Unlock()
}

func (s *Syncer) getCommunityItems(kind string) []map[string]any {
	s.mu.RLock()
	provider := s.opts.CommunityProvider
	s.mu.RUnlock()
	if provider == nil || (kind != storeutil.StoreOperators && kind != storeutil.StoreThemes) {
		return nil
	}
	items, err := provider(kind)
	if err != nil {
		return nil
	}
	return items
}

func (s *Syncer) mergeCommunity(kind string, indexJSON []byte) ([]byte, error) {
	if kind != storeutil.StoreOperators && kind != storeutil.StoreThemes {
		return indexJSON, nil
	}
	items := s.getCommunityItems(kind)
	if len(items) == 0 {
		return indexJSON, nil
	}
	merged, _, err := storeutil.MergeCommunityEntries(indexJSON, kind, items)
	if err != nil {
		return nil, err
	}
	return merged, nil
}

// RebuildWithCommunity immediately regenerates /api/v1/store/{operators,themes}/index.json
// by combining the cached upstream raw index (or an empty skeleton before first upstream sync)
// with cached Server B transcode overrides and all currently approved community items.
func (s *Syncer) RebuildWithCommunity(kind string) error {
	if kind != storeutil.StoreOperators && kind != storeutil.StoreThemes {
		return fmt.Errorf("unsupported community store kind: %q", kind)
	}
	storeDir := filepath.Join(s.storesRoot(), kind)
	indexDst := filepath.Join(storeDir, "index.json")
	rawBasePath := filepath.Join(storeDir, "index.raw.json")

	var rawBase []byte
	if raw, err := os.ReadFile(rawBasePath); err == nil && len(raw) > 0 {
		rawBase = raw
	} else {
		branch := s.opts.OperatorsBranch
		if kind == storeutil.StoreThemes {
			branch = s.opts.ThemesBranch
		}
		skeleton := map[string]any{
			"schema":       1,
			"kind":         kind,
			"branch":       branch,
			"repo":         s.opts.GitHubRepo,
			"generated_at": time.Now().UTC().Format(time.RFC3339),
			"total":        0,
			kind:           []any{},
		}
		b, err := json.Marshal(skeleton)
		if err != nil {
			return err
		}
		rawBase = b
	}

	var overrides map[string]storeutil.AssetOverride
	if kind == storeutil.StoreOperators {
		s.overrideMu.Lock()
		overrides = s.lastOverrides
		s.overrideMu.Unlock()
	}

	rewritten, _, _, err := storeutil.RewriteIndexAndExtractWithOverrides(
		kind,
		rawBase,
		s.rawBranchBase(kind),
		s.opts.AssetNodePublicURL,
		s.opts.HubPublicURL,
		overrides,
	)
	if err != nil {
		return err
	}
	merged, err := s.mergeCommunity(kind, rewritten)
	if err != nil {
		return err
	}
	return storeutil.AtomicWriteFile(indexDst, merged, 0o644)
}

func (s *Syncer) fetchAssetOverrides(ctx context.Context, timeout time.Duration) (map[string]storeutil.AssetOverride, string, error) {
	if s.opts.AssetNodeInternalURL == "" {
		return nil, "", nil
	}
	reqCtx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodGet, s.opts.AssetNodeInternalURL+"/internal/asset-overrides.json", nil)
	if err != nil {
		return nil, "", err
	}
	req.Header.Set("User-Agent", "ArkEPass-Hub/1.0")
	req.Header.Set("Accept", "application/json")
	if s.opts.InternalSyncToken != "" {
		req.Header.Set("Authorization", "Bearer "+s.opts.InternalSyncToken)
	}
	resp, err := s.client.Do(req)
	if err != nil {
		return nil, "", err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, "", fmt.Errorf("asset overrides HTTP %d", resp.StatusCode)
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, 4*1024*1024))
	if err != nil {
		return nil, "", err
	}
	var payload storeutil.AssetOverridesResponse
	if err := json.Unmarshal(body, &payload); err != nil {
		return nil, "", fmt.Errorf("decode asset overrides: %w", err)
	}
	if payload.Overrides == nil {
		payload.Overrides = make(map[string]storeutil.AssetOverride)
	}
	canonical, err := json.Marshal(payload.Overrides)
	if err != nil {
		return nil, "", err
	}
	return payload.Overrides, storeutil.SHA256Bytes(canonical), nil
}

func (s *Syncer) maybeRefreshOperatorOverrides(ctx context.Context) {
	if s.opts.AssetNodeInternalURL == "" {
		return
	}
	s.overrideMu.Lock()
	if s.overrideRefreshing || (!s.lastOverrideFetch.IsZero() && time.Since(s.lastOverrideFetch) < s.opts.OverrideRefreshTTL) {
		s.overrideMu.Unlock()
		return
	}
	s.overrideRefreshing = true
	s.lastOverrideFetch = time.Now()
	prevDigest := s.lastOverridesDigest
	hasPrev := s.lastOverrides != nil
	s.overrideMu.Unlock()

	defer func() {
		s.overrideMu.Lock()
		s.overrideRefreshing = false
		s.overrideMu.Unlock()
	}()

	overrides, digest, err := s.fetchAssetOverrides(ctx, overrideQuickFetchTimeout)
	if err != nil {
		// Fail-open: silently keep existing cached operators/index.json.
		return
	}
	if hasPrev && digest == prevDigest {
		return
	}

	opDir := filepath.Join(s.storesRoot(), storeutil.StoreOperators)
	indexDst := filepath.Join(opDir, "index.json")
	rawBasePath := filepath.Join(opDir, "index.raw.json")

	var updated []byte
	if rawBase, rerr := os.ReadFile(rawBasePath); rerr == nil && len(rawBase) > 0 {
		rewritten, _, _, werr := storeutil.RewriteIndexAndExtractWithOverrides(
			storeutil.StoreOperators,
			rawBase,
			s.rawBranchBase(storeutil.StoreOperators),
			s.opts.AssetNodePublicURL,
			s.opts.HubPublicURL,
			overrides,
		)
		if werr != nil {
			return
		}
		if merged, merr := s.mergeCommunity(storeutil.StoreOperators, rewritten); merr == nil {
			updated = merged
		} else {
			updated = rewritten
		}
	} else if curIdx, rerr := os.ReadFile(indexDst); rerr == nil && len(curIdx) > 0 {
		rewritten, _, werr := storeutil.ApplyOperatorOverrides(curIdx, overrides)
		if werr != nil {
			return
		}
		if merged, merr := s.mergeCommunity(storeutil.StoreOperators, rewritten); merr == nil {
			updated = merged
		} else {
			updated = rewritten
		}
	} else {
		return
	}

	if err := storeutil.AtomicWriteFile(indexDst, updated, 0o644); err != nil {
		return
	}
	s.overrideMu.Lock()
	s.lastOverrides = overrides
	s.lastOverridesDigest = digest
	s.overrideMu.Unlock()
}

func (s *Syncer) setStoreStat(kind string, stat StoreStat) {
	s.mu.Lock()
	s.stats[kind] = stat
	s.mu.Unlock()
}

// Sync runs a two-phase sync:
// Phase 1 fetches, rewrites, and atomically writes all 3 store index.json files concurrently with a 30s timeout each
// so /api/v1/store/{operators,apps,themes}/index.json become 200 OK within seconds of cold start.
// Phase 2 caches missing/changed previews concurrently using a bounded worker pool with per-file 30s timeouts.
func (s *Syncer) Sync(ctx context.Context) error {
	branches := map[string]string{
		storeutil.StoreOperators: s.opts.OperatorsBranch,
		storeutil.StoreApps:      s.opts.AppsBranch,
		storeutil.StoreThemes:    s.opts.ThemesBranch,
	}
	kinds := []string{storeutil.StoreOperators, storeutil.StoreApps, storeutil.StoreThemes}

	// Phase 1: Fetch, rewrite, and atomically publish all 3 index.json files concurrently.
	results := make([]storeIndexSyncResult, len(kinds))
	var indexWG sync.WaitGroup
	for idx, kind := range kinds {
		indexWG.Add(1)
		go func(i int, k string) {
			defer indexWG.Done()
			branch := branches[k]
			rawBranchBase := fmt.Sprintf("%s/%s/%s", s.opts.GitHubRawBase, s.opts.GitHubRepo, branch)
			indexURL := storeutil.ApplyMirrorURL(rawBranchBase+"/index.json", s.opts.UpstreamMirrorPrefix)

			raw, code, err := s.fetchIndexWithTimeout(ctx, indexURL)
			if err != nil {
				msg := fmt.Sprintf("%s index fetch: %v", k, err)
				results[i] = storeIndexSyncResult{kind: k, errMsg: msg}
				s.setStoreStat(k, StoreStat{Error: msg})
				return
			}
			if code != http.StatusOK {
				msg := fmt.Sprintf("%s index HTTP %d", k, code)
				results[i] = storeIndexSyncResult{kind: k, errMsg: msg}
				s.setStoreStat(k, StoreStat{Error: msg})
				return
			}

			var overrides map[string]storeutil.AssetOverride
			if k == storeutil.StoreOperators || k == storeutil.StoreThemes {
				rawDst := filepath.Join(s.storesRoot(), k, "index.raw.json")
				_ = storeutil.AtomicWriteFile(rawDst, raw, 0o644)
			}
			if k == storeutil.StoreOperators {
				if s.opts.AssetNodeInternalURL != "" {
					if fetched, digest, oerr := s.fetchAssetOverrides(ctx, overrideSyncFetchTimeout); oerr == nil {
						overrides = fetched
						s.overrideMu.Lock()
						s.lastOverrides = fetched
						s.lastOverridesDigest = digest
						s.lastOverrideFetch = time.Now()
						s.overrideMu.Unlock()
					} else {
						// Fail-open: reuse last known overrides if any, never block Sync().
						s.overrideMu.Lock()
						overrides = s.lastOverrides
						s.overrideMu.Unlock()
					}
				}
			}

			rewritten, assets, previews, err := storeutil.RewriteIndexAndExtractWithOverrides(
				k, raw, rawBranchBase, s.opts.AssetNodePublicURL, s.opts.HubPublicURL, overrides,
			)
			if err != nil {
				msg := fmt.Sprintf("%s rewrite: %v", k, err)
				results[i] = storeIndexSyncResult{kind: k, errMsg: msg}
				s.setStoreStat(k, StoreStat{Error: msg})
				return
			}
			if k == storeutil.StoreOperators || k == storeutil.StoreThemes {
				if merged, merr := s.mergeCommunity(k, rewritten); merr == nil {
					rewritten = merged
				}
			}

			indexDst := filepath.Join(s.storesRoot(), k, "index.json")
			if err := storeutil.AtomicWriteFile(indexDst, rewritten, 0o644); err != nil {
				msg := fmt.Sprintf("%s write index: %v", k, err)
				results[i] = storeIndexSyncResult{kind: k, errMsg: msg}
				s.setStoreStat(k, StoreStat{Error: msg})
				return
			}

			// Publish initial store stat immediately so /api/admin/sync/status reflects all 3 stores right away.
			s.mu.Lock()
			prevPreviews := s.stats[k].Previews
			s.stats[k] = StoreStat{
				Assets:   len(assets),
				Previews: prevPreviews,
			}
			s.mu.Unlock()

			results[i] = storeIndexSyncResult{
				kind:     k,
				assets:   assets,
				previews: previews,
			}
		}(idx, kind)
	}
	indexWG.Wait()

	// Phase 2: Concurrently cache previews per store with a bounded 8-worker pool and 30s per-file timeout.
	var errs []string
	for _, res := range results {
		if res.errMsg != "" {
			errs = append(errs, res.errMsg)
			continue
		}
		cachedPreviews := s.syncStorePreviews(ctx, res.kind, res.previews)
		s.setStoreStat(res.kind, StoreStat{
			Assets:   len(res.assets),
			Previews: cachedPreviews,
		})
	}

	var combinedErr error
	if len(errs) > 0 {
		combinedErr = fmt.Errorf("%s", strings.Join(errs, "; "))
	}

	s.mu.Lock()
	s.lastSyncAt = time.Now().UTC()
	if combinedErr != nil {
		s.lastError = combinedErr.Error()
	} else {
		s.lastError = ""
	}
	s.mu.Unlock()
	return combinedErr
}

func (s *Syncer) syncStorePreviews(ctx context.Context, kind string, previews []storeutil.PreviewAsset) int {
	keepPreviews := make(map[string]bool, len(previews))
	jobs := make(chan storeutil.PreviewAsset, len(previews))
	for _, pv := range previews {
		dst := filepath.Join(s.previewsRoot(), kind, filepath.FromSlash(pv.RelPath))
		keepPreviews[filepath.Clean(dst)] = true
		jobs <- pv
	}
	close(jobs)

	var cached atomic.Int64
	workers := previewWorkerCount
	if workers > len(previews) {
		workers = len(previews)
	}
	var wg sync.WaitGroup
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for pv := range jobs {
				if ctx.Err() != nil {
					return
				}
				dst := filepath.Join(s.previewsRoot(), kind, filepath.FromSlash(pv.RelPath))
				if existingSize, existingHash, serr := storeutil.SHA256File(dst); serr == nil && existingSize > 0 {
					if pv.SHA256 == "" || strings.EqualFold(existingHash, pv.SHA256) {
						cached.Add(1)
						continue
					}
				}
				dlURL := storeutil.ApplyMirrorURL(pv.UpstreamURL, s.opts.UpstreamMirrorPrefix)
				if derr := s.downloadPreviewWithTimeout(ctx, dlURL, dst, pv.SHA256); derr == nil {
					cached.Add(1)
				}
			}
		}()
	}
	wg.Wait()

	pruneOrphanFiles(filepath.Join(s.previewsRoot(), kind), keepPreviews)
	return int(cached.Load())
}

// HandleIndex serves GET /api/v1/store/{operators,apps,themes}/index.json.
func (s *Syncer) HandleIndex(w http.ResponseWriter, r *http.Request) {
	setCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	trimmed := strings.TrimPrefix(r.URL.Path, "/api/v1/store/")
	parts := strings.Split(trimmed, "/")
	if len(parts) != 2 || parts[1] != "index.json" {
		http.NotFound(w, r)
		return
	}
	kind := parts[0]
	if kind != storeutil.StoreOperators && kind != storeutil.StoreApps && kind != storeutil.StoreThemes {
		http.NotFound(w, r)
		return
	}

	if kind == storeutil.StoreOperators {
		s.maybeRefreshOperatorOverrides(r.Context())
	}

	data, err := os.ReadFile(filepath.Join(s.storesRoot(), kind, "index.json"))
	if err != nil {
		http.Error(w, "store index not synced yet", http.StatusServiceUnavailable)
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

// HandlePreview serves GET /files/store-previews/{operators,apps,themes}/<relpath>.
func (s *Syncer) HandlePreview(w http.ResponseWriter, r *http.Request) {
	setCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	trimmed := strings.TrimPrefix(r.URL.Path, "/files/store-previews/")
	slash := strings.IndexByte(trimmed, '/')
	if slash <= 0 {
		http.NotFound(w, r)
		return
	}
	kind := trimmed[:slash]
	if kind != storeutil.StoreOperators && kind != storeutil.StoreApps && kind != storeutil.StoreThemes {
		http.NotFound(w, r)
		return
	}
	rel, err := storeutil.CleanRelPath(trimmed[slash+1:])
	if err != nil {
		http.NotFound(w, r)
		return
	}
	fullPath := filepath.Join(s.previewsRoot(), kind, filepath.FromSlash(rel))
	f, err := os.Open(fullPath)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	defer f.Close()
	stat, err := f.Stat()
	if err != nil || stat.IsDir() {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Cache-Control", "public, max-age=86400")
	http.ServeContent(w, r, filepath.Base(rel), stat.ModTime(), f)
}

func pruneOrphanFiles(root string, keep map[string]bool) {
	communityDir := filepath.Clean(filepath.Join(root, "community"))
	_ = filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		cleaned := filepath.Clean(p)
		if d.IsDir() {
			// Protect community previews stored under previews/<kind>/community/.
			if cleaned == communityDir {
				return filepath.SkipDir
			}
			return nil
		}
		if strings.HasPrefix(cleaned, communityDir+string(filepath.Separator)) {
			return nil
		}
		if !keep[cleaned] {
			_ = os.Remove(p)
		}
		return nil
	})
}

func setCORS(w http.ResponseWriter) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Content-Type")
}
