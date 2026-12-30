package submissions

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	_ "modernc.org/sqlite"
)

const (
	StatusPending  = "pending"
	StatusApproved = "approved"
	StatusRejected = "rejected"

	ArchiveNone     = "none"
	ArchiveQueued   = "queued"
	ArchiveArchived = "archived"
	ArchiveFailed   = "failed"
)

var ErrNotFound = errors.New("submission not found")

// Submission mirrors one row in the SQLite submissions table.
type Submission struct {
	ID                 string   `json:"id"`
	Kind               string   `json:"kind"` // "operators" | "themes"
	ItemID             string   `json:"item_id"`
	Name               string   `json:"name"`
	CodeName           string   `json:"code_name"`
	Faction            string   `json:"faction"`
	Author             string   `json:"author"`
	Contact            string   `json:"contact"`
	Desc               string   `json:"desc"`
	Tags               []string `json:"tags"`
	Version            string   `json:"version"`
	Resolution         string   `json:"resolution"`
	Accent             string   `json:"accent"`
	IsDark             bool     `json:"is_dark"`
	LaunchDurationMS   int      `json:"launch_duration_ms"`
	Status             string   `json:"status"` // "pending" | "approved" | "rejected"
	ReviewNote         string   `json:"review_note"`
	FileSize           int64    `json:"file_size"`
	UncompressedSize   int64    `json:"uncompressed_size"`
	FileCount          int      `json:"file_count"`
	SHA256             string   `json:"sha256"`
	Codecs             []string `json:"codecs"`
	NeedsTranscode     bool     `json:"needs_transcode"`
	PreviewRel         string   `json:"preview_rel"`
	PendingZipPath     string   `json:"pending_zip_path,omitempty"`
	PublishedRel       string   `json:"published_rel"`
	PublishedURL       string   `json:"published_url"`
	PublishedSize      int64    `json:"published_size"`
	PublishedSHA256    string   `json:"published_sha256"`
	TranscodedH264     bool     `json:"transcoded_h264"`
	GitHubArchiveStat  string   `json:"github_archive_status"`
	GitHubArchiveURL   string   `json:"github_archive_url"`
	GitHubArchiveError string   `json:"github_archive_error"`
	SubmitterIP        string   `json:"submitter_ip"`
	CreatedAt          string   `json:"created_at"`
	ReviewedAt         string   `json:"reviewed_at"`
}

// PublicStatus is the sanitized public progress view returned by GET /api/v1/submissions/{id}.
// It intentionally omits submitter_ip, contact, and pending_zip_path.
type PublicStatus struct {
	ID                  string `json:"id"`
	Kind                string `json:"kind"`
	ItemID              string `json:"item_id"`
	Name                string `json:"name"`
	Author              string `json:"author"`
	Status              string `json:"status"`
	ReviewNote          string `json:"review_note"`
	TranscodedH264      bool   `json:"transcoded_h264"`
	GitHubArchiveStatus string `json:"github_archive_status"`
	CreatedAt           string `json:"created_at"`
	ReviewedAt          string `json:"reviewed_at"`
}

func (s *Submission) Public() PublicStatus {
	return PublicStatus{
		ID:                  s.ID,
		Kind:                s.Kind,
		ItemID:              s.ItemID,
		Name:                s.Name,
		Author:              s.Author,
		Status:              s.Status,
		ReviewNote:          s.ReviewNote,
		TranscodedH264:      s.TranscodedH264,
		GitHubArchiveStatus: s.GitHubArchiveStat,
		CreatedAt:           s.CreatedAt,
		ReviewedAt:          s.ReviewedAt,
	}
}

// Store persists community submissions in the shared SQLite WAL database (<DataDir>/devices.db).
type Store struct {
	db     *sql.DB
	ownsDB bool
}

// NewStoreWithDB initializes the submissions schema on an existing shared *sql.DB.
func NewStoreWithDB(db *sql.DB) (*Store, error) {
	if db == nil {
		return nil, errors.New("nil sqlite db")
	}
	if err := initSchema(db); err != nil {
		return nil, err
	}
	return &Store{db: db, ownsDB: false}, nil
}

// OpenStore opens (or creates) a SQLite WAL database at dbPath and ensures the submissions table exists.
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
	return &Store{db: db, ownsDB: true}, nil
}

func (s *Store) Close() error {
	if s == nil || s.db == nil || !s.ownsDB {
		return nil
	}
	return s.db.Close()
}

