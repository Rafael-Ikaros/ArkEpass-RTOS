package telemetry

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"

	_ "modernc.org/sqlite"
)

var (
	ErrInvalidSerial = errors.New("invalid device serial")
	ErrNotFound      = errors.New("device not found")
	serialPattern    = regexp.MustCompile(`^[A-Za-z0-9._-]{4,64}$`)
)

// DeviceReport is the public telemetry payload posted to POST /api/v1/telemetry/device.
type DeviceReport struct {
	Serial        string `json:"serial"`
	FWVersion     string `json:"fw_version"`
	HWModel       string `json:"hw_model"`
	ScreenType    string `json:"screen_type"`
	ActiveThemeID string `json:"active_theme_id"`
	ClientType    string `json:"client_type"`
	ClientVersion string `json:"client_version"`
}

// DeviceRecord mirrors a row in the devices table.
type DeviceRecord struct {
	Serial        string `json:"serial"`
	FirstSeenAt   string `json:"first_seen_at"`
	LastSeenAt    string `json:"last_seen_at"`
	SeenCount     int64  `json:"seen_count"`
	FWVersion     string `json:"fw_version"`
	HWModel       string `json:"hw_model"`
	ScreenType    string `json:"screen_type"`
	ActiveThemeID string `json:"active_theme_id"`
	ClientType    string `json:"client_type"`
	ClientVersion string `json:"client_version"`
	LastIP        string `json:"last_ip"`
	Notes         string `json:"notes"`
}

// DeviceHistoryEntry mirrors a row in the device_history table.
type DeviceHistoryEntry struct {
	ID         int64  `json:"id"`
	Serial     string `json:"serial"`
	FWVersion  string `json:"fw_version"`
	ClientType string `json:"client_type"`
	SeenAt     string `json:"seen_at"`
}

// Store persists EPM device registrations and firmware upgrade trajectories in SQLite WAL.
type Store struct {
	db *sql.DB
}

func OpenStore(dbPath string) (*Store, error) {
	if err := os.MkdirAll(filepath.Dir(dbPath), 0o755); err != nil {
		return nil, err
	}
	dsn := fmt.Sprintf("file:%s?_pragma=journal_mode(WAL)&_pragma=busy_timeout(5000)&_pragma=synchronous(NORMAL)", filepath.ToSlash(dbPath))
	db, err := sql.Open("sqlite", dsn)
	if err != nil {
		return nil, err
	}
	db.SetMaxOpenConns(1)
	if err := initSchema(db); err != nil {
		_ = db.Close()
		return nil, err
	}
	return &Store{db: db}, nil
}

func initSchema(db *sql.DB) error {
	const ddl = `
CREATE TABLE IF NOT EXISTS devices (
	serial TEXT PRIMARY KEY,
	first_seen_at TEXT NOT NULL,
	last_seen_at TEXT NOT NULL,
	seen_count INTEGER NOT NULL DEFAULT 1,
	fw_version TEXT NOT NULL DEFAULT '',
	hw_model TEXT NOT NULL DEFAULT '',
	screen_type TEXT NOT NULL DEFAULT '',
	active_theme_id TEXT NOT NULL DEFAULT '',
	client_type TEXT NOT NULL DEFAULT '',
	client_version TEXT NOT NULL DEFAULT '',
	last_ip TEXT NOT NULL DEFAULT '',
	notes TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS device_history (
	id INTEGER PRIMARY KEY AUTOINCREMENT,
	serial TEXT NOT NULL,
	fw_version TEXT NOT NULL,
	client_type TEXT NOT NULL DEFAULT '',
	seen_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_device_history_serial ON device_history(serial, id DESC);
`
	_, err := db.Exec(ddl)
	return err
}

func (s *Store) DB() *sql.DB {
	if s == nil {
		return nil
	}
	return s.db
}

func (s *Store) Close() error {
	if s == nil || s.db == nil {
		return nil
	}
	return s.db.Close()
}

