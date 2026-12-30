package submissions

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

func (s *Service) startAsyncArchive(id string) {
	s.archiveWG.Add(1)
	go func() {
		defer s.archiveWG.Done()
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
		defer cancel()
		if err := s.archiveSubmission(ctx, id); err != nil {
			_ = s.store.UpdateArchiveStatus(context.Background(), id, ArchiveFailed, "", clipRunes(err.Error(), 500))
		}
	}()
}

func (s *Service) archiveSubmission(ctx context.Context, id string) error {
	if s.opts.GitHubArchiveToken == "" || s.opts.GitHubRepo == "" {
		return errors.New("github archive token or repo not configured")
	}
	sub, err := s.store.Get(ctx, id)
	if err != nil {
		return err
	}
	if sub.Status != StatusApproved {
		return fmt.Errorf("submission %s is not approved", id)
	}

	zipBytes, err := s.FetchPublishedZipBytes(ctx, sub)
	if err != nil {
		return fmt.Errorf("fetch published zip for archive: %w", err)
	}

	var previewBytes []byte
	var previewExt string
	if prevPath := s.PreviewFilePath(sub); prevPath != "" {
		if b, rerr := os.ReadFile(prevPath); rerr == nil && len(b) > 0 {
			previewBytes = b
			previewExt = filepath.Ext(prevPath)
		}
	}

	var archiveURL string
	switch sub.Kind {
	case storeutil.StoreOperators:
		archiveURL, err = s.archiveOperatorToGitHub(ctx, sub, zipBytes, previewBytes, previewExt)
	case storeutil.StoreThemes:
		archiveURL, err = s.archiveThemeToGitHub(ctx, sub, zipBytes, previewBytes, previewExt)
	default:
		return fmt.Errorf("unsupported archive kind: %q", sub.Kind)
	}
	if err != nil {
		return err
	}
	return s.store.UpdateArchiveStatus(ctx, sub.ID, ArchiveArchived, archiveURL, "")
}

type ghRelease struct {
	ID        int64  `json:"id"`
	TagName   string `json:"tag_name"`
	HTMLURL   string `json:"html_url"`
	UploadURL string `json:"upload_url"`
	Assets    []struct {
		ID                 int64  `json:"id"`
		Name               string `json:"name"`
		BrowserDownloadURL string `json:"browser_download_url"`
	} `json:"assets"`
}

func (s *Service) ghRequest(ctx context.Context, method, fullURL, contentType string, body io.Reader, contentLen int64) (*http.Response, error) {
	req, err := http.NewRequestWithContext(ctx, method, fullURL, body)
	if err != nil {
		return nil, err
	}
	if contentLen >= 0 {
		req.ContentLength = contentLen
	}
	req.Header.Set("User-Agent", "ArkEPass-Mirror-Archiver/1.0")
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("Authorization", "Bearer "+s.opts.GitHubArchiveToken)
	if contentType != "" {
		req.Header.Set("Content-Type", contentType)
	}
	return s.client.Do(req)
}

func (s *Service) ensureGitHubRelease(ctx context.Context, tag string) (*ghRelease, error) {
	getURL := fmt.Sprintf("%s/repos/%s/releases/tags/%s", s.opts.GitHubAPIBase, s.opts.GitHubRepo, url.PathEscape(tag))
	resp, err := s.ghRequest(ctx, http.MethodGet, getURL, "", nil, -1)
	if err != nil {
		return nil, err
	}
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 4*1024*1024))
	_ = resp.Body.Close()

	if resp.StatusCode == http.StatusOK {
		var rel ghRelease
		if err := json.Unmarshal(body, &rel); err != nil {
			return nil, fmt.Errorf("decode release %s: %w", tag, err)
		}
		return &rel, nil
	}
	if resp.StatusCode != http.StatusNotFound {
		return nil, fmt.Errorf("get release %s HTTP %d: %s", tag, resp.StatusCode, strings.TrimSpace(string(body)))
	}

	// Create the community archive release tag.
	createPayload, _ := json.Marshal(map[string]any{
		"tag_name": tag,
		"name":     "Community Operator Packs Archive (" + tag + ")",
		"body":     "Automated community operator pack archive managed by ArkEPass Mirror Hub.",
		"draft":    false,
	})
	createURL := fmt.Sprintf("%s/repos/%s/releases", s.opts.GitHubAPIBase, s.opts.GitHubRepo)
	cResp, err := s.ghRequest(ctx, http.MethodPost, createURL, "application/json", bytes.NewReader(createPayload), int64(len(createPayload)))
	if err != nil {
		return nil, err
	}
	cBody, _ := io.ReadAll(io.LimitReader(cResp.Body, 4*1024*1024))
	_ = cResp.Body.Close()
	if cResp.StatusCode != http.StatusCreated && cResp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("create release %s HTTP %d: %s", tag, cResp.StatusCode, strings.TrimSpace(string(cBody)))
	}
	var rel ghRelease
	if err := json.Unmarshal(cBody, &rel); err != nil {
		return nil, fmt.Errorf("decode created release %s: %w", tag, err)
	}
	return &rel, nil
}