func initSchema(db *sql.DB) error {
	const ddl = `
CREATE TABLE IF NOT EXISTS submissions (
	id TEXT PRIMARY KEY,
	kind TEXT NOT NULL,
	item_id TEXT NOT NULL,
	name TEXT NOT NULL DEFAULT '',
	code_name TEXT NOT NULL DEFAULT '',
	faction TEXT NOT NULL DEFAULT '',
	author TEXT NOT NULL DEFAULT '',
	contact TEXT NOT NULL DEFAULT '',
	desc TEXT NOT NULL DEFAULT '',
	tags_json TEXT NOT NULL DEFAULT '[]',
	version TEXT NOT NULL DEFAULT '1.0.0',
	resolution TEXT NOT NULL DEFAULT '',
	accent TEXT NOT NULL DEFAULT '',
	is_dark INTEGER NOT NULL DEFAULT 1,
	launch_duration_ms INTEGER NOT NULL DEFAULT 9600,
	status TEXT NOT NULL DEFAULT 'pending',
	review_note TEXT NOT NULL DEFAULT '',
	file_size INTEGER NOT NULL DEFAULT 0,
	uncompressed_size INTEGER NOT NULL DEFAULT 0,
	file_count INTEGER NOT NULL DEFAULT 0,
	sha256 TEXT NOT NULL DEFAULT '',
	codecs_json TEXT NOT NULL DEFAULT '[]',
	needs_transcode INTEGER NOT NULL DEFAULT 0,
	preview_rel TEXT NOT NULL DEFAULT '',
	pending_zip_path TEXT NOT NULL DEFAULT '',
	published_rel TEXT NOT NULL DEFAULT '',
	published_url TEXT NOT NULL DEFAULT '',
	published_size INTEGER NOT NULL DEFAULT 0,
	published_sha256 TEXT NOT NULL DEFAULT '',
	transcoded_h264 INTEGER NOT NULL DEFAULT 0,
	github_archive_status TEXT NOT NULL DEFAULT 'none',
	github_archive_url TEXT NOT NULL DEFAULT '',
	github_archive_error TEXT NOT NULL DEFAULT '',
	submitter_ip TEXT NOT NULL DEFAULT '',
	created_at TEXT NOT NULL,
	reviewed_at TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_submissions_status_created ON submissions(status, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_submissions_kind_status ON submissions(kind, status, created_at DESC);
`
	_, err := db.Exec(ddl)
	return err
}

func encodeStringSliceJSON(v []string) string {
	if len(v) == 0 {
		return "[]"
	}
	b, err := json.Marshal(v)
	if err != nil {
		return "[]"
	}
	return string(b)
}

func decodeStringSliceJSON(raw string) []string {
	var out []string
	if err := json.Unmarshal([]byte(raw), &out); err != nil || out == nil {
		return []string{}
	}
	return out
}

func boolToInt(b bool) int {
	if b {
		return 1
	}
	return 0
}

const selectColumns = `
	id, kind, item_id, name, code_name, faction, author, contact, desc,
	tags_json, version, resolution, accent, is_dark, launch_duration_ms,
	status, review_note, file_size, uncompressed_size, file_count, sha256,
	codecs_json, needs_transcode, preview_rel, pending_zip_path,
	published_rel, published_url, published_size, published_sha256, transcoded_h264,
	github_archive_status, github_archive_url, github_archive_error,
	submitter_ip, created_at, reviewed_at
`

type rowScanner interface {
	Scan(dest ...any) error
}

func scanSubmission(sc rowScanner) (*Submission, error) {
	var sub Submission
	var tagsJSON, codecsJSON string
	var isDark, needsTr, transcoded int
	err := sc.Scan(
		&sub.ID, &sub.Kind, &sub.ItemID, &sub.Name, &sub.CodeName, &sub.Faction, &sub.Author, &sub.Contact, &sub.Desc,
		&tagsJSON, &sub.Version, &sub.Resolution, &sub.Accent, &isDark, &sub.LaunchDurationMS,
		&sub.Status, &sub.ReviewNote, &sub.FileSize, &sub.UncompressedSize, &sub.FileCount, &sub.SHA256,
		&codecsJSON, &needsTr, &sub.PreviewRel, &sub.PendingZipPath,
		&sub.PublishedRel, &sub.PublishedURL, &sub.PublishedSize, &sub.PublishedSHA256, &transcoded,
		&sub.GitHubArchiveStat, &sub.GitHubArchiveURL, &sub.GitHubArchiveError,
		&sub.SubmitterIP, &sub.CreatedAt, &sub.ReviewedAt,
	)
	if err != nil {
		return nil, err
	}
	sub.Tags = decodeStringSliceJSON(tagsJSON)
	sub.Codecs = decodeStringSliceJSON(codecsJSON)
	sub.IsDark = isDark != 0
	sub.NeedsTranscode = needsTr != 0
	sub.TranscodedH264 = transcoded != 0
	return &sub, nil
}