// ValidateSerial checks the strict serial format ^[A-Za-z0-9._-]{4,64}$.
func ValidateSerial(serial string) bool {
	return serialPattern.MatchString(serial)
}

// RecordDevice upserts the raw serial and appends a device_history row whenever first seen or fw_version changes.
func (s *Store) RecordDevice(ctx context.Context, rep DeviceReport, clientIP string, now time.Time) error {
	serial := strings.TrimSpace(rep.Serial)
	if !ValidateSerial(serial) {
		return ErrInvalidSerial
	}
	fw := truncateField(rep.FWVersion, 64)
	hw := truncateField(rep.HWModel, 64)
	screen := truncateField(rep.ScreenType, 64)
	theme := truncateField(rep.ActiveThemeID, 64)
	clientType := truncateField(rep.ClientType, 32)
	clientVer := truncateField(rep.ClientVersion, 64)
	ip := truncateField(clientIP, 64)
	ts := now.UTC().Format(time.RFC3339)

	tx, err := s.db.BeginTx(ctx, nil)
	if err != nil {
		return err
	}
	defer func() { _ = tx.Rollback() }()

	var prevFW string
	err = tx.QueryRowContext(ctx, `SELECT fw_version FROM devices WHERE serial = ?`, serial).Scan(&prevFW)
	switch {
	case errors.Is(err, sql.ErrNoRows):
		_, err = tx.ExecContext(ctx, `
			INSERT INTO devices (
				serial, first_seen_at, last_seen_at, seen_count,
				fw_version, hw_model, screen_type, active_theme_id,
				client_type, client_version, last_ip, notes
			) VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, '')`,
			serial, ts, ts, fw, hw, screen, theme, clientType, clientVer, ip,
		)
		if err != nil {
			return err
		}
		if fw != "" {
			if _, err = tx.ExecContext(ctx,
				`INSERT INTO device_history (serial, fw_version, client_type, seen_at) VALUES (?, ?, ?, ?)`,
				serial, fw, clientType, ts,
			); err != nil {
				return err
			}
		}
	case err != nil:
		return err
	default:
		_, err = tx.ExecContext(ctx, `
			UPDATE devices SET
				last_seen_at = ?,
				seen_count = seen_count + 1,
				fw_version = CASE WHEN ? <> '' THEN ? ELSE fw_version END,
				hw_model = CASE WHEN ? <> '' THEN ? ELSE hw_model END,
				screen_type = CASE WHEN ? <> '' THEN ? ELSE screen_type END,
				active_theme_id = CASE WHEN ? <> '' THEN ? ELSE active_theme_id END,
				client_type = CASE WHEN ? <> '' THEN ? ELSE client_type END,
				client_version = CASE WHEN ? <> '' THEN ? ELSE client_version END,
				last_ip = CASE WHEN ? <> '' THEN ? ELSE last_ip END
			WHERE serial = ?`,
			ts,
			fw, fw,
			hw, hw,
			screen, screen,
			theme, theme,
			clientType, clientType,
			clientVer, clientVer,
			ip, ip,
			serial,
		)
		if err != nil {
			return err
		}
		if fw != "" && fw != prevFW {
			if _, err = tx.ExecContext(ctx,
				`INSERT INTO device_history (serial, fw_version, client_type, seen_at) VALUES (?, ?, ?, ?)`,
				serial, fw, clientType, ts,
			); err != nil {
				return err
			}
		}
	}

	return tx.Commit()
}

