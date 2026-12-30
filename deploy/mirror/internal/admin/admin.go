package admin

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/fwsync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storesync"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/submissions"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/telemetry"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/webhook"
	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/websync"
)

const sessionCookieName = "arkepass_admin_session"

// Options configures the authenticated after-sales admin API and HTML dashboard.
type Options struct {
	AdminToken           string
	InternalSyncToken    string
	AssetNodeInternalURL string
	Store                *telemetry.Store
	FWSync               *fwsync.Syncer
	StoreSync            *storesync.Syncer
	WebSync              *websync.Syncer
	Submissions          *submissions.Service
	Coordinator          *webhook.Coordinator
	HTTPClient           *http.Client
}

// Server serves /admin and /api/admin/*.
type Server struct {
	opts   Options
	client *http.Client
}

func New(opts Options) *Server {
	opts.AdminToken = strings.TrimSpace(opts.AdminToken)
	opts.AssetNodeInternalURL = strings.TrimRight(strings.TrimSpace(opts.AssetNodeInternalURL), "/")
	c := opts.HTTPClient
	if c == nil {
		c = &http.Client{Timeout: 4 * time.Second}
	}
	return &Server{opts: opts, client: c}
}

// Register mounts admin routes onto mux.
func (s *Server) Register(mux *http.ServeMux) {
	mux.HandleFunc("/admin", s.handleAdminPage)
	mux.HandleFunc("/admin/", s.handleAdminPage)
	mux.HandleFunc("/api/admin/login", s.handleLogin)
	mux.HandleFunc("/api/admin/logout", s.handleLogout)
	mux.HandleFunc("/api/admin/devices", s.requireAuth(s.handleDevicesList))
	mux.HandleFunc("/api/admin/devices/", s.requireAuth(s.handleDeviceBySerial))
	mux.HandleFunc("/api/admin/submissions", s.requireAuth(s.handleSubmissionsList))
	mux.HandleFunc("/api/admin/submissions/", s.requireAuth(s.handleSubmissionAction))
	mux.HandleFunc("/api/admin/sync/status", s.requireAuth(s.handleSyncStatus))
	mux.HandleFunc("/api/admin/sync/trigger", s.requireAuth(s.handleSyncTrigger))
}

func (s *Server) sessionDigest() string {
	mac := hmac.New(sha256.New, []byte(s.opts.AdminToken))
	mac.Write([]byte("arkepass-admin-session-v1"))
	return hex.EncodeToString(mac.Sum(nil))
}

func (s *Server) isAuthorized(r *http.Request) bool {
	if s.opts.AdminToken == "" {
		return false
	}
	auth := strings.TrimSpace(r.Header.Get("Authorization"))
	if strings.HasPrefix(auth, "Bearer ") || strings.HasPrefix(auth, "bearer ") {
		tok := strings.TrimSpace(auth[len("Bearer "):])
		if hmac.Equal([]byte(tok), []byte(s.opts.AdminToken)) {
			return true
		}
	}
	if ck, err := r.Cookie(sessionCookieName); err == nil && ck.Value != "" {
		if hmac.Equal([]byte(ck.Value), []byte(s.sessionDigest())) {
			return true
		}
	}
	return false
}

func (s *Server) requireAuth(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !s.isAuthorized(r) {
			w.Header().Set("Content-Type", "application/json; charset=utf-8")
			w.WriteHeader(http.StatusUnauthorized)
			_ = json.NewEncoder(w).Encode(map[string]any{"error": "unauthorized"})
			return
		}
		next(w, r)
	}
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if s.opts.AdminToken == "" {
		http.Error(w, "admin token not configured", http.StatusServiceUnavailable)
		return
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, 4096))
	if err != nil {
		http.Error(w, "bad request", http.StatusBadRequest)
		return
	}
	var req struct {
		Token string `json:"token"`
	}
	if err := json.Unmarshal(body, &req); err != nil {
		http.Error(w, "invalid json", http.StatusBadRequest)
		return
	}
	if !hmac.Equal([]byte(strings.TrimSpace(req.Token)), []byte(s.opts.AdminToken)) {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.WriteHeader(http.StatusUnauthorized)
		_ = json.NewEncoder(w).Encode(map[string]any{"error": "invalid token"})
		return
	}
	secure := r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https")
	http.SetCookie(w, &http.Cookie{
		Name:     sessionCookieName,
		Value:    s.sessionDigest(),
		Path:     "/",
		HttpOnly: true,
		Secure:   secure,
		SameSite: http.SameSiteStrictMode,
		MaxAge:   7 * 24 * 3600,
	})
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": true})
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	http.SetCookie(w, &http.Cookie{
		Name:     sessionCookieName,
		Value:    "",
		Path:     "/",
		HttpOnly: true,
		SameSite: http.SameSiteStrictMode,
		MaxAge:   -1,
	})
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(w).Encode(map[string]any{"ok": true})
}