func (s *Service) uploadReleaseAsset(ctx context.Context, rel *ghRelease, assetName string, data []byte) (string, error) {
	// Delete pre-existing asset with the same name so re-archive succeeds idempotently.
	for _, a := range rel.Assets {
		if a.Name == assetName && a.ID > 0 {
			delURL := fmt.Sprintf("%s/repos/%s/releases/assets/%d", s.opts.GitHubAPIBase, s.opts.GitHubRepo, a.ID)
			dResp, derr := s.ghRequest(ctx, http.MethodDelete, delURL, "", nil, -1)
			if derr == nil && dResp != nil {
				_, _ = io.Copy(io.Discard, io.LimitReader(dResp.Body, 4096))
				_ = dResp.Body.Close()
			}
		}
	}

	var uploadBase string
	if s.opts.GitHubUploadBase != "" {
		uploadBase = fmt.Sprintf("%s/repos/%s/releases/%d/assets", s.opts.GitHubUploadBase, s.opts.GitHubRepo, rel.ID)
	} else if rel.UploadURL != "" {
		u := rel.UploadURL
		if idx := strings.IndexByte(u, '{'); idx >= 0 {
			u = u[:idx]
		}
		uploadBase = u
	} else {
		uploadBase = fmt.Sprintf("%s/repos/%s/releases/%d/assets", defaultGitHubUploadBase, s.opts.GitHubRepo, rel.ID)
	}

	uploadURL := uploadBase + "?name=" + url.QueryEscape(assetName)
	resp, err := s.ghRequest(ctx, http.MethodPost, uploadURL, "application/zip", bytes.NewReader(data), int64(len(data)))
	if err != nil {
		return "", err
	}
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 1024*1024))
	_ = resp.Body.Close()
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("upload release asset %s HTTP %d: %s", assetName, resp.StatusCode, strings.TrimSpace(string(body)))
	}
	var uploaded struct {
		BrowserDownloadURL string `json:"browser_download_url"`
	}
	if err := json.Unmarshal(body, &uploaded); err != nil {
		return "", fmt.Errorf("decode upload asset response: %w", err)
	}
	if uploaded.BrowserDownloadURL == "" {
		return rel.HTMLURL, nil
	}
	return uploaded.BrowserDownloadURL, nil
}

func (s *Service) putGitHubContent(ctx context.Context, branch, repoPath, message string, content []byte) (string, error) {
	encodedPath := encodeRepoPath(repoPath)
	contentsURL := fmt.Sprintf("%s/repos/%s/contents/%s", s.opts.GitHubAPIBase, s.opts.GitHubRepo, encodedPath)

	// Query existing blob SHA so PUT updates cleanly if the path already exists.
	var existingSHA string
	getResp, err := s.ghRequest(ctx, http.MethodGet, contentsURL+"?ref="+url.QueryEscape(branch), "", nil, -1)
	if err == nil && getResp != nil {
		gBody, _ := io.ReadAll(io.LimitReader(getResp.Body, 256*1024))
		_ = getResp.Body.Close()
		if getResp.StatusCode == http.StatusOK {
			var cur struct {
				SHA string `json:"sha"`
			}
			if json.Unmarshal(gBody, &cur) == nil {
				existingSHA = cur.SHA
			}
		}
	}

	reqBody := map[string]any{
		"message": message,
		"branch":  branch,
		"content": base64.StdEncoding.EncodeToString(content),
	}
	if existingSHA != "" {
		reqBody["sha"] = existingSHA
	}
	rawReq, err := json.Marshal(reqBody)
	if err != nil {
		return "", err
	}
	putResp, err := s.ghRequest(ctx, http.MethodPut, contentsURL, "application/json", bytes.NewReader(rawReq), int64(len(rawReq)))
	if err != nil {
		return "", err
	}
	pBody, _ := io.ReadAll(io.LimitReader(putResp.Body, 1024*1024))
	_ = putResp.Body.Close()
	if putResp.StatusCode != http.StatusCreated && putResp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("put content %s@%s HTTP %d: %s", repoPath, branch, putResp.StatusCode, strings.TrimSpace(string(pBody)))
	}
	var parsed struct {
		Content struct {
			HTMLURL string `json:"html_url"`
		} `json:"content"`
	}
	_ = json.Unmarshal(pBody, &parsed)
	return parsed.Content.HTMLURL, nil
}

