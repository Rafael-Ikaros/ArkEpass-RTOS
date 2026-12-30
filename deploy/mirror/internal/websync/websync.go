package websync

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const (
	treeFetchTimeout = 30 * time.Second
	fileFetchTimeout = 30 * time.Second
	maxTreeJSONBytes = 16 * 1024 * 1024
	maxWebFileBytes  = 32 * 1024 * 1024
)

// Options configures incremental web/ static site synchronization and serving on Server A.
type Options struct {
	DataDir              string
	FallbackDir          string
	GitHubRepo           string
	GitHubToken          string
	GitHubAPIBase        string
	GitHubRawBase        string
	UpstreamMirrorPrefix string
	WebBranch            string
	WebSubdir            string
	HTTPClient           *http.Client
}

// Status exposes the web static sync state for /api/admin/sync/status.
type Status struct {
	LastSyncAt string `json:"last_sync_at,omitempty"`
	LastError  string `json:"last_error,omitempty"`
	FileCount  int    `json:"file_count"`
	Branch     string `json:"branch"`
	Source     string `json:"source"` // "synced" or "fallback"
}

// Syncer incrementally pulls web/ from GitHub via the Git Trees API and serves it
// with automatic fallback to a read-only mounted directory during cold start or outages.
type Syncer struct {
	opts   Options
	client *http.Client

	syncMu     sync.Mutex
	mu         sync.RWMutex
	lastSyncAt time.Time
	lastError  string
	fileCount  int
	source     string
}

func New(opts Options) *Syncer {
	if opts.GitHubAPIBase == "" {
		opts.GitHubAPIBase = "https://api.github.com"
	}
	if opts.GitHubRawBase == "" {
		opts.GitHubRawBase = "https://raw.githubusercontent.com"
	}
	if strings.TrimSpace(opts.WebBranch) == "" {
		opts.WebBranch = "main"
	}
	if strings.TrimSpace(opts.WebSubdir) == "" {
		opts.WebSubdir = "web"
	}
	opts.GitHubAPIBase = strings.TrimRight(strings.TrimSpace(opts.GitHubAPIBase), "/")
	opts.GitHubRawBase = strings.TrimRight(strings.TrimSpace(opts.GitHubRawBase), "/")
	opts.GitHubRepo = strings.Trim(strings.TrimSpace(opts.GitHubRepo), "/")
	opts.WebBranch = strings.Trim(strings.TrimSpace(opts.WebBranch), "/")
	opts.WebSubdir = strings.Trim(strings.TrimSpace(opts.WebSubdir), "/")
	opts.FallbackDir = strings.TrimSpace(opts.FallbackDir)

	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 60 * time.Second}
	}

	s := &Syncer{
		opts:   opts,
		client: c,
		source: "fallback",
	}
	if s.hasSyncedIndex() {
		s.source = "synced"
		if manifest := s.loadManifest(); len(manifest) > 0 {
			s.fileCount = len(manifest)
		} else {
			s.fileCount = countRegularFiles(s.currentDir())
		}
	} else if opts.FallbackDir != "" {
		s.fileCount = countRegularFiles(opts.FallbackDir)
	}
	return s
}

func (s *Syncer) webRoot() string {
	return filepath.Join(s.opts.DataDir, "web")
}

func (s *Syncer) currentDir() string {
	return filepath.Join(s.webRoot(), "current")
}

func (s *Syncer) manifestPath() string {
	return filepath.Join(s.webRoot(), ".manifest.json")
}

func (s *Syncer) hasSyncedIndex() bool {
	if s.opts.DataDir == "" {
		return false
	}
	return fileExistsNonDir(filepath.Join(s.currentDir(), "index.html"))
}

func (s *Syncer) loadManifest() map[string]string {
	out := make(map[string]string)
	raw, err := os.ReadFile(s.manifestPath())
	if err != nil {
		return out
	}
	_ = json.Unmarshal(raw, &out)
	if out == nil {
		return make(map[string]string)
	}
	return out
}

// Status returns the current web sync snapshot.
func (s *Syncer) Status() Status {
	s.mu.RLock()
	defer s.mu.RUnlock()
	st := Status{
		LastError: s.lastError,
		FileCount: s.fileCount,
		Branch:    s.opts.WebBranch,
		Source:    s.source,
	}
	if !s.lastSyncAt.IsZero() {
		st.LastSyncAt = s.lastSyncAt.UTC().Format(time.RFC3339)
	}
	return st
}

type gitTreeResponse struct {
	SHA       string         `json:"sha"`
	Truncated bool           `json:"truncated"`
	Tree      []gitTreeEntry `json:"tree"`
}

type gitTreeEntry struct {
	Path string `json:"path"`
	Type string `json:"type"`
	SHA  string `json:"sha"`
	Size int64  `json:"size"`
}