func (s *Server) handleDevicesList(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	q := r.URL.Query().Get("q")
	limit := 100
	if rawLimit := strings.TrimSpace(r.URL.Query().Get("limit")); rawLimit != "" {
		if n, err := strconv.Atoi(rawLimit); err == nil && n > 0 {
			limit = n
		}
	}
	devices, total, err := s.opts.Store.ListDevices(r.Context(), q, limit)
	if err != nil {
		http.Error(w, "failed to list devices", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"total":   total,
		"devices": devices,
	})
}

func (s *Server) handleDeviceBySerial(w http.ResponseWriter, r *http.Request) {
	serial := strings.TrimSpace(strings.TrimPrefix(r.URL.Path, "/api/admin/devices/"))
	if serial == "" || strings.Contains(serial, "/") {
		http.NotFound(w, r)
		return
	}

	switch r.Method {
	case http.MethodGet:
		dev, history, err := s.opts.Store.GetDevice(r.Context(), serial)
		if errors.Is(err, telemetry.ErrNotFound) {
			http.Error(w, "device not found", http.StatusNotFound)
			return
		}
		if err != nil {
			http.Error(w, "failed to query device", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{
			"device":  dev,
			"history": history,
		})

	case http.MethodPatch:
		body, err := io.ReadAll(io.LimitReader(r.Body, 16*1024))
		if err != nil {
			http.Error(w, "bad request", http.StatusBadRequest)
			return
		}
		var req struct {
			Notes string `json:"notes"`
		}
		if err := json.Unmarshal(body, &req); err != nil {
			http.Error(w, "invalid json", http.StatusBadRequest)
			return
		}
		dev, err := s.opts.Store.UpdateNotes(r.Context(), serial, req.Notes)
		if errors.Is(err, telemetry.ErrNotFound) {
			http.Error(w, "device not found", http.StatusNotFound)
			return
		}
		if err != nil {
			http.Error(w, "failed to update notes", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{
			"device": dev,
		})

	default:
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
	}
}

func (s *Server) handleSyncStatus(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	resp := map[string]any{}
	if s.opts.Coordinator != nil {
		resp["coordinator"] = s.opts.Coordinator.Status()
	}
	if s.opts.FWSync != nil {
		resp["firmware"] = s.opts.FWSync.Status()
	}
	if s.opts.StoreSync != nil {
		resp["stores"] = s.opts.StoreSync.Status()
	}
	if s.opts.WebSync != nil {
		resp["web"] = s.opts.WebSync.Status()
	}
	if s.opts.AssetNodeInternalURL != "" {
		assetStatus, assetErr := s.fetchAssetNodeStatus(r.Context())
		if assetErr != nil {
			resp["asset_node_error"] = assetErr.Error()
		} else {
			resp["asset_node"] = assetStatus
		}
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(resp)
}

func (s *Server) fetchAssetNodeStatus(ctx context.Context) (map[string]any, error) {
	reqCtx, cancel := context.WithTimeout(ctx, 3*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodGet, s.opts.AssetNodeInternalURL+"/internal/status", nil)
	if err != nil {
		return nil, err
	}
	if s.opts.InternalSyncToken != "" {
		req.Header.Set("Authorization", "Bearer "+s.opts.InternalSyncToken)
	}
	resp, err := s.client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, errors.New("asset node status HTTP " + strconv.Itoa(resp.StatusCode))
	}
	var out map[string]any
	if err := json.NewDecoder(io.LimitReader(resp.Body, 256*1024)).Decode(&out); err != nil {
		return nil, err
	}
	return out, nil
}

func (s *Server) handleSyncTrigger(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if s.opts.Coordinator != nil {
		s.opts.Coordinator.TriggerNow("admin_manual")
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(http.StatusAccepted)
	_ = json.NewEncoder(w).Encode(map[string]any{"accepted": true})
}

func (s *Server) handleSubmissionsList(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if s.opts.Submissions == nil {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{"total": 0, "submissions": []any{}})
		return
	}
	statusFilter := r.URL.Query().Get("status")
	kindFilter := r.URL.Query().Get("kind")
	limit := 200
	if raw := strings.TrimSpace(r.URL.Query().Get("limit")); raw != "" {
		if n, err := strconv.Atoi(raw); err == nil && n > 0 {
			limit = n
		}
	}
	list, err := s.opts.Submissions.List(r.Context(), statusFilter, kindFilter, limit)
	if err != nil {
		http.Error(w, "failed to list submissions", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"total":       len(list),
		"submissions": list,
	})
}

func parseReviewNoteBody(r *http.Request) string {
	body, err := io.ReadAll(io.LimitReader(r.Body, 16*1024))
	if err != nil || len(body) == 0 {
		return ""
	}
	var req struct {
		Note       string `json:"note"`
		ReviewNote string `json:"review_note"`
	}
	if err := json.Unmarshal(body, &req); err != nil {
		return ""
	}
	if strings.TrimSpace(req.ReviewNote) != "" {
		return strings.TrimSpace(req.ReviewNote)
	}
	return strings.TrimSpace(req.Note)
}

func (s *Server) handleSubmissionAction(w http.ResponseWriter, r *http.Request) {
	if s.opts.Submissions == nil {
		http.Error(w, "submissions service not configured", http.StatusServiceUnavailable)
		return
	}
	rest := strings.TrimPrefix(r.URL.Path, "/api/admin/submissions/")
	parts := strings.Split(strings.Trim(rest, "/"), "/")
	if len(parts) == 0 || parts[0] == "" {
		http.NotFound(w, r)
		return
	}
	id := parts[0]
	action := ""
	if len(parts) == 2 {
		action = parts[1]
	} else if len(parts) > 2 {
		http.NotFound(w, r)
		return
	}

	switch {
	case action == "" && r.Method == http.MethodDelete:
		if err := s.opts.Submissions.DeleteApproved(r.Context(), id); err != nil {
			if errors.Is(err, submissions.ErrNotFound) {
				http.Error(w, "submission not found", http.StatusNotFound)
				return
			}
			http.Error(w, err.Error(), http.StatusBadGateway)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "deleted": true})

	case action == "preview" && r.Method == http.MethodGet:
		sub, err := s.opts.Submissions.Get(r.Context(), id)
		if errors.Is(err, submissions.ErrNotFound) {
			http.NotFound(w, r)
			return
		}
		if err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
		prevPath := s.opts.Submissions.PreviewFilePath(sub)
		if prevPath == "" {
			http.NotFound(w, r)
			return
		}
		f, err := os.Open(prevPath)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		defer f.Close()
		st, err := f.Stat()
		if err != nil || st.IsDir() {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		http.ServeContent(w, r, filepath.Base(prevPath), st.ModTime(), f)

	case action == "download" && r.Method == http.MethodGet:
		sub, err := s.opts.Submissions.Get(r.Context(), id)
		if errors.Is(err, submissions.ErrNotFound) {
			http.NotFound(w, r)
			return
		}
		if err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
		if err := s.opts.Submissions.StreamDownload(r.Context(), w, r, sub); err != nil {
			if errors.Is(err, submissions.ErrNotFound) {
				http.NotFound(w, r)
				return
			}
			http.Error(w, err.Error(), http.StatusBadGateway)
		}

	case action == "approve" && r.Method == http.MethodPost:
		note := parseReviewNoteBody(r)
		sub, err := s.opts.Submissions.Approve(r.Context(), id, note)
		if errors.Is(err, submissions.ErrNotFound) {
			http.Error(w, "submission not found", http.StatusNotFound)
			return
		}
		if err != nil {
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "submission": sub})

	case action == "reject" && r.Method == http.MethodPost:
		note := parseReviewNoteBody(r)
		sub, err := s.opts.Submissions.Reject(r.Context(), id, note)
		if errors.Is(err, submissions.ErrNotFound) {
			http.Error(w, "submission not found", http.StatusNotFound)
			return
		}
		if err != nil {
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "submission": sub})

	case action == "archive" && r.Method == http.MethodPost:
		sub, err := s.opts.Submissions.RetryArchive(r.Context(), id)
		if errors.Is(err, submissions.ErrNotFound) {
			http.Error(w, "submission not found", http.StatusNotFound)
			return
		}
		if err != nil {
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.WriteHeader(http.StatusAccepted)
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "submission": sub})

	default:
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
	}
}

