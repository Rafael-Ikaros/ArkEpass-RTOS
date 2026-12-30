package submissions

import (
	"bytes"
	"context"
	"crypto/hmac"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/telemetry"
)

const (
	defaultTurnstileVerifyURL = "https://challenges.cloudflare.com/turnstile/v0/siteverify"
	defaultGitHubAPIBase      = "https://api.github.com"
	defaultGitHubUploadBase   = "https://uploads.github.com"
	publishTimeout            = 6 * time.Minute
)

// Options configures the Server A community submission, moderation, and GitHub archiving service.
type Options struct {
	DataDir                  string
	HubPublicURL             string
	AssetNodePublicURL       string
	AssetNodeInternalURL     string
	InternalSyncToken        string
	Enabled                  bool
	Passcode                 string
	TurnstileSiteKey         string
	TurnstileSecretKey       string
	TurnstileVerifyURL       string
	MaxOperatorMB            int
	MaxThemeMB               int
	RatePerHour              float64
	RateBurst                int
	GitHubRepo               string
	GitHubArchiveToken       string
	GitHubAPIBase            string
	GitHubUploadBase         string
	OperatorsBranch          string
	ThemesBranch             string
	GitHubOperatorArchiveTag string
	OnStoreChanged           func(kind string) error
	HTTPClient               *http.Client
	Now                      func() time.Time
}

type ipBucket struct {
	tokens   float64
	lastSeen time.Time
}

type submissionLimiter struct {
	mu      sync.Mutex
	rateSec float64
	burst   float64
	buckets map[string]*ipBucket
}

func newSubmissionLimiter(ratePerHour float64, burst int) *submissionLimiter {
	if ratePerHour <= 0 {
		ratePerHour = 6
	}
	if burst <= 0 {
		burst = 3
	}
	return &submissionLimiter{
		rateSec: ratePerHour / 3600.0,
		burst:   float64(burst),
		buckets: make(map[string]*ipBucket),
	}
}

func (l *submissionLimiter) Allow(ip string, now time.Time) bool {
	if ip == "" {
		ip = "unknown"
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if len(l.buckets) > 4096 {
		cutoff := now.Add(-2 * time.Hour)
		for k, b := range l.buckets {
			if b.lastSeen.Before(cutoff) {
				delete(l.buckets, k)
			}
		}
	}
	b, ok := l.buckets[ip]
	if !ok {
		b = &ipBucket{tokens: l.burst, lastSeen: now}
		l.buckets[ip] = b
	} else {
		elapsed := now.Sub(b.lastSeen).Seconds()
		if elapsed > 0 {
			b.tokens += elapsed * l.rateSec
			if b.tokens > l.burst {
				b.tokens = l.burst
			}
		}
		b.lastSeen = now
	}
	if b.tokens < 1.0 {
		return false
	}
	b.tokens -= 1.0
	return true
}

// Service handles public submission ingestion, admin moderation, Server B publishing,
// dual-source index rebuilding callbacks, and async GitHub archiving.
type Service struct {
	store     *Store
	opts      Options
	client    *http.Client
	limiter   *submissionLimiter
	nowFn     func() time.Time
	archiveWG sync.WaitGroup
}

func NewService(store *Store, opts Options) *Service {
	if opts.MaxOperatorMB <= 0 {
		opts.MaxOperatorMB = 35
	}
	if opts.MaxThemeMB <= 0 {
		opts.MaxThemeMB = 10
	}
	if opts.RatePerHour <= 0 {
		opts.RatePerHour = 6
	}
	if opts.RateBurst <= 0 {
		opts.RateBurst = 3
	}
	if opts.TurnstileVerifyURL == "" {
		opts.TurnstileVerifyURL = defaultTurnstileVerifyURL
	}
	if opts.GitHubAPIBase == "" {
		opts.GitHubAPIBase = defaultGitHubAPIBase
	}
	if opts.OperatorsBranch == "" {
		opts.OperatorsBranch = "store-operators"
	}
	if opts.ThemesBranch == "" {
		opts.ThemesBranch = "store-themes"
	}
	if opts.GitHubOperatorArchiveTag == "" {
		opts.GitHubOperatorArchiveTag = "operator-packs-community"
	}
	opts.HubPublicURL = strings.TrimRight(strings.TrimSpace(opts.HubPublicURL), "/")
	opts.AssetNodePublicURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodePublicURL), "/")
	opts.AssetNodeInternalURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodeInternalURL), "/")
	opts.InternalSyncToken = strings.TrimSpace(opts.InternalSyncToken)
	opts.Passcode = strings.TrimSpace(opts.Passcode)
	opts.TurnstileSiteKey = strings.TrimSpace(opts.TurnstileSiteKey)
	opts.TurnstileSecretKey = strings.TrimSpace(opts.TurnstileSecretKey)
	opts.GitHubArchiveToken = strings.TrimSpace(opts.GitHubArchiveToken)
	opts.GitHubAPIBase = strings.TrimRight(strings.TrimSpace(opts.GitHubAPIBase), "/")
	opts.GitHubUploadBase = strings.TrimRight(strings.TrimSpace(opts.GitHubUploadBase), "/")
	opts.GitHubRepo = strings.Trim(strings.TrimSpace(opts.GitHubRepo), "/")

	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: publishTimeout}
	}
	nowFn := opts.Now
	if nowFn == nil {
		nowFn = time.Now
	}
	return &Service{
		store:   store,
		opts:    opts,
		client:  c,
		limiter: newSubmissionLimiter(opts.RatePerHour, opts.RateBurst),
		nowFn:   nowFn,
	}
}

