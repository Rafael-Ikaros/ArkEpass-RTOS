package storeutil

import (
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
	"strings"
)

const (
	StoreOperators = "operators"
	StoreApps      = "apps"
	StoreThemes    = "themes"
	StoreReleases  = "releases"
)

// StoreAsset describes one large downloadable asset referenced by a store index.
type StoreAsset struct {
	Store       string `json:"store"`
	RelPath     string `json:"rel_path"`
	UpstreamURL string `json:"upstream_url"`
	SHA256      string `json:"sha256"`
	Size        int64  `json:"size"`
}

// PreviewAsset describes one lightweight thumbnail/icon referenced by a store index.
type PreviewAsset struct {
	Store       string `json:"store"`
	RelPath     string `json:"rel_path"`
	UpstreamURL string `json:"upstream_url"`
	SHA256      string `json:"sha256"`
}

// AssetOverride records a Server B transcoded asset's served metadata so Server A
// can rewrite store index sha256/size to match the transcoded file on disk.
type AssetOverride struct {
	UpstreamSHA256 string   `json:"upstream_sha256"`
	ServedSHA256   string   `json:"served_sha256"`
	ServedSize     int64    `json:"served_size"`
	Transcoded     bool     `json:"transcoded"`
	Codecs         []string `json:"codecs,omitempty"`
	UpdatedAt      string   `json:"updated_at"`
}

// AssetOverridesResponse is returned by Server B's GET /internal/asset-overrides.json.
type AssetOverridesResponse struct {
	Overrides map[string]AssetOverride `json:"overrides"`
}

// ApplyMirrorURL applies an optional GitHub proxy prefix to GitHub download URLs.
func ApplyMirrorURL(rawURL, mirrorPrefix string) string {
	u := strings.TrimSpace(rawURL)
	p := strings.TrimSpace(mirrorPrefix)
	if u == "" || p == "" {
		return u
	}
	if !strings.HasSuffix(p, "/") {
		p += "/"
	}
	if strings.HasPrefix(u, p) {
		return u
	}
	if strings.HasPrefix(u, "https://github.com/") ||
		strings.HasPrefix(u, "https://raw.githubusercontent.com/") ||
		strings.HasPrefix(u, "https://objects.githubusercontent.com/") {
		return p + u
	}
	return u
}

// CleanRelPath validates and normalizes a forward-slash relative path, preventing traversal.
func CleanRelPath(raw string) (string, error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return "", errors.New("empty relative path")
	}
	s = strings.ReplaceAll(s, "\\", "/")
	s = strings.TrimLeft(s, "/")
	cleaned := path.Clean("/" + s)
	cleaned = strings.TrimPrefix(cleaned, "/")
	if cleaned == "" || cleaned == "." || strings.HasPrefix(cleaned, "..") {
		return "", fmt.Errorf("invalid relative path: %q", raw)
	}
	for _, seg := range strings.Split(cleaned, "/") {
		if seg == "" || seg == "." || seg == ".." {
			return "", fmt.Errorf("unsafe path segment in %q", raw)
		}
		for _, r := range seg {
			if r < 0x20 || r == 0x7f {
				return "", fmt.Errorf("control character in path %q", raw)
			}
		}
	}
	return cleaned, nil
}

// AtomicWriteFile writes data to a temporary file in the same directory and atomically renames it.
func AtomicWriteFile(dst string, data []byte, perm os.FileMode) error {
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	tmp := dst + ".tmp"
	if err := os.WriteFile(tmp, data, perm); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, dst); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}

// SHA256File returns the byte size and lowercase hex SHA-256 of a local file.
func SHA256File(p string) (int64, string, error) {
	f, err := os.Open(p)
	if err != nil {
		return 0, "", err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, f)
	if err != nil {
		return 0, "", err
	}
	return n, hex.EncodeToString(h.Sum(nil)), nil
}