func (s *Service) archiveOperatorToGitHub(ctx context.Context, sub *Submission, zipBytes, previewBytes []byte, previewExt string) (string, error) {
	rel, err := s.ensureGitHubRelease(ctx, s.opts.GitHubOperatorArchiveTag)
	if err != nil {
		return "", err
	}
	assetName := sub.ItemID + ".zip"
	dlURL, err := s.uploadReleaseAsset(ctx, rel, assetName, zipBytes)
	if err != nil {
		return "", err
	}

	meta := map[string]any{
		"id":                sub.ItemID,
		"name":              sub.Name,
		"code_name":         sub.CodeName,
		"faction":           sub.Faction,
		"author":            sub.Author,
		"desc":              sub.Desc,
		"version":           sub.Version,
		"resolution":        sub.Resolution,
		"tags":              sub.Tags,
		"download_url":      dlURL,
		"size":              int64(len(zipBytes)),
		"sha256":            storeutil.SHA256Bytes(zipBytes),
		"file_count":        sub.FileCount,
		"uncompressed_size": sub.UncompressedSize,
	}
	if len(previewBytes) > 0 && previewExt != "" {
		prevFile := "preview" + previewExt
		meta["preview_file"] = prevFile
		if _, err := s.putGitHubContent(
			ctx,
			s.opts.OperatorsBranch,
			fmt.Sprintf("operators/%s/%s", sub.ItemID, prevFile),
			fmt.Sprintf("archive(community): add preview for operator %s", sub.ItemID),
			previewBytes,
		); err != nil {
			return "", err
		}
	}
	metaBytes, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return "", err
	}
	metaURL, err := s.putGitHubContent(
		ctx,
		s.opts.OperatorsBranch,
		fmt.Sprintf("operators/%s/meta.json", sub.ItemID),
		fmt.Sprintf("archive(community): add operator %s (%s)", sub.ItemID, sub.Name),
		append(metaBytes, '\n'),
	)
	if err != nil {
		return "", err
	}
	if dlURL != "" {
		return dlURL, nil
	}
	return metaURL, nil
}

func (s *Service) archiveThemeToGitHub(ctx context.Context, sub *Submission, zipBytes, previewBytes []byte, previewExt string) (string, error) {
	if _, err := s.putGitHubContent(
		ctx,
		s.opts.ThemesBranch,
		fmt.Sprintf("themes/%s/pack.zip", sub.ItemID),
		fmt.Sprintf("archive(community): add pack.zip for theme %s", sub.ItemID),
		zipBytes,
	); err != nil {
		return "", err
	}

	meta := map[string]any{
		"id":                 sub.ItemID,
		"name":               sub.Name,
		"author":             sub.Author,
		"version":            sub.Version,
		"description":        sub.Desc,
		"is_dark":            sub.IsDark,
		"accent":             sub.Accent,
		"launch_duration_ms": sub.LaunchDurationMS,
		"tags":               sub.Tags,
		"pack_file":          "pack.zip",
		"pack_size":          int64(len(zipBytes)),
		"pack_sha256":        storeutil.SHA256Bytes(zipBytes),
		"file_count":         sub.FileCount,
		"uncompressed_size":  sub.UncompressedSize,
	}
	if len(previewBytes) > 0 && previewExt != "" {
		prevFile := "preview" + previewExt
		meta["preview_file"] = prevFile
		if _, err := s.putGitHubContent(
			ctx,
			s.opts.ThemesBranch,
			fmt.Sprintf("themes/%s/%s", sub.ItemID, prevFile),
			fmt.Sprintf("archive(community): add preview for theme %s", sub.ItemID),
			previewBytes,
		); err != nil {
			return "", err
		}
	}

	metaBytes, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return "", err
	}
	return s.putGitHubContent(
		ctx,
		s.opts.ThemesBranch,
		fmt.Sprintf("themes/%s/meta.json", sub.ItemID),
		fmt.Sprintf("archive(community): add theme %s (%s)", sub.ItemID, sub.Name),
		append(metaBytes, '\n'),
	)
}

func encodeRepoPath(p string) string {
	parts := strings.Split(strings.TrimLeft(p, "/"), "/")
	for i, seg := range parts {
		parts[i] = url.PathEscape(seg)
	}
	return strings.Join(parts, "/")
}