// WaitArchives blocks until all background GitHub archive goroutines finish (useful in tests).
func (s *Service) WaitArchives() {
	s.archiveWG.Wait()
}

func (s *Service) pendingDir() string {
	return filepath.Join(s.opts.DataDir, "submissions", "pending")
}

func (s *Service) submissionPreviewsDir() string {
	return filepath.Join(s.opts.DataDir, "submissions", "previews")
}

func (s *Service) storeCommunityPreviewPath(kind, itemID, ext string) string {
	return filepath.Join(s.opts.DataDir, "stores", "previews", kind, "community", itemID, "preview"+ext)
}

func (s *Service) PreviewFilePath(sub *Submission) string {
	if sub == nil || sub.PreviewRel == "" {
		return ""
	}
	ext := filepath.Ext(sub.PreviewRel)
	if sub.Status == StatusApproved && sub.ItemID != "" && ext != "" {
		pubPath := s.storeCommunityPreviewPath(sub.Kind, sub.ItemID, ext)
		if st, err := os.Stat(pubPath); err == nil && !st.IsDir() {
			return pubPath
		}
	}
	p := filepath.Join(s.opts.DataDir, "submissions", filepath.FromSlash(sub.PreviewRel))
	if st, err := os.Stat(p); err == nil && !st.IsDir() {
		return p
	}
	return ""
}

func setPublicCORS(w http.ResponseWriter) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Content-Type, X-Submission-Passcode")
}

func writeJSONError(w http.ResponseWriter, status int, msg string) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": false, "error": msg})
}

func (s *Service) verifyTurnstile(ctx context.Context, token, remoteIP string) error {
	if s.opts.TurnstileSiteKey == "" || s.opts.TurnstileSecretKey == "" {
		return nil
	}
	tok := strings.TrimSpace(token)
	if tok == "" {
		return errors.New("缺少人机校验 Turnstile Token")
	}
	form := url.Values{}
	form.Set("secret", s.opts.TurnstileSecretKey)
	form.Set("response", tok)
	if remoteIP != "" {
		form.Set("remoteip", remoteIP)
	}
	reqCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodPost, s.opts.TurnstileVerifyURL, strings.NewReader(form.Encode()))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	resp, err := s.client.Do(req)
	if err != nil {
		return fmt.Errorf("Turnstile 校验请求失败: %v", err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, 16*1024))
	if err != nil {
		return fmt.Errorf("Turnstile 响应读取失败: %v", err)
	}
	var parsed struct {
		Success    bool     `json:"success"`
		ErrorCodes []string `json:"error-codes"`
	}
	if err := json.Unmarshal(body, &parsed); err != nil {
		return errors.New("Turnstile 响应格式无效")
	}
	if !parsed.Success {
		return fmt.Errorf("Turnstile 人机校验未通过 (%s)", strings.Join(parsed.ErrorCodes, ","))
	}
	return nil
}

func parseTagsInput(raw string) []string {
	var out []string
	seen := make(map[string]bool)
	s := strings.TrimSpace(raw)
	if s == "" {
		return []string{}
	}
	if strings.HasPrefix(s, "[") {
		var arr []string
		if json.Unmarshal([]byte(s), &arr) == nil {
			for _, item := range arr {
				t := strings.TrimSpace(item)
				if t != "" && !seen[t] && len(out) < 12 {
					seen[t] = true
					out = append(out, t)
				}
			}
			return out
		}
	}
	replacer := strings.NewReplacer("，", ",", "、", ",", ";", ",", "；", ",")
	for _, part := range strings.Split(replacer.Replace(s), ",") {
		t := strings.TrimSpace(part)
		if t != "" && !seen[t] && len(out) < 12 {
			seen[t] = true
			out = append(out, t)
		}
	}
	if out == nil {
		return []string{}
	}
	return out
}

func clipRunes(s string, maxRunes int) string {
	s = strings.TrimSpace(s)
	r := []rune(s)
	if len(r) > maxRunes {
		return string(r[:maxRunes])
	}
	return s
}