func (s *Syncer) fetchGitTree(ctx context.Context) (*gitTreeResponse, error) {
	if s.opts.GitHubRepo == "" {
		return nil, errors.New("github repo is empty")
	}
	treeURL := fmt.Sprintf("%s/repos/%s/git/trees/%s?recursive=1",
		s.opts.GitHubAPIBase, s.opts.GitHubRepo, url.PathEscape(s.opts.WebBranch))

	reqCtx, cancel := context.WithTimeout(ctx, treeFetchTimeout)
	defer cancel()

	req, err := http.NewRequestWithContext(reqCtx, http.MethodGet, treeURL, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("User-Agent", "ArkEPass-Mirror/1.0")
	req.Header.Set("Accept", "application/vnd.github+json")
	if s.opts.GitHubToken != "" {
		req.Header.Set("Authorization", "Bearer "+s.opts.GitHubToken)
	}

	resp, err := s.client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxTreeJSONBytes))
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("git tree HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	var parsed gitTreeResponse
	if err := json.Unmarshal(body, &parsed); err != nil {
		return nil, fmt.Errorf("decode git tree: %w", err)
	}
	return &parsed, nil
}

func (s *Syncer) fetchWebFile(ctx context.Context, relPath string) ([]byte, error) {
	rawURL := fmt.Sprintf("%s/%s/%s/%s/%s",
		s.opts.GitHubRawBase,
		s.opts.GitHubRepo,
		encodeURLPath(s.opts.WebBranch),
		encodeURLPath(s.opts.WebSubdir),
		encodeURLPath(relPath),
	)
	dlURL := storeutil.ApplyMirrorURL(rawURL, s.opts.UpstreamMirrorPrefix)

	reqCtx, cancel := context.WithTimeout(ctx, fileFetchTimeout)
	defer cancel()
	data, code, err := storeutil.FetchBytes(reqCtx, s.client, dlURL, maxWebFileBytes, s.opts.GitHubToken)
	if err != nil {
		return nil, err
	}
	if code != http.StatusOK {
		return nil, fmt.Errorf("download %s: HTTP %d", relPath, code)
	}
	return data, nil
}

// Sync incrementally fetches changed web/ files from GitHub, atomically updates
// <DataDir>/web/current/, prunes removed files, and writes <DataDir>/web/.manifest.json.
// If upstream fetch fails, existing synced files (or FallbackDir) remain untouched.
func (s *Syncer) Sync(ctx context.Context) error {
	s.syncMu.Lock()
	defer s.syncMu.Unlock()

	recordErr := func(err error) error {
		s.mu.Lock()
		s.lastError = err.Error()
		if s.hasSyncedIndex() {
			s.source = "synced"
		} else {
			s.source = "fallback"
		}
		s.mu.Unlock()
		return err
	}

	tree, err := s.fetchGitTree(ctx)
	if err != nil {
		return recordErr(fmt.Errorf("web tree fetch: %w", err))
	}

	prefix := s.opts.WebSubdir + "/"
	desired := make(map[string]string)
	for _, entry := range tree.Tree {
		if entry.Type != "blob" {
			continue
		}
		if !strings.HasPrefix(entry.Path, prefix) {
			continue
		}
		rawRel := strings.TrimPrefix(entry.Path, prefix)
		rel, cerr := storeutil.CleanRelPath(rawRel)
		if cerr != nil {
			return recordErr(fmt.Errorf("web unsafe path %q: %w", entry.Path, cerr))
		}
		desired[rel] = strings.TrimSpace(entry.SHA)
	}
	if len(desired) == 0 {
		return recordErr(fmt.Errorf("web tree under %s/ is empty", s.opts.WebSubdir))
	}
	if _, hasIndex := desired["index.html"]; !hasIndex {
		return recordErr(fmt.Errorf("web tree under %s/ missing index.html", s.opts.WebSubdir))
	}

	prevManifest := s.loadManifest()
	curDir := s.currentDir()

	// Phase 1: Download all new/changed files first so partial network failures never leave
	// current/ with mismatched HTML/JS/CSS assets.
	pendingWrites := make(map[string][]byte)
	for rel, sha := range desired {
		dst := filepath.Join(curDir, filepath.FromSlash(rel))
		if prevSHA, ok := prevManifest[rel]; ok && prevSHA != "" && prevSHA == sha && fileExistsNonDir(dst) {
			continue
		}
		data, ferr := s.fetchWebFile(ctx, rel)
		if ferr != nil {
			return recordErr(fmt.Errorf("web file %s: %w", rel, ferr))
		}
		pendingWrites[rel] = data
	}

	// Phase 2: Atomically publish changed files into <DataDir>/web/current/.
	if err := os.MkdirAll(curDir, 0o755); err != nil {
		return recordErr(err)
	}
	for rel, data := range pendingWrites {
		dst := filepath.Join(curDir, filepath.FromSlash(rel))
		if err := storeutil.AtomicWriteFile(dst, data, 0o644); err != nil {
			return recordErr(fmt.Errorf("web write %s: %w", rel, err))
		}
	}

	// Phase 3: Prune files removed from upstream web/ tree.
	keepFiles := make(map[string]bool, len(desired))
	for rel := range desired {
		keepFiles[filepath.Clean(filepath.Join(curDir, filepath.FromSlash(rel)))] = true
	}
	pruneRemovedFiles(curDir, keepFiles)

	// Phase 4: Atomically persist <DataDir>/web/.manifest.json.
	manifestBytes, err := json.MarshalIndent(desired, "", "  ")
	if err != nil {
		return recordErr(err)
	}
	if err := storeutil.AtomicWriteFile(s.manifestPath(), append(manifestBytes, '\n'), 0o644); err != nil {
		return recordErr(fmt.Errorf("web write manifest: %w", err))
	}

	s.mu.Lock()
	s.lastSyncAt = time.Now().UTC()
	s.lastError = ""
	s.fileCount = len(desired)
	s.source = "synced"
	s.mu.Unlock()
	return nil
}