// ListDevices queries devices filtered by optional substring match on serial, hw_model, fw_version, or notes.
func (s *Store) ListDevices(ctx context.Context, query string, limit int) ([]DeviceRecord, int64, error) {
	if limit <= 0 {
		limit = 100
	}
	if limit > 500 {
		limit = 500
	}
	q := strings.TrimSpace(query)

	var total int64
	var rows *sql.Rows
	var err error

	if q == "" {
		if err = s.db.QueryRowContext(ctx, `SELECT COUNT(*) FROM devices`).Scan(&total); err != nil {
			return nil, 0, err
		}
		rows, err = s.db.QueryContext(ctx, `
			SELECT serial, first_seen_at, last_seen_at, seen_count,
			       fw_version, hw_model, screen_type, active_theme_id,
			       client_type, client_version, last_ip, notes
			FROM devices
			ORDER BY last_seen_at DESC
			LIMIT ?`, limit)
	} else {
		like := "%" + q + "%"
		if err = s.db.QueryRowContext(ctx, `
			SELECT COUNT(*) FROM devices
			WHERE serial LIKE ? OR hw_model LIKE ? OR fw_version LIKE ? OR notes LIKE ?`,
			like, like, like, like,
		).Scan(&total); err != nil {
			return nil, 0, err
		}
		rows, err = s.db.QueryContext(ctx, `
			SELECT serial, first_seen_at, last_seen_at, seen_count,
			       fw_version, hw_model, screen_type, active_theme_id,
			       client_type, client_version, last_ip, notes
			FROM devices
			WHERE serial LIKE ? OR hw_model LIKE ? OR fw_version LIKE ? OR notes LIKE ?
			ORDER BY last_seen_at DESC
			LIMIT ?`, like, like, like, like, limit)
	}
	if err != nil {
		return nil, 0, err
	}
	defer rows.Close()

	out := make([]DeviceRecord, 0)
	for rows.Next() {
		var d DeviceRecord
		if err := rows.Scan(
			&d.Serial, &d.FirstSeenAt, &d.LastSeenAt, &d.SeenCount,
			&d.FWVersion, &d.HWModel, &d.ScreenType, &d.ActiveThemeID,
			&d.ClientType, &d.ClientVersion, &d.LastIP, &d.Notes,
		); err != nil {
			return nil, 0, err
		}
		out = append(out, d)
	}
	return out, total, rows.Err()
}

// GetDevice returns a single device and its firmware upgrade history.
func (s *Store) GetDevice(ctx context.Context, serial string) (*DeviceRecord, []DeviceHistoryEntry, error) {
	var d DeviceRecord
	err := s.db.QueryRowContext(ctx, `
		SELECT serial, first_seen_at, last_seen_at, seen_count,
		       fw_version, hw_model, screen_type, active_theme_id,
		       client_type, client_version, last_ip, notes
		FROM devices WHERE serial = ?`, serial).Scan(
		&d.Serial, &d.FirstSeenAt, &d.LastSeenAt, &d.SeenCount,
		&d.FWVersion, &d.HWModel, &d.ScreenType, &d.ActiveThemeID,
		&d.ClientType, &d.ClientVersion, &d.LastIP, &d.Notes,
	)
	if errors.Is(err, sql.ErrNoRows) {
		return nil, nil, ErrNotFound
	}
	if err != nil {
		return nil, nil, err
	}

	rows, err := s.db.QueryContext(ctx, `
		SELECT id, serial, fw_version, client_type, seen_at
		FROM device_history WHERE serial = ?
		ORDER BY id DESC LIMIT 100`, serial)
	if err != nil {
		return nil, nil, err
	}
	defer rows.Close()

	history := make([]DeviceHistoryEntry, 0)
	for rows.Next() {
		var h DeviceHistoryEntry
		if err := rows.Scan(&h.ID, &h.Serial, &h.FWVersion, &h.ClientType, &h.SeenAt); err != nil {
			return nil, nil, err
		}
		history = append(history, h)
	}
	return &d, history, rows.Err()
}

// UpdateNotes updates the after-sales support notes for an existing device.
func (s *Store) UpdateNotes(ctx context.Context, serial, notes string) (*DeviceRecord, error) {
	notes = truncateField(notes, 4000)
	res, err := s.db.ExecContext(ctx, `UPDATE devices SET notes = ? WHERE serial = ?`, notes, serial)
	if err != nil {
		return nil, err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return nil, ErrNotFound
	}
	dev, _, err := s.GetDevice(ctx, serial)
	return dev, err
}