// HandleSubmissions serves POST /api/v1/submissions (public multipart upload).
func (s *Service) HandleSubmissions(w http.ResponseWriter, r *http.Request) {
	setPublicCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodPost {
		writeJSONError(w, http.StatusMethodNotAllowed, "仅支持 POST 提交投稿")
		return
	}
	if !s.opts.Enabled {
		writeJSONError(w, http.StatusServiceUnavailable, "社区投稿通道当前已关闭")
		return
	}

	clientIP := telemetry.ExtractClientIP(r)
	if !s.limiter.Allow(clientIP, s.nowFn()) {
		writeJSONError(w, http.StatusTooManyRequests, "投稿过于频繁，请稍后再试")
		return
	}

	// Hard body ceiling = max(MaxOperatorMB, MaxThemeMB) + 8 MiB overhead for preview & form fields.
	maxOverallMB := s.opts.MaxOperatorMB
	if s.opts.MaxThemeMB > maxOverallMB {
		maxOverallMB = s.opts.MaxThemeMB
	}
	r.Body = http.MaxBytesReader(w, r.Body, int64(maxOverallMB+8)*1024*1024)

	if err := r.ParseMultipartForm(4 << 20); err != nil {
		var maxErr *http.MaxBytesError
		if errors.As(err, &maxErr) || strings.Contains(strings.ToLower(err.Error()), "request body too large") {
			writeJSONError(w, http.StatusRequestEntityTooLarge, fmt.Sprintf("上传体积超过系统上限 (%d MB)", maxOverallMB))
			return
		}
		writeJSONError(w, http.StatusBadRequest, fmt.Sprintf("表单解析失败: %v", err))
		return
	}
	defer func() {
		if r.MultipartForm != nil {
			_ = r.MultipartForm.RemoveAll()
		}
	}()

	// 1. Passcode check (constant-time comparison).
	if s.opts.Passcode != "" {
		gotPass := strings.TrimSpace(r.FormValue("passcode"))
		if gotPass == "" {
			gotPass = strings.TrimSpace(r.Header.Get("X-Submission-Passcode"))
		}
		if !hmac.Equal([]byte(gotPass), []byte(s.opts.Passcode)) {
			writeJSONError(w, http.StatusForbidden, "投稿口令错误")
			return
		}
	}

	// 2. Turnstile check (when both site & secret keys configured).
	if s.opts.TurnstileSiteKey != "" && s.opts.TurnstileSecretKey != "" {
		tok := strings.TrimSpace(r.FormValue("cf_turnstile_response"))
		if tok == "" {
			tok = strings.TrimSpace(r.FormValue("cf-turnstile-response"))
		}
		if tok == "" {
			tok = strings.TrimSpace(r.FormValue("turnstile_token"))
		}
		if err := s.verifyTurnstile(r.Context(), tok, clientIP); err != nil {
			writeJSONError(w, http.StatusForbidden, err.Error())
			return
		}
	}

	// 3. Validate kind & file size cap.
	kind := strings.TrimSpace(strings.ToLower(r.FormValue("kind")))
	if kind != storeutil.StoreOperators && kind != storeutil.StoreThemes {
		writeJSONError(w, http.StatusBadRequest, "投稿类型无效，仅支持 operators（干员）或 themes（主题）")
		return
	}
	maxMB := s.opts.MaxOperatorMB
	if kind == storeutil.StoreThemes {
		maxMB = s.opts.MaxThemeMB
	}
	maxFileBytes := int64(maxMB) * 1024 * 1024

	filePart, fileHdr, err := r.FormFile("file")
	if err != nil {
		writeJSONError(w, http.StatusBadRequest, "请上传 ZIP 素材压缩包（字段名 file）")
		return
	}
	defer filePart.Close()
	if fileHdr != nil && fileHdr.Size > maxFileBytes {
		writeJSONError(w, http.StatusRequestEntityTooLarge, fmt.Sprintf("压缩包体积超过限制（最大 %d MB）", maxMB))
		return
	}

	subID := generateSubmissionID()
	if err := os.MkdirAll(s.pendingDir(), 0o755); err != nil {
		writeJSONError(w, http.StatusInternalServerError, "无法创建待审存储目录")
		return
	}
	pendingZipPath := filepath.Join(s.pendingDir(), subID+".zip")
	tmpZipPath := pendingZipPath + ".tmp"
	tmpF, err := os.Create(tmpZipPath)
	if err != nil {
		writeJSONError(w, http.StatusInternalServerError, "创建临时文件失败")
		return
	}
	written, copyErr := io.Copy(tmpF, io.LimitReader(filePart, maxFileBytes+1))
	closeErr := tmpF.Close()
	if copyErr != nil || closeErr != nil {
		_ = os.Remove(tmpZipPath)
		writeJSONError(w, http.StatusBadRequest, "读取上传压缩包失败")
		return
	}
	if written == 0 {
		_ = os.Remove(tmpZipPath)
		writeJSONError(w, http.StatusBadRequest, "上传压缩包不能为空")
		return
	}
	if written > maxFileBytes {
		_ = os.Remove(tmpZipPath)
		writeJSONError(w, http.StatusRequestEntityTooLarge, fmt.Sprintf("压缩包体积超过限制（最大 %d MB）", maxMB))
		return
	}

	// 4. Inspect uploaded ZIP strictly according to kind.
	var (
		itemID           string
		name             = clipRunes(r.FormValue("name"), 80)
		codeName         = clipRunes(r.FormValue("code_name"), 64)
		faction          = clipRunes(r.FormValue("faction"), 64)
		author           = clipRunes(r.FormValue("author"), 64)
		contact          = clipRunes(r.FormValue("contact"), 128)
		desc             = clipRunes(r.FormValue("desc"), 500)
		version          = clipRunes(r.FormValue("version"), 32)
		resolution       = clipRunes(r.FormValue("resolution"), 32)
		accent           = strings.TrimSpace(r.FormValue("accent"))
		isDark           = true
		launchDurationMS = 9600
		fileCount        int
		uncompressedSize int64
		codecs           = []string{}
		needsTranscode   bool
		zipPreviewBytes  []byte
		zipPreviewExt    string
	)
	if desc == "" {
		desc = clipRunes(r.FormValue("description"), 500)
	}
	if version == "" {
		version = "1.0.0"
	}
	if rawDark := strings.TrimSpace(strings.ToLower(r.FormValue("is_dark"))); rawDark != "" {
		isDark = rawDark == "1" || rawDark == "true" || rawDark == "yes"
	}
	if rawDur := strings.TrimSpace(r.FormValue("launch_duration_ms")); rawDur != "" {
		if n, err := strconv.Atoi(rawDur); err == nil && n > 0 && n <= 60000 {
			launchDurationMS = n
		}
	}

	if kind == storeutil.StoreOperators {
		insp, ierr := InspectOperatorZip(tmpZipPath)
		if ierr != nil {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusBadRequest, ierr.Error())
			return
		}
		var idErr error
		itemID, idErr = ResolveOperatorItemID(r.FormValue("item_id"), insp.DefaultUUID)
		if idErr != nil {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusBadRequest, idErr.Error())
			return
		}
		if name == "" {
			name = clipRunes(insp.DefaultName, 80)
		}
		if name == "" {
			name = itemID
		}
		if codeName == "" {
			codeName = clipRunes(insp.DefaultCodeName, 64)
		}
		if resolution == "" {
			resolution = clipRunes(insp.DefaultResolution, 32)
		}
		fileCount = insp.FileCount
		uncompressedSize = insp.UncompressedSize
		codecs = insp.Codecs
		needsTranscode = insp.NeedsTranscode
		zipPreviewBytes = insp.PreviewBytes
		zipPreviewExt = insp.PreviewExt
	} else {
		insp, ierr := InspectThemeZip(tmpZipPath)
		if ierr != nil {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusBadRequest, ierr.Error())
			return
		}
		var idErr error
		itemID, idErr = ResolveThemeItemID(r.FormValue("item_id"))
		if idErr != nil {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusBadRequest, idErr.Error())
			return
		}
		if name == "" {
			name = clipRunes(insp.DefaultName, 80)
		}
		if name == "" {
			name = itemID
		}
		if accent == "" || !reHexColor.MatchString(accent) {
			if insp.DefaultAccent != "" {
				accent = insp.DefaultAccent
			} else {
				accent = "#23ADE5"
			}
		}
		if strings.TrimSpace(r.FormValue("is_dark")) == "" && insp.DefaultIsDark != nil {
			isDark = *insp.DefaultIsDark
		}
		if strings.TrimSpace(r.FormValue("launch_duration_ms")) == "" && insp.DefaultLaunchMS > 0 {
			launchDurationMS = insp.DefaultLaunchMS
		}
		fileCount = insp.FileCount
		uncompressedSize = insp.UncompressedSize
		zipPreviewBytes = insp.PreviewBytes
		zipPreviewExt = insp.PreviewExt
	}

	// 5. Optional uploaded preview image (falls back to preview extracted from ZIP).
	var previewBytes []byte
	var previewExt string
	if pPart, _, perr := r.FormFile("preview"); perr == nil {
		defer pPart.Close()
		rawPrev, rerr := io.ReadAll(io.LimitReader(pPart, MaxPreviewImageBytes+1))
		if rerr != nil {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusBadRequest, "读取预览图失败")
			return
		}
		if len(rawPrev) > MaxPreviewImageBytes {
			_ = os.Remove(tmpZipPath)
			writeJSONError(w, http.StatusRequestEntityTooLarge, "预览图体积超过 5 MB 限制")
			return
		}
		if len(rawPrev) > 0 {
			ext, ok := DetectImageExt(rawPrev)
			if !ok {
				_ = os.Remove(tmpZipPath)
				writeJSONError(w, http.StatusBadRequest, "预览图仅支持 PNG / JPG / WebP 格式")
				return
			}
			previewBytes = rawPrev
			previewExt = ext
		}
	}
	if len(previewBytes) == 0 && len(zipPreviewBytes) > 0 {
		previewBytes = zipPreviewBytes
		previewExt = zipPreviewExt
	}

	zipSize, zipSHA, err := storeutil.SHA256File(tmpZipPath)
	if err != nil {
		_ = os.Remove(tmpZipPath)
		writeJSONError(w, http.StatusInternalServerError, "计算压缩包校验值失败")
		return
	}
	if err := os.Rename(tmpZipPath, pendingZipPath); err != nil {
		_ = os.Remove(tmpZipPath)
		writeJSONError(w, http.StatusInternalServerError, "保存待审压缩包失败")
		return
	}

	previewRel := ""
	if len(previewBytes) > 0 && previewExt != "" {
		previewRel = "previews/" + subID + previewExt
		prevDst := filepath.Join(s.submissionPreviewsDir(), subID+previewExt)
		if err := storeutil.AtomicWriteFile(prevDst, previewBytes, 0o644); err != nil {
			previewRel = ""
		}
	}

	sub := &Submission{
		ID:                subID,
		Kind:              kind,
		ItemID:            itemID,
		Name:              name,
		CodeName:          codeName,
		Faction:           faction,
		Author:            author,
		Contact:           contact,
		Desc:              desc,
		Tags:              parseTagsInput(r.FormValue("tags")),
		Version:           version,
		Resolution:        resolution,
		Accent:            accent,
		IsDark:            isDark,
		LaunchDurationMS:  launchDurationMS,
		Status:            StatusPending,
		FileSize:          zipSize,
		UncompressedSize:  uncompressedSize,
		FileCount:         fileCount,
		SHA256:            strings.ToLower(zipSHA),
		Codecs:            codecs,
		NeedsTranscode:    needsTranscode,
		PreviewRel:        previewRel,
		PendingZipPath:    pendingZipPath,
		GitHubArchiveStat: ArchiveNone,
		SubmitterIP:       clipRunes(clientIP, 64),
		CreatedAt:         s.nowFn().UTC().Format(time.RFC3339),
	}
	if err := s.store.Create(r.Context(), sub); err != nil {
		_ = os.Remove(pendingZipPath)
		writeJSONError(w, http.StatusInternalServerError, fmt.Sprintf("保存投稿记录失败: %v", err))
		return
	}

	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusCreated)
	_ = json.NewEncoder(w).Encode(map[string]any{
		"ok":              true,
		"id":              sub.ID,
		"kind":            sub.Kind,
		"item_id":         sub.ItemID,
		"name":            sub.Name,
		"author":          sub.Author,
		"status":          sub.Status,
		"file_size":       sub.FileSize,
		"sha256":          sub.SHA256,
		"codecs":          sub.Codecs,
		"needs_transcode": sub.NeedsTranscode,
		"created_at":      sub.CreatedAt,
	})
}