// SHA256Bytes returns the lowercase hex SHA-256 of raw bytes.
func SHA256Bytes(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// DownloadFileVerified downloads rawURL to dstPath via a .tmp file, verifies expectedSHA256 if non-empty,
// and atomically moves it into place.
func DownloadFileVerified(ctx context.Context, client *http.Client, rawURL, dstPath, expectedSHA256, githubToken string) (int64, string, error) {
	if err := os.MkdirAll(filepath.Dir(dstPath), 0o755); err != nil {
		return 0, "", err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, rawURL, nil)
	if err != nil {
		return 0, "", err
	}
	req.Header.Set("User-Agent", "ArkEPass-Mirror/1.0")
	if githubToken != "" && shouldSendGitHubToken(rawURL) {
		req.Header.Set("Authorization", "Bearer "+githubToken)
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, "", err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return 0, "", fmt.Errorf("download %s: HTTP %d", rawURL, resp.StatusCode)
	}

	tmpPath := dstPath + ".tmp"
	_ = os.Remove(tmpPath)
	f, err := os.Create(tmpPath)
	if err != nil {
		return 0, "", err
	}
	h := sha256.New()
	written, copyErr := io.Copy(io.MultiWriter(f, h), resp.Body)
	closeErr := f.Close()
	if copyErr != nil {
		_ = os.Remove(tmpPath)
		return 0, "", copyErr
	}
	if closeErr != nil {
		_ = os.Remove(tmpPath)
		return 0, "", closeErr
	}
	gotHash := strings.ToLower(hex.EncodeToString(h.Sum(nil)))
	wantHash := strings.ToLower(strings.TrimSpace(expectedSHA256))
	if wantHash != "" && gotHash != wantHash {
		_ = os.Remove(tmpPath)
		return 0, gotHash, fmt.Errorf("sha256 mismatch for %s: want %s, got %s", rawURL, wantHash, gotHash)
	}
	if err := os.Rename(tmpPath, dstPath); err != nil {
		_ = os.Remove(tmpPath)
		return 0, gotHash, err
	}
	return written, gotHash, nil
}

// FetchBytes downloads a small JSON/text resource with an upper size limit.
func FetchBytes(ctx context.Context, client *http.Client, rawURL string, maxBytes int64, githubToken string) ([]byte, int, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, rawURL, nil)
	if err != nil {
		return nil, 0, err
	}
	req.Header.Set("User-Agent", "ArkEPass-Mirror/1.0")
	req.Header.Set("Accept", "application/json, text/plain, */*")
	if githubToken != "" && shouldSendGitHubToken(rawURL) {
		req.Header.Set("Authorization", "Bearer "+githubToken)
	}
	resp, err := client.Do(req)
	if err != nil {
		return nil, 0, err
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(io.LimitReader(resp.Body, maxBytes))
	return data, resp.StatusCode, err
}

func shouldSendGitHubToken(rawURL string) bool {
	u, err := url.Parse(rawURL)
	if err != nil {
		return false
	}
	host := strings.ToLower(u.Hostname())
	return host == "api.github.com" || host == "github.com" || host == "raw.githubusercontent.com"
}

// RewriteIndexAndExtract parses a store index (operators, apps, themes), rewrites all large-asset
// URLs to assetPublicURL and preview URLs to hubPublicURL, and returns the rewritten JSON alongside
// extracted large assets (for Server B) and preview assets (for Server A).
func RewriteIndexAndExtract(kind string, rawJSON []byte, rawBranchBase, assetPublicURL, hubPublicURL string) ([]byte, []StoreAsset, []PreviewAsset, error) {
	return RewriteIndexAndExtractWithOverrides(kind, rawJSON, rawBranchBase, assetPublicURL, hubPublicURL, nil)
}

// RewriteIndexAndExtractWithOverrides behaves like RewriteIndexAndExtract and additionally applies
// Server B transcoded asset overrides (updating size, sha256, and adding transcoded_h264=true)
// for operators entries matching key "operators/<relpath>".
func RewriteIndexAndExtractWithOverrides(kind string, rawJSON []byte, rawBranchBase, assetPublicURL, hubPublicURL string, overrides map[string]AssetOverride) ([]byte, []StoreAsset, []PreviewAsset, error) {
	var root map[string]any
	if err := json.Unmarshal(rawJSON, &root); err != nil {
		return nil, nil, nil, fmt.Errorf("parse %s index.json: %w", kind, err)
	}
	rawBranchBase = strings.TrimRight(strings.TrimSpace(rawBranchBase), "/")
	assetPublicURL = strings.TrimRight(strings.TrimSpace(assetPublicURL), "/")
	hubPublicURL = strings.TrimRight(strings.TrimSpace(hubPublicURL), "/")

	var assets []StoreAsset
	var previews []PreviewAsset

	switch kind {
	case StoreOperators:
		items, _ := root["operators"].([]any)
		for _, rawItem := range items {
			item, ok := rawItem.(map[string]any)
			if !ok {
				continue
			}
			id := sanitizeSegment(asString(item["id"]))
			packPath := asString(item["pack_path"])
			downloadURL := asString(item["download_url"])
			rel := resolveAssetRelPath(packPath, downloadURL, "packs", id+".zip")
			if rel != "" {
				upstream := resolveUpstreamURL(downloadURL, packPath, rawBranchBase)
				if upstream != "" {
					assets = append(assets, StoreAsset{
						Store:       StoreOperators,
						RelPath:     rel,
						UpstreamURL: upstream,
						SHA256:      strings.ToLower(asString(item["sha256"])),
						Size:        asInt64(item["size"]),
					})
					if assetPublicURL != "" {
						rewritten := fmt.Sprintf("%s/files/%s/%s", assetPublicURL, StoreOperators, encodeURLPath(rel))
						item["download_url"] = rewritten
						if _, exists := item["pack_path"]; exists || packPath != "" {
							item["pack_path"] = rewritten
						}
					}
				}
				if len(overrides) > 0 {
					if ov, hit := overrides[StoreOperators+"/"+rel]; hit && ov.Transcoded && ov.ServedSHA256 != "" && ov.ServedSize > 0 {
						item["size"] = ov.ServedSize
						item["sha256"] = strings.ToLower(strings.TrimSpace(ov.ServedSHA256))
						item["transcoded_h264"] = true
					}
				}
			}

			prevPath := asString(item["preview_path"])
			prevURL := asString(item["preview_url"])
			if prevPath != "" || prevURL != "" {
				prevRel := resolveAssetRelPath(prevPath, prevURL, "previews", id+".png")
				prevUpstream := resolveUpstreamURL(prevURL, prevPath, rawBranchBase)
				if prevRel != "" && prevUpstream != "" {
					previews = append(previews, PreviewAsset{
						Store:       StoreOperators,
						RelPath:     prevRel,
						UpstreamURL: prevUpstream,
						SHA256:      strings.ToLower(asString(item["preview_sha256"])),
					})
					if hubPublicURL != "" {
						item["preview_url"] = fmt.Sprintf("%s/files/store-previews/%s/%s", hubPublicURL, StoreOperators, encodeURLPath(prevRel))
					}
				}
			}
		}

	case StoreApps:
		items, _ := root["apps"].([]any)
		for _, rawItem := range items {
			item, ok := rawItem.(map[string]any)
			if !ok {
				continue
			}
			slug := sanitizeSegment(asString(item["slug"]))
			epappPath := asString(item["epapp_path"])
			downloadURL := asString(item["download_url"])
			rel := resolveAssetRelPath(epappPath, downloadURL, path.Join("apps", slug), slug+".epapp")
			if rel != "" {
				upstream := resolveUpstreamURL(downloadURL, epappPath, rawBranchBase)
				if upstream != "" {
					assets = append(assets, StoreAsset{
						Store:       StoreApps,
						RelPath:     rel,
						UpstreamURL: upstream,
						SHA256:      strings.ToLower(asString(item["sha256"])),
						Size:        asInt64(item["size"]),
					})
					if assetPublicURL != "" {
						rewritten := fmt.Sprintf("%s/files/%s/%s", assetPublicURL, StoreApps, encodeURLPath(rel))
						item["download_url"] = rewritten
						if _, exists := item["epapp_path"]; exists || epappPath != "" {
							item["epapp_path"] = rewritten
						}
					}
				}
			}

			if rawPacks, ok := item["data_packs"].([]any); ok {
				for idx, rawDP := range rawPacks {
					dp, ok := rawDP.(map[string]any)
					if !ok {
						continue
					}
					dpID := sanitizeSegment(asString(dp["id"]))
					if dpID == "" {
						dpID = fmt.Sprintf("pack-%d", idx)
					}
					dpURL := asString(dp["download_url"])
					dpRelPath := asString(dp["rel_path"])
					fallbackName := path.Base(dpRelPath)
					if fallbackName == "" || fallbackName == "." || fallbackName == "/" {
						fallbackName = dpID + ".bin"
					}
					dpRel := resolveDataPackRelPath(slug, dpID, dpURL, fallbackName)
					upstream := resolveUpstreamURL(dpURL, dpRelPath, rawBranchBase)
					if dpRel != "" && upstream != "" {
						assets = append(assets, StoreAsset{
							Store:       StoreApps,
							RelPath:     dpRel,
							UpstreamURL: upstream,
							SHA256:      strings.ToLower(asString(dp["sha256"])),
							Size:        asInt64(dp["size"]),
						})
						if assetPublicURL != "" {
							dp["download_url"] = fmt.Sprintf("%s/files/%s/%s", assetPublicURL, StoreApps, encodeURLPath(dpRel))
						}
					}
				}
			}

			iconPath := asString(item["icon_path"])
			if iconPath != "" {
				iconRel := resolveAssetRelPath(iconPath, "", path.Join("apps", slug), "icon.png")
				iconUpstream := resolveUpstreamURL("", iconPath, rawBranchBase)
				if iconRel != "" && iconUpstream != "" {
					previews = append(previews, PreviewAsset{
						Store:       StoreApps,
						RelPath:     iconRel,
						UpstreamURL: iconUpstream,
						SHA256:      strings.ToLower(asString(item["icon_sha256"])),
					})
					if hubPublicURL != "" {
						item["icon_url"] = fmt.Sprintf("%s/files/store-previews/%s/%s", hubPublicURL, StoreApps, encodeURLPath(iconRel))
					}
				}
			}
		}

	case StoreThemes:
		items, _ := root["themes"].([]any)
		for _, rawItem := range items {
			item, ok := rawItem.(map[string]any)
			if !ok {
				continue
			}
			id := sanitizeSegment(asString(item["id"]))
			packPath := asString(item["pack_path"])
			downloadURL := asString(item["download_url"])
			rel := resolveAssetRelPath(packPath, downloadURL, "packs", id+".zip")
			if rel != "" {
				upstream := resolveUpstreamURL(downloadURL, packPath, rawBranchBase)
				if upstream != "" {
					sha := strings.ToLower(asString(item["pack_sha256"]))
					if sha == "" {
						sha = strings.ToLower(asString(item["sha256"]))
					}
					sz := asInt64(item["pack_size"])
					if sz == 0 {
						sz = asInt64(item["size"])
					}
					assets = append(assets, StoreAsset{
						Store:       StoreThemes,
						RelPath:     rel,
						UpstreamURL: upstream,
						SHA256:      sha,
						Size:        sz,
					})
					if assetPublicURL != "" {
						rewritten := fmt.Sprintf("%s/files/%s/%s", assetPublicURL, StoreThemes, encodeURLPath(rel))
						item["download_url"] = rewritten
						if _, exists := item["pack_path"]; exists || packPath != "" {
							item["pack_path"] = rewritten
						}
					}
				}
			}

			prevPath := asString(item["preview_path"])
			prevURL := asString(item["preview_url"])
			if prevPath != "" || prevURL != "" {
				prevRel := resolveAssetRelPath(prevPath, prevURL, "previews", id+".png")
				prevUpstream := resolveUpstreamURL(prevURL, prevPath, rawBranchBase)
				if prevRel != "" && prevUpstream != "" {
					previews = append(previews, PreviewAsset{
						Store:       StoreThemes,
						RelPath:     prevRel,
						UpstreamURL: prevUpstream,
						SHA256:      strings.ToLower(asString(item["preview_sha256"])),
					})
					if hubPublicURL != "" {
						item["preview_url"] = fmt.Sprintf("%s/files/store-previews/%s/%s", hubPublicURL, StoreThemes, encodeURLPath(prevRel))
					}
				}
			}
		}

	default:
		return nil, nil, nil, fmt.Errorf("unsupported store kind %q", kind)
	}

	out, err := json.MarshalIndent(root, "", "  ")
	if err != nil {
		return nil, nil, nil, err
	}
	return append(out, '\n'), assets, previews, nil
}

// ApplyOperatorOverrides applies Server B transcoded asset overrides directly to an operators
// index.json (either raw upstream or already rewritten to Server B URLs), returning the updated JSON
// and the count of overridden operator entries.
func ApplyOperatorOverrides(indexJSON []byte, overrides map[string]AssetOverride) ([]byte, int, error) {
	var root map[string]any
	if err := json.Unmarshal(indexJSON, &root); err != nil {
		return nil, 0, fmt.Errorf("parse operators index.json: %w", err)
	}
	applied := 0
	if len(overrides) > 0 {
		items, _ := root["operators"].([]any)
		for _, rawItem := range items {
			item, ok := rawItem.(map[string]any)
			if !ok {
				continue
			}
			rel := extractOperatorRelFromItem(item)
			if rel == "" {
				continue
			}
			if ov, hit := overrides[StoreOperators+"/"+rel]; hit && ov.Transcoded && ov.ServedSHA256 != "" && ov.ServedSize > 0 {
				item["size"] = ov.ServedSize
				item["sha256"] = strings.ToLower(strings.TrimSpace(ov.ServedSHA256))
				item["transcoded_h264"] = true
				applied++
			}
		}
	}
	out, err := json.MarshalIndent(root, "", "  ")
	if err != nil {
		return nil, 0, err
	}
	return append(out, '\n'), applied, nil
}

func extractOperatorRelFromItem(item map[string]any) string {
	const marker = "/files/operators/"
	for _, field := range []string{"download_url", "pack_path"} {
		raw := asString(item[field])
		if idx := strings.Index(raw, marker); idx >= 0 {
			tail := raw[idx+len(marker):]
			if q := strings.IndexAny(tail, "?#"); q >= 0 {
				tail = tail[:q]
			}
			parts := strings.Split(tail, "/")
			for i, seg := range parts {
				if unesc, err := url.PathUnescape(seg); err == nil {
					parts[i] = unesc
				}
			}
			if cleaned, err := CleanRelPath(strings.Join(parts, "/")); err == nil {
				return cleaned
			}
		}
	}
	id := sanitizeSegment(asString(item["id"]))
	return resolveAssetRelPath(asString(item["pack_path"]), asString(item["download_url"]), "packs", id+".zip")
}

// MergeCommunityEntries merges approved community store items into an already-rewritten
// operators or themes index.json, deduplicating by item "id" (upstream entries take precedence
// and inherit Server B transcode overrides). It also updates root["total"].
func MergeCommunityEntries(indexJSON []byte, kind string, communityItems []map[string]any) ([]byte, int, error) {
	if kind != StoreOperators && kind != StoreThemes {
		return indexJSON, 0, nil
	}
	var root map[string]any
	if err := json.Unmarshal(indexJSON, &root); err != nil {
		return nil, 0, fmt.Errorf("parse %s index.json for community merge: %w", kind, err)
	}
	if root == nil {
		root = make(map[string]any)
	}
	existing, _ := root[kind].([]any)
	seen := make(map[string]bool, len(existing))
	for _, raw := range existing {
		if m, ok := raw.(map[string]any); ok {
			if id := strings.TrimSpace(asString(m["id"])); id != "" {
				seen[strings.ToLower(id)] = true
			}
		}
	}
	added := 0
	for _, item := range communityItems {
		if item == nil {
			continue
		}
		id := strings.TrimSpace(asString(item["id"]))
		if id == "" || seen[strings.ToLower(id)] {
			continue
		}
		seen[strings.ToLower(id)] = true
		existing = append(existing, item)
		added++
	}
	if existing == nil {
		existing = []any{}
	}
	root[kind] = existing
	root["total"] = len(existing)
	out, err := json.MarshalIndent(root, "", "  ")
	if err != nil {
		return nil, 0, err
	}
	return append(out, '\n'), added, nil
}

func resolveAssetRelPath(relCandidate, urlCandidate, fallbackDir, fallbackName string) string {
	if relCandidate != "" && !isHTTPURL(relCandidate) {
		if cleaned, err := CleanRelPath(relCandidate); err == nil {
			return cleaned
		}
	}
	if urlCandidate != "" {
		if u, err := url.Parse(urlCandidate); err == nil {
			base := path.Base(u.Path)
			if base != "" && base != "." && base != "/" {
				if cleaned, err := CleanRelPath(path.Join(fallbackDir, base)); err == nil {
					return cleaned
				}
			}
		}
	}
	if cleaned, err := CleanRelPath(path.Join(fallbackDir, fallbackName)); err == nil {
		return cleaned
	}
	return ""
}

func resolveDataPackRelPath(slug, dpID, urlCandidate, fallbackName string) string {
	name := fallbackName
	if urlCandidate != "" {
		if isHTTPURL(urlCandidate) {
			if u, err := url.Parse(urlCandidate); err == nil {
				if b := path.Base(u.Path); b != "" && b != "." && b != "/" {
					name = b
				}
			}
		} else if cleaned, err := CleanRelPath(urlCandidate); err == nil {
			return cleaned
		}
	}
	cleaned, err := CleanRelPath(path.Join("data-packs", slug, dpID, name))
	if err != nil {
		return ""
	}
	return cleaned
}

func resolveUpstreamURL(urlCandidate, relCandidate, rawBranchBase string) string {
	if isHTTPURL(urlCandidate) {
		return strings.TrimSpace(urlCandidate)
	}
	if isHTTPURL(relCandidate) {
		return strings.TrimSpace(relCandidate)
	}
	rel := urlCandidate
	if rel == "" {
		rel = relCandidate
	}
	if rel == "" || rawBranchBase == "" {
		return ""
	}
	cleaned, err := CleanRelPath(rel)
	if err != nil {
		return ""
	}
	return rawBranchBase + "/" + encodeURLPath(cleaned)
}

func encodeURLPath(rel string) string {
	parts := strings.Split(rel, "/")
	for i, seg := range parts {
		parts[i] = url.PathEscape(seg)
	}
	return strings.Join(parts, "/")
}

func isHTTPURL(s string) bool {
	low := strings.ToLower(strings.TrimSpace(s))
	return strings.HasPrefix(low, "http://") || strings.HasPrefix(low, "https://")
}

func sanitizeSegment(s string) string {
	s = strings.TrimSpace(s)
	s = strings.ReplaceAll(s, "/", "_")
	s = strings.ReplaceAll(s, "\\", "_")
	s = strings.ReplaceAll(s, "..", "_")
	if s == "" {
		return "item"
	}
	return s
}

func asString(v any) string {
	s, _ := v.(string)
	return strings.TrimSpace(s)
}

func asInt64(v any) int64 {
	switch n := v.(type) {
	case float64:
		return int64(n)
	case int64:
		return n
	case int:
		return int64(n)
	case json.Number:
		v, _ := n.Int64()
		return v
	default:
		return 0
	}
}