// ipRateLimiter implements a simple per-IP token bucket in memory.
type ipRateLimiter struct {
	mu      sync.Mutex
	rate    float64 // tokens per second
	burst   float64
	buckets map[string]*tokenBucket
	lastGC  time.Time
}

type tokenBucket struct {
	tokens   float64
	lastSeen time.Time
}

func newIPRateLimiter(perMinute float64, burst int) *ipRateLimiter {
	if perMinute <= 0 {
		perMinute = 30
	}
	if burst <= 0 {
		burst = 10
	}
	return &ipRateLimiter{
		rate:    perMinute / 60.0,
		burst:   float64(burst),
		buckets: make(map[string]*tokenBucket),
		lastGC:  time.Now(),
	}
}

func (l *ipRateLimiter) Allow(ip string, now time.Time) bool {
	l.mu.Lock()
	defer l.mu.Unlock()

	if now.Sub(l.lastGC) > 10*time.Minute {
		for k, b := range l.buckets {
			if now.Sub(b.lastSeen) > 30*time.Minute {
				delete(l.buckets, k)
			}
		}
		l.lastGC = now
	}

	b, ok := l.buckets[ip]
	if !ok {
		b = &tokenBucket{tokens: l.burst, lastSeen: now}
		l.buckets[ip] = b
	} else {
		elapsed := now.Sub(b.lastSeen).Seconds()
		if elapsed > 0 {
			b.tokens += elapsed * l.rate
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

// Handler serves POST /api/v1/telemetry/device with CORS, strict serial validation, and per-IP rate limiting.
type Handler struct {
	store   *Store
	limiter *ipRateLimiter
	nowFn   func() time.Time
}

func NewHandler(store *Store, ratePerMin float64, burst int) *Handler {
	return &Handler{
		store:   store,
		limiter: newIPRateLimiter(ratePerMin, burst),
		nowFn:   time.Now,
	}
}

func (h *Handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "POST, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Content-Type")

	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	ip := ExtractClientIP(r)
	if !h.limiter.Allow(ip, h.nowFn()) {
		http.Error(w, "rate limit exceeded", http.StatusTooManyRequests)
		return
	}

	body, err := io.ReadAll(io.LimitReader(r.Body, 16*1024+1))
	if err != nil {
		http.Error(w, "failed to read body", http.StatusBadRequest)
		return
	}
	if len(body) > 16*1024 {
		http.Error(w, "payload too large", http.StatusRequestEntityTooLarge)
		return
	}

	var rep DeviceReport
	if err := json.Unmarshal(body, &rep); err != nil {
		http.Error(w, "invalid json", http.StatusBadRequest)
		return
	}
	if !ValidateSerial(strings.TrimSpace(rep.Serial)) {
		http.Error(w, "invalid device serial", http.StatusBadRequest)
		return
	}
	if err := h.store.RecordDevice(r.Context(), rep, ip, h.nowFn()); err != nil {
		if errors.Is(err, ErrInvalidSerial) {
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		http.Error(w, "failed to persist telemetry", http.StatusInternalServerError)
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

func ExtractClientIP(r *http.Request) string {
	if xff := strings.TrimSpace(r.Header.Get("X-Forwarded-For")); xff != "" {
		first := strings.TrimSpace(strings.Split(xff, ",")[0])
		if first != "" {
			return first
		}
	}
	if xri := strings.TrimSpace(r.Header.Get("X-Real-IP")); xri != "" {
		return xri
	}
	host, _, err := net.SplitHostPort(strings.TrimSpace(r.RemoteAddr))
	if err == nil && host != "" {
		return host
	}
	return strings.TrimSpace(r.RemoteAddr)
}

func truncateField(s string, maxRunes int) string {
	s = strings.TrimSpace(s)
	r := []rune(s)
	if len(r) > maxRunes {
		return string(r[:maxRunes])
	}
	return s
}