// HandleSubmissionByID serves GET /api/v1/submissions/{id} with sanitized public progress JSON.
func (s *Service) HandleSubmissionByID(w http.ResponseWriter, r *http.Request) {
	setPublicCORS(w)
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodGet {
		writeJSONError(w, http.StatusMethodNotAllowed, "仅支持 GET 查询投稿状态")
		return
	}
	id := strings.TrimSpace(strings.TrimPrefix(r.URL.Path, "/api/v1/submissions/"))
	if id == "" || strings.Contains(id, "/") {
		http.NotFound(w, r)
		return
	}
	sub, err := s.store.Get(r.Context(), id)
	if errors.Is(err, ErrNotFound) {
		writeJSONError(w, http.StatusNotFound, "未找到该投稿记录")
		return
	}
	if err != nil {
		writeJSONError(w, http.StatusInternalServerError, "查询投稿状态失败")
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(sub.Public())
}

// List returns submissions for the admin panel.
func (s *Service) List(ctx context.Context, statusFilter, kindFilter string, limit int) ([]Submission, error) {
	return s.store.List(ctx, statusFilter, kindFilter, limit)
}

// Get returns a full submission record for admin inspection.
func (s *Service) Get(ctx context.Context, id string) (*Submission, error) {
	return s.store.Get(ctx, id)
}

type assetPublishResponse struct {
	OK             bool     `json:"ok"`
	Store          string   `json:"store"`
	RelPath        string   `json:"rel_path"`
	ServedSize     int64    `json:"served_size"`
	ServedSHA256   string   `json:"served_sha256"`
	Transcoded     bool     `json:"transcoded"`
	Codecs         []string `json:"codecs"`
	TranscodeError string   `json:"transcode_error"`
}

func (s *Service) publishToAssetNode(ctx context.Context, storeKind, relPath, zipPath string) (*assetPublishResponse, error) {
	if s.opts.AssetNodeInternalURL == "" {
		return nil, errors.New("未配置 ASSET_NODE_INTERNAL_URL，无法发布至 B 机")
	}
	f, err := os.Open(zipPath)
	if err != nil {
		return nil, fmt.Errorf("打开待审压缩包失败: %w", err)
	}
	defer f.Close()
	stat, err := f.Stat()
	if err != nil {
		return nil, err
	}

	endpoint := fmt.Sprintf("%s/internal/community/publish?store=%s&rel_path=%s",
		s.opts.AssetNodeInternalURL,
		url.QueryEscape(storeKind),
		url.QueryEscape(relPath),
	)
	reqCtx, cancel := context.WithTimeout(ctx, publishTimeout)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodPost, endpoint, f)
	if err != nil {
		return nil, err
	}
	req.ContentLength = stat.Size()
	req.Header.Set("Content-Type", "application/zip")
	if s.opts.InternalSyncToken != "" {
		req.Header.Set("Authorization", "Bearer "+s.opts.InternalSyncToken)
	}

	resp, err := s.client.Do(req)
	if err != nil {
		return nil, fmt.Errorf("推送至 B 机失败: %w", err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, 256*1024))
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("B 机返回 HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	var parsed assetPublishResponse
	if err := json.Unmarshal(body, &parsed); err != nil {
		return nil, fmt.Errorf("解析 B 机发布响应失败: %w", err)
	}
	if !parsed.OK || parsed.ServedSHA256 == "" || parsed.ServedSize <= 0 {
		return nil, fmt.Errorf("B 机发布响应无效: %s", strings.TrimSpace(string(body)))
	}
	return &parsed, nil
}

func (s *Service) deleteFromAssetNode(ctx context.Context, storeKind, relPath string) error {
	if s.opts.AssetNodeInternalURL == "" || relPath == "" {
		return nil
	}
	endpoint := fmt.Sprintf("%s/internal/community/asset?store=%s&rel_path=%s",
		s.opts.AssetNodeInternalURL,
		url.QueryEscape(storeKind),
		url.QueryEscape(relPath),
	)
	reqCtx, cancel := context.WithTimeout(ctx, 15*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodDelete, endpoint, nil)
	if err != nil {
		return err
	}
	if s.opts.InternalSyncToken != "" {
		req.Header.Set("Authorization", "Bearer "+s.opts.InternalSyncToken)
	}
	resp, err := s.client.Do(req)
	if err != nil {
		return fmt.Errorf("通知 B 机删除失败: %w", err)
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 16*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return fmt.Errorf("B 机删除返回 HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	return nil
}

// Approve pushes the pending ZIP to Server B (transcoding if needed), copies the preview into
// Server A's public previews directory, updates SQLite, immediately rebuilds the dual-source
// store index, and queues async GitHub archiving if configured.
func (s *Service) Approve(ctx context.Context, id, reviewNote string) (*Submission, error) {
	sub, err := s.store.Get(ctx, id)
	if err != nil {
		return nil, err
	}
	if sub.Status != StatusPending {
		return nil, fmt.Errorf("投稿当前状态为 %s，仅待审核状态允许通过", sub.Status)
	}
	if sub.PendingZipPath == "" {
		return nil, errors.New("待审压缩包路径缺失")
	}

	relPath := fmt.Sprintf("community/%s/pack.zip", sub.ItemID)
	pubResp, err := s.publishToAssetNode(ctx, sub.Kind, relPath, sub.PendingZipPath)
	if err != nil {
		return nil, err
	}

	// Copy preview image into Server A public store-previews directory if present.
	if sub.PreviewRel != "" {
		srcPrev := filepath.Join(s.opts.DataDir, "submissions", filepath.FromSlash(sub.PreviewRel))
		if data, rerr := os.ReadFile(srcPrev); rerr == nil && len(data) > 0 {
			ext := filepath.Ext(sub.PreviewRel)
			dstPrev := s.storeCommunityPreviewPath(sub.Kind, sub.ItemID, ext)
			_ = storeutil.AtomicWriteFile(dstPrev, data, 0o644)
		}
	}

	publishedURL := fmt.Sprintf("%s/files/%s/%s", s.opts.AssetNodePublicURL, sub.Kind, relPath)
	archiveStatus := ArchiveNone
	if s.opts.GitHubArchiveToken != "" && s.opts.GitHubRepo != "" {
		archiveStatus = ArchiveQueued
	}
	codecs := pubResp.Codecs
	if len(codecs) == 0 {
		codecs = sub.Codecs
	}
	reviewedAt := s.nowFn().UTC().Format(time.RFC3339)

	if err := s.store.MarkApproved(
		ctx,
		sub.ID,
		clipRunes(reviewNote, 300),
		reviewedAt,
		relPath,
		publishedURL,
		pubResp.ServedSize,
		strings.ToLower(strings.TrimSpace(pubResp.ServedSHA256)),
		pubResp.Transcoded,
		codecs,
		archiveStatus,
	); err != nil {
		return nil, err
	}

	// Clean up pending ZIP once safely published on Server B.
	_ = os.Remove(sub.PendingZipPath)

	// Immediately merge into /api/v1/store/{kind}/index.json.
	if s.opts.OnStoreChanged != nil {
		_ = s.opts.OnStoreChanged(sub.Kind)
	}

	// Trigger non-blocking async GitHub archive if configured.
	if archiveStatus == ArchiveQueued {
		s.startAsyncArchive(sub.ID)
	}

	return s.store.Get(ctx, sub.ID)
}

// Reject marks a pending submission rejected and deletes its pending ZIP.
func (s *Service) Reject(ctx context.Context, id, reviewNote string) (*Submission, error) {
	sub, err := s.store.Get(ctx, id)
	if err != nil {
		return nil, err
	}
	if sub.Status != StatusPending {
		return nil, fmt.Errorf("投稿当前状态为 %s，仅待审核状态允许驳回", sub.Status)
	}
	reviewedAt := s.nowFn().UTC().Format(time.RFC3339)
	if err := s.store.MarkRejected(ctx, sub.ID, clipRunes(reviewNote, 300), reviewedAt); err != nil {
		return nil, err
	}
	if sub.PendingZipPath != "" {
		_ = os.Remove(sub.PendingZipPath)
	}
	return s.store.Get(ctx, sub.ID)
}

// DeleteApproved removes a submission (if approved, unpublishes from Server B and rebuilds store index).
func (s *Service) DeleteApproved(ctx context.Context, id string) error {
	sub, err := s.store.Get(ctx, id)
	if err != nil {
		return err
	}
	if sub.Status == StatusApproved && sub.PublishedRel != "" {
		if err := s.deleteFromAssetNode(ctx, sub.Kind, sub.PublishedRel); err != nil {
			return err
		}
	}
	if sub.PendingZipPath != "" {
		_ = os.Remove(sub.PendingZipPath)
	}
	if sub.PreviewRel != "" {
		_ = os.Remove(filepath.Join(s.opts.DataDir, "submissions", filepath.FromSlash(sub.PreviewRel)))
		if ext := filepath.Ext(sub.PreviewRel); ext != "" && sub.ItemID != "" {
			pubPrev := s.storeCommunityPreviewPath(sub.Kind, sub.ItemID, ext)
			_ = os.Remove(pubPrev)
			_ = os.Remove(filepath.Dir(pubPrev))
		}
	}
	if err := s.store.Delete(ctx, sub.ID); err != nil {
		return err
	}
	if sub.Status == StatusApproved && s.opts.OnStoreChanged != nil {
		_ = s.opts.OnStoreChanged(sub.Kind)
	}
	return nil
}

// RetryArchive re-queues async GitHub archiving for an approved submission.
func (s *Service) RetryArchive(ctx context.Context, id string) (*Submission, error) {
	sub, err := s.store.Get(ctx, id)
	if err != nil {
		return nil, err
	}
	if sub.Status != StatusApproved {
		return nil, errors.New("仅已审核通过的投稿支持归档至 GitHub")
	}
	if s.opts.GitHubArchiveToken == "" || s.opts.GitHubRepo == "" {
		return nil, errors.New("未配置 GITHUB_ARCHIVE_TOKEN / GITHUB_TOKEN，无法归档至 GitHub")
	}
	if err := s.store.UpdateArchiveStatus(ctx, sub.ID, ArchiveQueued, sub.GitHubArchiveURL, ""); err != nil {
		return nil, err
	}
	s.startAsyncArchive(sub.ID)
	return s.store.Get(ctx, sub.ID)
}

// CommunityEntriesForStore implements storesync.CommunityProvider by returning all approved
// community submissions formatted as store index entries compatible with all clients.
func (s *Service) CommunityEntriesForStore(kind string) ([]map[string]any, error) {
	if kind != storeutil.StoreOperators && kind != storeutil.StoreThemes {
		return nil, nil
	}
	subs, err := s.store.ListApproved(context.Background(), kind)
	if err != nil {
		return nil, err
	}
	items := make([]map[string]any, 0, len(subs))
	for _, sub := range subs {
		previewRel := ""
		previewURL := ""
		if sub.PreviewRel != "" {
			if ext := filepath.Ext(sub.PreviewRel); ext != "" {
				previewRel = fmt.Sprintf("community/%s/preview%s", sub.ItemID, ext)
				if s.opts.HubPublicURL != "" {
					previewURL = fmt.Sprintf("%s/files/store-previews/%s/%s", s.opts.HubPublicURL, kind, previewRel)
				}
			}
		}

		dlURL := sub.PublishedURL
		if dlURL == "" && s.opts.AssetNodePublicURL != "" && sub.PublishedRel != "" {
			dlURL = fmt.Sprintf("%s/files/%s/%s", s.opts.AssetNodePublicURL, kind, sub.PublishedRel)
		}

		if kind == storeutil.StoreOperators {
			entry := map[string]any{
				"id":                sub.ItemID,
				"name":              sub.Name,
				"code_name":         sub.CodeName,
				"faction":           sub.Faction,
				"author":            sub.Author,
				"desc":              sub.Desc,
				"version":           sub.Version,
				"resolution":        sub.Resolution,
				"storage_hint":      "",
				"tags":              sub.Tags,
				"size":              sub.PublishedSize,
				"uncompressed_size": sub.UncompressedSize,
				"file_count":        sub.FileCount,
				"sha256":            sub.PublishedSHA256,
				"preview_path":      previewRel,
				"preview_url":       previewURL,
				"pack_path":         dlURL,
				"download_url":      dlURL,
				"community":         true,
			}
			if sub.TranscodedH264 {
				entry["transcoded_h264"] = true
			}
			items = append(items, entry)
		} else {
			entry := map[string]any{
				"id":                 sub.ItemID,
				"name":               sub.Name,
				"author":             sub.Author,
				"version":            sub.Version,
				"description":        sub.Desc,
				"is_dark":            sub.IsDark,
				"accent":             sub.Accent,
				"easter_egg_name":    "",
				"launch_duration_ms": sub.LaunchDurationMS,
				"tags":               sub.Tags,
				"preview_path":       previewRel,
				"preview_url":        previewURL,
				"pack_path":          dlURL,
				"pack_size":          sub.PublishedSize,
				"pack_sha256":        sub.PublishedSHA256,
				"uncompressed_size":  sub.UncompressedSize,
				"file_count":         sub.FileCount,
				"download_url":       dlURL,
				"community":          true,
			}
			items = append(items, entry)
		}
	}
	return items, nil
}

// FetchPublishedZipBytes fetches the currently served ZIP bytes from Server B (transcoded if applicable).
func (s *Service) FetchPublishedZipBytes(ctx context.Context, sub *Submission) ([]byte, error) {
	if sub == nil || sub.PublishedRel == "" {
		return nil, errors.New("missing published_rel")
	}
	var urls []string
	if s.opts.AssetNodeInternalURL != "" {
		urls = append(urls, fmt.Sprintf("%s/files/%s/%s", s.opts.AssetNodeInternalURL, sub.Kind, sub.PublishedRel))
	}
	if sub.PublishedURL != "" && (len(urls) == 0 || sub.PublishedURL != urls[0]) {
		urls = append(urls, sub.PublishedURL)
	}
	var lastErr error
	for _, u := range urls {
		reqCtx, cancel := context.WithTimeout(ctx, 2*time.Minute)
		req, err := http.NewRequestWithContext(reqCtx, http.MethodGet, u, nil)
		if err != nil {
			cancel()
			lastErr = err
			continue
		}
		resp, err := s.client.Do(req)
		if err != nil {
			cancel()
			lastErr = err
			continue
		}
		data, rerr := io.ReadAll(io.LimitReader(resp.Body, 128*1024*1024))
		_ = resp.Body.Close()
		cancel()
		if rerr != nil {
			lastErr = rerr
			continue
		}
		if resp.StatusCode != http.StatusOK {
			lastErr = fmt.Errorf("fetch %s: HTTP %d", u, resp.StatusCode)
			continue
		}
		return data, nil
	}
	if lastErr != nil {
		return nil, lastErr
	}
	return nil, errors.New("no asset node URL available")
}

// StreamDownload writes the submission's ZIP package (pending on disk, or published from Server B) to w.
func (s *Service) StreamDownload(ctx context.Context, w http.ResponseWriter, r *http.Request, sub *Submission) error {
	fname := fmt.Sprintf("%s-%s.zip", sub.Kind, sub.ItemID)
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s"`, fname))
	w.Header().Set("Content-Type", "application/zip")

	if sub.PendingZipPath != "" {
		if f, err := os.Open(sub.PendingZipPath); err == nil {
			defer f.Close()
			if st, serr := f.Stat(); serr == nil && !st.IsDir() {
				http.ServeContent(w, r, fname, st.ModTime(), f)
				return nil
			}
		}
	}
	if sub.Status == StatusApproved && sub.PublishedRel != "" {
		data, err := s.FetchPublishedZipBytes(ctx, sub)
		if err != nil {
			return err
		}
		w.Header().Set("Content-Length", strconv.Itoa(len(data)))
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(data)
		return nil
	}
	return ErrNotFound
}

// Helper for tests/admin to verify JSON response encoding without unused bytes import.
var _ = bytes.NewReader