func (s *Syncer) activeWebRoot() (string, string) {
	if s.hasSyncedIndex() {
		return s.currentDir(), "synced"
	}
	if s.opts.FallbackDir != "" && fileExistsNonDir(filepath.Join(s.opts.FallbackDir, "index.html")) {
		return s.opts.FallbackDir, "fallback"
	}
	return "", ""
}

// HandleWeb serves the WebUSB static console from <DataDir>/web/current (preferring hot-synced
// content) with seamless fallback to FallbackDir (/srv/web).
func (s *Syncer) HandleWeb(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Referrer-Policy", "strict-origin-when-cross-origin")

	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	root, source := s.activeWebRoot()
	if root == "" {
		http.Error(w, "web console assets unavailable", http.StatusServiceUnavailable)
		return
	}
	w.Header().Set("X-ArkEPass-Web-Source", source)

	rawPath := r.URL.Path
	if strings.Contains(rawPath, "\\") || strings.Contains(rawPath, "\x00") {
		http.NotFound(w, r)
		return
	}
	// Reject explicit traversal segments before CleanRelPath normalizes them.
	for _, seg := range strings.Split(rawPath, "/") {
		if seg == ".." {
			http.NotFound(w, r)
			return
		}
	}

	var rel string
	trimmed := strings.TrimPrefix(rawPath, "/")
	if trimmed == "" || strings.HasSuffix(rawPath, "/") {
		if trimmed == "" {
			rel = "index.html"
		} else {
			cleaned, err := storeutil.CleanRelPath(trimmed + "index.html")
			if err != nil {
				http.NotFound(w, r)
				return
			}
			rel = cleaned
		}
	} else {
		cleaned, err := storeutil.CleanRelPath(trimmed)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		rel = cleaned
	}

	rootAbs, err := filepath.Abs(root)
	if err != nil {
		http.Error(w, "internal error", http.StatusInternalServerError)
		return
	}
	target := filepath.Join(rootAbs, filepath.FromSlash(rel))
	relCheck, rerr := filepath.Rel(rootAbs, target)
	if rerr != nil || relCheck == ".." || strings.HasPrefix(relCheck, ".."+string(filepath.Separator)) {
		http.NotFound(w, r)
		return
	}

	if !fileExistsNonDir(target) {
		// Match Caddy `try_files {path} /index.html` for non-asset SPA routes,
		// while returning 404 for missing explicit static asset files.
		if hasExplicitFileExt(rel) {
			http.NotFound(w, r)
			return
		}
		rel = "index.html"
		target = filepath.Join(rootAbs, "index.html")
	}

	f, err := os.Open(target)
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

	w.Header().Set("Cache-Control", cacheControlForWebFile(rel))
	http.ServeContent(w, r, filepath.Base(target), stat.ModTime(), f)
}

func cacheControlForWebFile(rel string) string {
	ext := strings.ToLower(filepath.Ext(rel))
	switch ext {
	case ".html", ".htm", ".js", ".mjs", ".css":
		return "no-cache"
	default:
		return "public, max-age=3600"
	}
}

func hasExplicitFileExt(rel string) bool {
	base := filepath.Base(rel)
	ext := filepath.Ext(base)
	return ext != "" && ext != "."
}

func fileExistsNonDir(p string) bool {
	st, err := os.Stat(p)
	return err == nil && !st.IsDir()
}

func countRegularFiles(root string) int {
	n := 0
	_ = filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() || strings.HasSuffix(p, ".tmp") {
			return nil
		}
		n++
		return nil
	})
	return n
}

func pruneRemovedFiles(root string, keep map[string]bool) {
	var dirs []string
	_ = filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		if d.IsDir() {
			if filepath.Clean(p) != filepath.Clean(root) {
				dirs = append(dirs, p)
			}
			return nil
		}
		if strings.HasSuffix(p, ".tmp") {
			return nil
		}
		if !keep[filepath.Clean(p)] {
			_ = os.Remove(p)
		}
		return nil
	})
	for i := len(dirs) - 1; i >= 0; i-- {
		_ = os.Remove(dirs[i]) // only succeeds if empty
	}
}

func encodeURLPath(rel string) string {
	parts := strings.Split(rel, "/")
	for i, seg := range parts {
		parts[i] = url.PathEscape(seg)
	}
	return strings.Join(parts, "/")
}