func (s *Server) handleAdminPage(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	if r.Method == http.MethodHead {
		w.WriteHeader(http.StatusOK)
		return
	}
	_, _ = w.Write([]byte(adminHTML))
}

const adminHTML = `<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>ArkEPass Mirror & EPM 售后后台</title>
<style>
  :root {
    /* PRTS Dark Palette (DESIGN.md) */
    --bg: #0a0d13;
    --surface: #111822;
    --surface-sub: #16202e;
    --surface-hover: #1c283a;
    --border: #223247;
    --border-strong: #324a68;
    --text: #e8eef6;
    --muted: #8ea5bc;
    --dim: #5e748b;
    --accent: #23ade5;
    --accent-hover: #3bc0f5;
    --accent-soft: #102a3b;
    --on-accent: #0a0d13;
    --sec: #f0b429;
    --ok: #2ecc71;
    --err: #e74c3c;

    /* Locked Carbon Spacing & Geometry Tokens */
    --space-1: 2px;
    --space-2: 4px;
    --space-3: 8px;
    --space-4: 12px;
    --space-5: 16px;
    --space-6: 24px;
    --space-7: 32px;
    --space-8: 40px;
    --space-9: 48px;
    --radius-none: 0px;
    --radius-sm: 2px;
    --ctrl-h-sm: 32px;
    --ctrl-h-md: 36px;
    --ctrl-h-lg: 44px;
    --text-xs: 12px;
    --text-sm: 13px;
    --text-base: 14px;
    --text-md: 16px;
    --text-lg: 18px;
    --text-xl: 20px;

    --sans: "Segoe UI", "PingFang SC", "Microsoft YaHei", -apple-system, BlinkMacSystemFont, sans-serif;
    --mono: "JetBrains Mono", "Cascadia Mono", "Consolas", "SFMono-Regular", ui-monospace, monospace;
  }
  *, *::before, *::after { box-sizing: border-box; }
  html, body {
    margin: 0;
    padding: 0;
    font-family: var(--sans);
    font-size: var(--text-base);
    line-height: 1.5;
    background: var(--bg);
    color: var(--text);
    overflow-x: hidden;
    -webkit-font-smoothing: antialiased;
  }
  header {
    position: sticky;
    top: 0;
    z-index: 40;
    display: flex;
    justify-content: space-between;
    align-items: center;
    gap: var(--space-4);
    padding: var(--space-4) var(--space-6);
    border-bottom: 1px solid var(--border);
    background: var(--surface);
  }
  header h1 {
    margin: 0;
    font-size: var(--text-lg);
    font-weight: 700;
    letter-spacing: 0.06em;
    display: flex;
    align-items: center;
    gap: var(--space-3);
  }
  header .tag {
    display: inline-flex;
    align-items: center;
    background: var(--accent);
    color: var(--on-accent);
    font-family: var(--mono);
    font-size: var(--text-xs);
    font-weight: 700;
    padding: var(--space-1) var(--space-3);
    border-radius: var(--radius-none);
    letter-spacing: 0.08em;
  }
  main {
    max-width: 1240px;
    margin: var(--space-6) auto;
    padding: 0 var(--space-6) var(--space-9);
    display: flex;
    flex-direction: column;
    gap: var(--space-6);
  }
  #dashboard {
    display: flex;
    flex-direction: column;
    gap: var(--space-6);
  }
  #dashboard.hidden { display: none; }
  .card {
    background: var(--surface);
    border: 1px solid var(--border);
    border-left: 3px solid var(--accent);
    border-radius: var(--radius-sm);
    padding: var(--space-5);
    min-width: 0;
  }
  .card h2 {
    margin: 0;
    font-size: var(--text-md);
    font-weight: 700;
    color: var(--text);
  }
  .card h3 {
    margin: var(--space-5) 0 var(--space-3);
    font-size: var(--text-base);
    font-weight: 600;
    color: var(--text);
  }
  .row {
    display: flex;
    gap: var(--space-3);
    flex-wrap: wrap;
    align-items: center;
  }
  input[type=text], input[type=password], select, textarea {
    border: 1px solid var(--border-strong);
    border-radius: var(--radius-sm);
    background: var(--surface-sub);
    color: var(--text);
    font-family: inherit;
    font-size: var(--text-sm);
    padding: var(--space-2) var(--space-4);
    max-width: 100%;
  }
  input[type=text], input[type=password], select {
    min-height: var(--ctrl-h-md);
    line-height: 1.2;
  }
  input[type=text]:focus, input[type=password]:focus, select:focus, textarea:focus {
    outline: 1px solid var(--accent);
    border-color: var(--accent);
  }
  input::placeholder, textarea::placeholder { color: var(--dim); }
  button {
    display: inline-flex;
    align-items: center;
    justify-content: center;
    gap: var(--space-2);
    min-height: var(--ctrl-h-md);
    line-height: 1.2;
    padding: var(--space-2) var(--space-4);
    border: 1px solid var(--border-strong);
    border-radius: var(--radius-sm);
    background: var(--surface-sub);
    color: var(--text);
    font-family: inherit;
    font-size: var(--text-sm);
    font-weight: 600;
    cursor: pointer;
    transition: background 0.12s ease, border-color 0.12s ease;
  }
  button.sm { min-height: var(--ctrl-h-sm); padding: var(--space-1) var(--space-3); font-size: var(--text-xs); }
  button.ok { background: #122e22; border-color: var(--ok); color: var(--ok); }
  button.danger { background: #311718; border-color: var(--err); color: var(--err); }
  .badge {
    display: inline-flex;
    align-items: center;
    padding: var(--space-1) var(--space-2);
    border: 1px solid var(--border-strong);
    border-radius: var(--radius-sm);
    font-family: var(--mono);
    font-size: var(--text-xs);
    color: var(--muted);
    background: var(--surface-sub);
    white-space: nowrap;
  }
  .badge.ok { border-color: var(--ok); color: var(--ok); background: #122e22; }
  .badge.warn { border-color: var(--sec); color: var(--sec); background: #2b2414; }
  .badge.err { border-color: var(--err); color: var(--err); background: #311718; }
  .badge.info { border-color: var(--accent); color: var(--accent); background: var(--accent-soft); }
  .sub-thumb {
    width: var(--space-8);
    height: var(--space-8);
    object-fit: cover;
    border: 1px solid var(--border);
    border-radius: var(--radius-sm);
    background: var(--surface-sub);
    display: block;
  }
  button:hover { background: var(--surface-hover); border-color: var(--text); }
  button.secondary { background: transparent; border-color: var(--border-strong); color: var(--text); }
  button.secondary:hover { background: var(--surface-hover); border-color: var(--accent); }
  button.accent { background: var(--accent); border-color: var(--accent); color: var(--on-accent); }
  button.accent:hover { background: var(--accent-hover); border-color: var(--accent-hover); }
  .table-wrap {
    width: 100%;
    overflow-x: auto;
    -webkit-overflow-scrolling: touch;
    margin-top: var(--space-4);
    border: 1px solid var(--border);
    border-radius: var(--radius-sm);
  }
  table {
    width: 100%;
    min-width: 720px;
    border-collapse: collapse;
    font-size: var(--text-sm);
  }
  #detail-card table { min-width: 480px; }
  th, td {
    text-align: left;
    padding: var(--space-3) var(--space-4);
    border-bottom: 1px solid var(--border);
    vertical-align: middle;
    font-variant-numeric: tabular-nums;
  }
  th {
    font-family: var(--mono);
    font-size: var(--text-xs);
    font-weight: 600;
    color: var(--muted);
    background: var(--surface-sub);
    text-transform: uppercase;
    letter-spacing: 0.05em;
    white-space: nowrap;
  }
  #device-rows td:nth-child(7),
  section table thead th:nth-child(7) {
    text-align: right;
    font-family: var(--mono);
    font-variant-numeric: tabular-nums;
  }
  tbody tr:last-child td { border-bottom: 0; }
  tbody tr:hover td { background: var(--accent-soft); cursor: pointer; }
  .mono { font-family: var(--mono); font-variant-numeric: tabular-nums; }
  .muted { color: var(--muted); font-size: var(--text-xs); font-variant-numeric: tabular-nums; }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(260px, 1fr));
    gap: var(--space-4);
    margin-top: var(--space-4);
  }
  .stat {
    border: 1px solid var(--border);
    border-radius: var(--radius-sm);
    background: var(--surface-sub);
    padding: var(--space-4);
    display: flex;
    flex-direction: column;
    gap: var(--space-2);
    font-variant-numeric: tabular-nums;
  }
  .stat h3 {
    margin: 0;
    font-family: var(--mono);
    font-size: var(--text-xs);
    color: var(--muted);
    letter-spacing: 0.05em;
    text-transform: uppercase;
  }
  .hidden { display: none; }
  #toast {
    position: fixed;
    right: var(--space-6);
    bottom: var(--space-6);
    background: var(--surface-sub);
    color: var(--text);
    border: 1px solid var(--accent);
    border-radius: var(--radius-sm);
    padding: var(--space-3) var(--space-5);
    font-family: var(--mono);
    font-size: var(--text-sm);
    display: none;
    z-index: 8000;
    max-width: 92vw;
  }
  @media (min-width: 1312px) {
    main { max-width: 1312px; }
  }
  @media (max-width: 671px) {
    header { padding: var(--space-3) var(--space-4); }
    main { margin: var(--space-4) auto; padding: 0 var(--space-4) var(--space-8); gap: var(--space-5); }
    #dashboard { gap: var(--space-5); }
    .card { padding: var(--space-4); }
    input[type=text], input[type=password], button {
      min-height: var(--ctrl-h-lg);
    }
    input[type=text], input[type=password] {
      min-width: 0 !important;
      width: 100%;
    }
    #toast { right: var(--space-4); left: var(--space-4); bottom: var(--space-4); }
  }
</style>
</head>
<body>
<header>
  <div><h1>ARKEPASS MIRROR <span class="tag">ADMIN</span></h1></div>
  <div class="row">
    <button id="btn-logout" class="secondary hidden" onclick="logout()">退出登录</button>
  </div>
</header>
<main>
  <section id="login-card" class="card">
    <h2 style="margin-top:0;font-size:16px;">管理员认证</h2>
    <p class="muted">请输入部署配置中的 ADMIN_TOKEN，登录后下发 HttpOnly; SameSite=Strict 会话 Cookie。</p>
    <div class="row">
      <input id="token-input" type="password" placeholder="ADMIN_TOKEN" style="min-width:280px;">
      <button class="accent" onclick="login()">登录</button>
    </div>
  </section>

  <div id="dashboard" class="hidden">
    <section class="card">
      <div class="row" style="justify-content:space-between;">
        <h2 style="margin:0;font-size:16px;">A / B 双机同步状态</h2>
        <div class="row">
          <button class="secondary" onclick="loadSyncStatus()">刷新状态</button>
          <button class="accent" onclick="triggerSync()">一键触发 A/B 同步</button>
        </div>
      </div>
      <div id="sync-grid" class="grid" style="margin-top:12px;"></div>
    </section>

    <section class="card">
      <div class="row" style="justify-content:space-between;">
        <h2 style="margin:0;font-size:16px;">社区投稿审核（干员 / 主题）(<span id="sub-total">0</span>)</h2>
        <div class="row">
          <select id="sub-status-filter" onchange="loadSubmissions()">
            <option value="pending" selected>待审核</option>
            <option value="approved">已通过</option>
            <option value="rejected">已驳回</option>
            <option value="all">全部状态</option>
          </select>
          <select id="sub-kind-filter" onchange="loadSubmissions()">
            <option value="all" selected>全部类型</option>
            <option value="operators">干员素材</option>
            <option value="themes">主题包</option>
          </select>
          <button class="secondary" onclick="loadSubmissions()">刷新队列</button>
        </div>
      </div>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>封面</th><th>类型 / ID / 名称</th><th>作者 / 体积</th><th>编码体检</th><th>状态 / GitHub 归档</th><th>提交时间</th><th>审核操作</th></tr>
          </thead>
          <tbody id="sub-rows"></tbody>
        </table>
      </div>
    </section>

    <section class="card">
      <div class="row" style="justify-content:space-between;">
        <h2 style="margin:0;font-size:16px;">EPM 设备售后登记 (<span id="device-total">0</span>)</h2>
        <div class="row">
          <input id="search-input" type="text" placeholder="按序列号 / 型号 / 备注搜索" style="min-width:240px;" onkeydown="if(event.key==='Enter') loadDevices()">
          <button onclick="loadDevices()">搜索</button>
        </div>
      </div>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>序列号</th><th>固件版本</th><th>硬件 / 屏幕</th><th>当前主题</th><th>客户端</th><th>首次 / 最近连接</th><th>次数</th><th>售后备注</th></tr>
          </thead>
          <tbody id="device-rows"></tbody>
        </table>
      </div>
    </section>

    <section id="detail-card" class="card hidden">
      <div class="row" style="justify-content:space-between;">
        <h2>设备明细：<span id="detail-serial" class="mono"></span></h2>
        <button class="secondary" onclick="document.getElementById('detail-card').classList.add('hidden')">关闭</button>
      </div>
      <div id="detail-meta" class="muted" style="margin:var(--space-3) 0;"></div>
      <div style="margin:var(--space-3) 0;">
        <label style="display:block;font-size:var(--text-sm);margin-bottom:var(--space-2);color:var(--muted);">售后备注</label>
        <textarea id="detail-notes" rows="3" style="width:100%;"></textarea>
        <div style="margin-top:var(--space-3);">
          <button class="accent" onclick="saveNotes()">保存备注</button>
        </div>
      </div>
      <h3>固件版本升级轨迹</h3>
      <div class="table-wrap">
        <table>
          <thead><tr><th>时间 (UTC)</th><th>固件版本</th><th>客户端</th></tr></thead>
          <tbody id="detail-history"></tbody>
        </table>
      </div>
    </section>
  </div>
</main>
<div id="toast"></div>
<script>
let currentSerial = "";
function toast(msg) {
  const el = document.getElementById('toast');
  el.textContent = msg; el.style.display = 'block';
  clearTimeout(window._tt); window._tt = setTimeout(() => el.style.display = 'none', 3000);
}
async function api(path, opts) {
  const res = await fetch(path, Object.assign({ credentials: 'same-origin' }, opts || {}));
  if (res.status === 401) { showLogin(); throw new Error('unauthorized'); }
  if (!res.ok) { throw new Error(await res.text() || ('HTTP ' + res.status)); }
  return res.json();
}
function showLogin() {
  document.getElementById('login-card').classList.remove('hidden');
  document.getElementById('dashboard').classList.add('hidden');
  document.getElementById('btn-logout').classList.add('hidden');
}
function showDashboard() {
  document.getElementById('login-card').classList.add('hidden');
  document.getElementById('dashboard').classList.remove('hidden');
  document.getElementById('btn-logout').classList.remove('hidden');
}
async function login() {
  const token = document.getElementById('token-input').value.trim();
  if (!token) return toast('请输入 ADMIN_TOKEN');
  try {
    await api('/api/admin/login', { method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify({token}) });
    document.getElementById('token-input').value = '';
    showDashboard();
    await Promise.all([loadSyncStatus(), loadSubmissions(), loadDevices()]);
    toast('登录成功');
  } catch (e) { toast('认证失败: ' + e.message); }
}
async function logout() {
  await fetch('/api/admin/logout', { method: 'POST', credentials: 'same-origin' });
  showLogin();
}
function esc(s) {
  return String(s || '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}
async function loadSyncStatus() {
  const data = await api('/api/admin/sync/status');
  const fw = data.firmware || {};
  const st = data.stores || {};
  const wb = data.web || null;
  const co = data.coordinator || {};
  const b = data.asset_node || null;
  document.getElementById('sync-grid').innerHTML =
    '<div class="stat"><h3>A 机固件缓存</h3><div>保留版本: <span class="mono">' + esc((fw.retained_tags || []).join(', ') || '-') + '</span></div>' +
    '<div class="muted">总大小: ' + ((fw.total_bytes || 0) / 1048576).toFixed(2) + ' MiB · 上次: ' + esc(fw.last_sync_at || '-') + '</div></div>' +
    '<div class="stat"><h3>A 机三商店索引</h3><div>状态: ' + (st.last_error ? esc(st.last_error) : '正常') + '</div>' +
    '<div class="muted">上次同步: ' + esc(st.last_sync_at || '-') + ' · 触发: ' + esc(co.last_trigger || '-') + '</div></div>' +
    '<div class="stat"><h3>WebUSB 网页端同步</h3><div>' + (wb ? ('分支: <span class="mono">' + esc(wb.branch || 'main') + '</span> · 来源: <span class="mono">' + esc(wb.source || 'fallback') + '</span> · 文件: <span class="mono">' + esc(wb.file_count || 0) + '</span>') : '未启用') + '</div>' +
    '<div class="muted">' + (wb && wb.last_error ? ('异常: ' + esc(wb.last_error)) : ('上次同步: ' + esc(wb && wb.last_sync_at ? wb.last_sync_at : '-'))) + '</div></div>' +
    '<div class="stat"><h3>B 机大文件节点</h3><div>' + (b ? ('已落盘: ' + esc(b.file_count) + ' 个文件 / ' + ((b.total_bytes || 0)/1048576).toFixed(2) + ' MiB · 已转码 H.264: <span class="mono">' + esc(b.transcoded_count || 0) + '</span> 个') : ('未连通: ' + esc(data.asset_node_error || '未配置'))) + '</div>' +
    '<div class="muted">上次同步: ' + esc(b ? b.last_sync_at : '-') + '</div></div>';
}
async function triggerSync() {
  try {
    await api('/api/admin/sync/trigger', { method: 'POST' });
    toast('已触发 A/B 机异步同步');
    setTimeout(loadSyncStatus, 1500);
  } catch (e) { toast('触发失败: ' + e.message); }
}
async function loadDevices() {
  const q = document.getElementById('search-input').value.trim();
  const data = await api('/api/admin/devices?limit=100&q=' + encodeURIComponent(q));
  document.getElementById('device-total').textContent = data.total || 0;
  const tbody = document.getElementById('device-rows');
  tbody.innerHTML = (data.devices || []).map(d =>
    '<tr onclick="openDetail(\'' + esc(d.serial) + '\')">' +
    '<td class="mono">' + esc(d.serial) + '</td>' +
    '<td class="mono">' + esc(d.fw_version) + '</td>' +
    '<td>' + esc(d.hw_model) + ' / ' + esc(d.screen_type) + '</td>' +
    '<td>' + esc(d.active_theme_id) + '</td>' +
    '<td>' + esc(d.client_type) + ' ' + esc(d.client_version) + '</td>' +
    '<td class="muted">' + esc(d.first_seen_at) + '<br>' + esc(d.last_seen_at) + '</td>' +
    '<td>' + esc(d.seen_count) + '</td>' +
    '<td>' + esc(d.notes) + '</td></tr>'
  ).join('') || '<tr><td colspan="8" class="muted">暂无设备登记记录</td></tr>';
}
async function openDetail(serial) {
  currentSerial = serial;
  const data = await api('/api/admin/devices/' + encodeURIComponent(serial));
  const d = data.device;
  document.getElementById('detail-serial').textContent = d.serial;
  document.getElementById('detail-meta').textContent =
    '首次连接: ' + d.first_seen_at + ' · 最近连接: ' + d.last_seen_at + ' · IP: ' + (d.last_ip || '-') + ' · 次数: ' + d.seen_count;
  document.getElementById('detail-notes').value = d.notes || '';
  document.getElementById('detail-history').innerHTML = (data.history || []).map(h =>
    '<tr><td class="mono">' + esc(h.seen_at) + '</td><td class="mono">' + esc(h.fw_version) + '</td><td>' + esc(h.client_type) + '</td></tr>'
  ).join('') || '<tr><td colspan="3" class="muted">暂无变更轨迹</td></tr>';
  document.getElementById('detail-card').classList.remove('hidden');
}
async function saveNotes() {
  if (!currentSerial) return;
  const notes = document.getElementById('detail-notes').value;
  await api('/api/admin/devices/' + encodeURIComponent(currentSerial), {
    method: 'PATCH', headers: {'Content-Type':'application/json'}, body: JSON.stringify({notes})
  });
  toast('售后备注已保存');
  await loadDevices();
}
async function loadSubmissions() {
  const st = document.getElementById('sub-status-filter').value;
  const kd = document.getElementById('sub-kind-filter').value;
  const data = await api('/api/admin/submissions?status=' + encodeURIComponent(st) + '&kind=' + encodeURIComponent(kd));
  document.getElementById('sub-total').textContent = data.total || 0;
  const tbody = document.getElementById('sub-rows');
  tbody.innerHTML = (data.submissions || []).map(s => {
    const thumb = s.preview_rel
      ? '<img class="sub-thumb" src="/api/admin/submissions/' + encodeURIComponent(s.id) + '/preview" alt="">'
      : '<div class="sub-thumb" style="display:flex;align-items:center;justify-content:center;color:var(--dim);font-size:11px;">无</div>';
    const codecBadge = s.kind === 'themes'
      ? '<span class="badge">主题包</span>'
      : (s.transcoded_h264
          ? '<span class="badge ok">已转码 H.264</span>'
          : (s.needs_transcode
              ? '<span class="badge warn">需转码: ' + esc((s.codecs || []).join(',') || 'HEVC') + '</span>'
              : '<span class="badge info">H.264 兼容</span>'));
    const stBadge = s.status === 'approved'
      ? '<span class="badge ok">已通过</span>'
      : (s.status === 'rejected' ? '<span class="badge err">已驳回</span>' : '<span class="badge warn">待审核</span>');
    const archMap = { none: '未归档', queued: '归档排队', archived: '已归档', failed: '归档失败' };
    const archCls = s.github_archive_status === 'archived' ? 'ok' : (s.github_archive_status === 'failed' ? 'err' : '');
    const archBadge = s.status === 'approved'
      ? (' <span class="badge ' + archCls + '" title="' + esc(s.github_archive_error || s.github_archive_url || '') + '">' + esc(archMap[s.github_archive_status] || s.github_archive_status) + '</span>')
      : '';
    const szMB = ((s.published_size || s.file_size || 0) / 1048576).toFixed(2) + ' MiB';
    const actions = [
      '<a href="/api/admin/submissions/' + encodeURIComponent(s.id) + '/download" target="_blank"><button class="sm secondary" type="button">下载</button></a>'
    ];
    if (s.status === 'pending') {
      actions.push('<button class="sm ok" type="button" onclick="approveSub(\'' + esc(s.id) + '\')">通过发布</button>');
      actions.push('<button class="sm danger" type="button" onclick="rejectSub(\'' + esc(s.id) + '\')">驳回</button>');
    } else if (s.status === 'approved') {
      if (s.github_archive_status === 'failed' || s.github_archive_status === 'none') {
        actions.push('<button class="sm secondary" type="button" onclick="retryArchiveSub(\'' + esc(s.id) + '\')">重试归档</button>');
      }
      actions.push('<button class="sm danger" type="button" onclick="deleteSub(\'' + esc(s.id) + '\')">下架删除</button>');
    } else {
      actions.push('<button class="sm danger" type="button" onclick="deleteSub(\'' + esc(s.id) + '\')">删除记录</button>');
    }
    return '<tr>' +
      '<td>' + thumb + '</td>' +
      '<td><div><strong>' + esc(s.name) + '</strong> <span class="badge">' + esc(s.kind) + '</span></div><div class="mono muted">' + esc(s.item_id) + ' · ' + esc(s.id) + '</div></td>' +
      '<td><div>' + esc(s.author || '匿名') + '</div><div class="mono muted">' + szMB + ' · ' + esc(s.file_count) + ' 文件</div></td>' +
      '<td>' + codecBadge + '</td>' +
      '<td>' + stBadge + archBadge + (s.review_note ? '<div class="muted">' + esc(s.review_note) + '</div>' : '') + '</td>' +
      '<td class="mono muted">' + esc(s.created_at) + '</td>' +
      '<td><div class="row">' + actions.join('') + '</div></td>' +
      '</tr>';
  }).join('') || '<tr><td colspan="7" class="muted">当前筛选下暂无社区投稿</td></tr>';
}
async function approveSub(id) {
  const note = prompt('审核通过备注（可选）：', '审核通过');
  if (note === null) return;
  try {
    await api('/api/admin/submissions/' + encodeURIComponent(id) + '/approve', {
      method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify({note})
    });
    toast('已通过并发布至 B 机与商店索引');
    await Promise.all([loadSubmissions(), loadSyncStatus()]);
  } catch (e) { toast('通过失败: ' + e.message); }
}
async function rejectSub(id) {
  const note = prompt('请输入驳回原因：', '素材格式或内容不符合要求');
  if (note === null) return;
  try {
    await api('/api/admin/submissions/' + encodeURIComponent(id) + '/reject', {
      method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify({note})
    });
    toast('已驳回并清理待审包');
    await loadSubmissions();
  } catch (e) { toast('驳回失败: ' + e.message); }
}
async function retryArchiveSub(id) {
  try {
    await api('/api/admin/submissions/' + encodeURIComponent(id) + '/archive', { method: 'POST' });
    toast('已加入 GitHub 异步归档队列');
    setTimeout(loadSubmissions, 1500);
  } catch (e) { toast('重试归档失败: ' + e.message); }
}
async function deleteSub(id) {
  if (!confirm('确定彻底下架并删除该社区投稿及 B 机文件吗？')) return;
  try {
    await api('/api/admin/submissions/' + encodeURIComponent(id), { method: 'DELETE' });
    toast('已下架并清理');
    await Promise.all([loadSubmissions(), loadSyncStatus()]);
  } catch (e) { toast('删除失败: ' + e.message); }
}
(async () => {
  try {
    await Promise.all([loadSyncStatus(), loadSubmissions(), loadDevices()]);
    showDashboard();
  } catch (_) { showLogin(); }
})();
</script>
</body>
</html>
`