func (s *Store) Create(ctx context.Context, sub *Submission) error {
	if sub.GitHubArchiveStat == "" {
		sub.GitHubArchiveStat = ArchiveNone
	}
	if sub.Status == "" {
		sub.Status = StatusPending
	}
	_, err := s.db.ExecContext(ctx, `
		INSERT INTO submissions (
			id, kind, item_id, name, code_name, faction, author, contact, desc,
			tags_json, version, resolution, accent, is_dark, launch_duration_ms,
			status, review_note, file_size, uncompressed_size, file_count, sha256,
			codecs_json, needs_transcode, preview_rel, pending_zip_path,
			published_rel, published_url, published_size, published_sha256, transcoded_h264,
			github_archive_status, github_archive_url, github_archive_error,
			submitter_ip, created_at, reviewed_at
		) VALUES (
			?, ?, ?, ?, ?, ?, ?, ?, ?,
			?, ?, ?, ?, ?, ?,
			?, ?, ?, ?, ?, ?,
			?, ?, ?, ?,
			?, ?, ?, ?, ?,
			?, ?, ?,
			?, ?, ?
		)`,
		sub.ID, sub.Kind, sub.ItemID, sub.Name, sub.CodeName, sub.Faction, sub.Author, sub.Contact, sub.Desc,
		encodeStringSliceJSON(sub.Tags), sub.Version, sub.Resolution, sub.Accent, boolToInt(sub.IsDark), sub.LaunchDurationMS,
		sub.Status, sub.ReviewNote, sub.FileSize, sub.UncompressedSize, sub.FileCount, sub.SHA256,
		encodeStringSliceJSON(sub.Codecs), boolToInt(sub.NeedsTranscode), sub.PreviewRel, sub.PendingZipPath,
		sub.PublishedRel, sub.PublishedURL, sub.PublishedSize, sub.PublishedSHA256, boolToInt(sub.TranscodedH264),
		sub.GitHubArchiveStat, sub.GitHubArchiveURL, sub.GitHubArchiveError,
		sub.SubmitterIP, sub.CreatedAt, sub.ReviewedAt,
	)
	return err
}

func (s *Store) Get(ctx context.Context, id string) (*Submission, error) {
	row := s.db.QueryRowContext(ctx, `SELECT `+selectColumns+` FROM submissions WHERE id = ?`, strings.TrimSpace(id))
	sub, err := scanSubmission(row)
	if errors.Is(err, sql.ErrNoRows) {
		return nil, ErrNotFound
	}
	return sub, err
}

func (s *Store) List(ctx context.Context, statusFilter, kindFilter string, limit int) ([]Submission, error) {
	if limit <= 0 || limit > 500 {
		limit = 200
	}
	var conds []string
	var args []any
	if st := strings.TrimSpace(strings.ToLower(statusFilter)); st != "" && st != "all" {
		conds = append(conds, "status = ?")
		args = append(args, st)
	}
	if kd := strings.TrimSpace(strings.ToLower(kindFilter)); kd != "" && kd != "all" {
		conds = append(conds, "kind = ?")
		args = append(args, kd)
	}
	q := `SELECT ` + selectColumns + ` FROM submissions`
	if len(conds) > 0 {
		q += ` WHERE ` + strings.Join(conds, " AND ")
	}
	q += ` ORDER BY created_at DESC, id DESC LIMIT ?`
	args = append(args, limit)

	rows, err := s.db.QueryContext(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]Submission, 0)
	for rows.Next() {
		sub, err := scanSubmission(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, *sub)
	}
	return out, rows.Err()
}

func (s *Store) ListApproved(ctx context.Context, kind string) ([]Submission, error) {
	rows, err := s.db.QueryContext(
		ctx,
		`SELECT `+selectColumns+` FROM submissions WHERE kind = ? AND status = ? ORDER BY reviewed_at DESC, created_at DESC`,
		kind, StatusApproved,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]Submission, 0)
	for rows.Next() {
		sub, err := scanSubmission(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, *sub)
	}
	return out, rows.Err()
}

func (s *Store) MarkApproved(
	ctx context.Context,
	id, reviewNote, reviewedAt, publishedRel, publishedURL string,
	publishedSize int64,
	publishedSHA string,
	transcoded bool,
	codecs []string,
	archiveStatus string,
) error {
	res, err := s.db.ExecContext(ctx, `
		UPDATE submissions
		SET status = ?, review_note = ?, reviewed_at = ?, pending_zip_path = '',
		    published_rel = ?, published_url = ?, published_size = ?, published_sha256 = ?,
		    transcoded_h264 = ?, codecs_json = ?,
		    github_archive_status = ?, github_archive_error = ''
		WHERE id = ?`,
		StatusApproved, reviewNote, reviewedAt,
		publishedRel, publishedURL, publishedSize, publishedSHA,
		boolToInt(transcoded), encodeStringSliceJSON(codecs),
		archiveStatus, id,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func (s *Store) MarkRejected(ctx context.Context, id, reviewNote, reviewedAt string) error {
	res, err := s.db.ExecContext(ctx, `
		UPDATE submissions
		SET status = ?, review_note = ?, reviewed_at = ?, pending_zip_path = ''
		WHERE id = ?`,
		StatusRejected, reviewNote, reviewedAt, id,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func (s *Store) UpdateArchiveStatus(ctx context.Context, id, archiveStatus, archiveURL, archiveErr string) error {
	res, err := s.db.ExecContext(ctx, `
		UPDATE submissions
		SET github_archive_status = ?, github_archive_url = ?, github_archive_error = ?
		WHERE id = ?`,
		archiveStatus, archiveURL, archiveErr, id,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func (s *Store) Delete(ctx context.Context, id string) error {
	res, err := s.db.ExecContext(ctx, `DELETE FROM submissions WHERE id = ?`, id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}
