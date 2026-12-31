package config

import (
	"os"
	"strconv"
	"strings"
	"time"
)

const (
	DefaultGitHubRepo      = "Rafael-Ikaros/ArkEpass-RTOS"
	DefaultGitHubAPIBase   = "https://api.github.com"
	DefaultGitHubRawBase   = "https://raw.githubusercontent.com"
	DefaultHubPublicURL    = "https://hub.example.com"
	DefaultAssetPublicURL  = "https://assets.example.com"
	DefaultOperatorsBranch = "store-operators"
	DefaultAppsBranch      = "store-apps"
	DefaultThemesBranch        = "store-themes"
	DefaultWebBranch           = "main"
	DefaultOperatorArchiveTag  = "operator-packs-community"
)

// HubConfig holds configuration for Server A (arkepass-hub).
type HubConfig struct {
	ListenAddr               string
	DataDir                  string
	GitHubRepo               string
	GitHubToken              string
	GitHubAPIBase            string
	GitHubRawBase            string
	UpstreamMirrorPrefix     string
	HubPublicURL             string
	AssetNodePublicURL       string
	AssetNodeInternalURL     string
	FWRetainVersions         int
	SyncInterval             time.Duration
	WebhookDebounce          time.Duration
	WebhookSecret            string
	InternalSyncToken        string
	AdminToken               string
	OperatorsBranch          string
	AppsBranch               string
	ThemesBranch             string
	WebBranch                string
	WebFallbackDir           string
	TelemetryRatePerMin      float64
	TelemetryBurst           int
	SyncOnStart              bool
	SubmissionsEnabled       bool
	SubmissionPasscode       string
	TurnstileSiteKey         string
	TurnstileSecretKey       string
	SubmissionMaxOperatorMB  int
	SubmissionMaxThemeMB     int
	SubmissionRatePerHour    float64
	SubmissionRateBurst      int
	GitHubArchiveToken       string
	GitHubOperatorArchiveTag string
}

// AssetConfig holds configuration for Server B (arkepass-asset-node).
type AssetConfig struct {
	ListenAddr           string
	DataDir              string
	GitHubRepo           string
	GitHubToken          string
	GitHubAPIBase        string
	GitHubRawBase        string
	UpstreamMirrorPrefix string
	InternalSyncToken    string
	FWRetainVersions     int
	SyncInterval         time.Duration
	SyncConcurrency      int
	AutoTranscodeHEVC    bool
	TranscodeConcurrency int
	FFmpegPath           string
	FFprobePath          string
	OperatorsBranch      string
	AppsBranch           string
	ThemesBranch         string
	SyncOnStart          bool
}

func LoadHubConfig() HubConfig {
	assetPublic := trimTrailingSlash(envOr("ASSET_NODE_PUBLIC_URL", DefaultAssetPublicURL))
	ghToken := strings.TrimSpace(os.Getenv("GITHUB_TOKEN"))
	archiveToken := strings.TrimSpace(os.Getenv("GITHUB_ARCHIVE_TOKEN"))
	if archiveToken == "" {
		archiveToken = ghToken
	}
	return HubConfig{
		ListenAddr:               envOr("HUB_LISTEN_ADDR", ":8080"),
		DataDir:                  envOr("DATA_DIR", "/data"),
		GitHubRepo:               strings.Trim(envOr("GITHUB_REPO", DefaultGitHubRepo), "/"),
		GitHubToken:              ghToken,
		GitHubAPIBase:            trimTrailingSlash(envOr("GITHUB_API_BASE", DefaultGitHubAPIBase)),
		GitHubRawBase:            trimTrailingSlash(envOr("GITHUB_RAW_BASE", DefaultGitHubRawBase)),
		UpstreamMirrorPrefix:     strings.TrimSpace(os.Getenv("UPSTREAM_MIRROR_PREFIX")),
		HubPublicURL:             trimTrailingSlash(envOr("HUB_PUBLIC_URL", DefaultHubPublicURL)),
		AssetNodePublicURL:       assetPublic,
		AssetNodeInternalURL:     trimTrailingSlash(envOr("ASSET_NODE_INTERNAL_URL", assetPublic)),
		FWRetainVersions:         envInt("FW_RETAIN_VERSIONS", 2, 1, 20),
		SyncInterval:             envDuration("SYNC_INTERVAL", 6*time.Hour),
		WebhookDebounce:          envDuration("WEBHOOK_DEBOUNCE", 5*time.Second),
		WebhookSecret:            strings.TrimSpace(os.Getenv("WEBHOOK_SECRET")),
		InternalSyncToken:        strings.TrimSpace(os.Getenv("INTERNAL_SYNC_TOKEN")),
		AdminToken:               strings.TrimSpace(os.Getenv("ADMIN_TOKEN")),
		OperatorsBranch:          strings.Trim(envOr("OPERATORS_BRANCH", DefaultOperatorsBranch), "/"),
		AppsBranch:               strings.Trim(envOr("APPS_BRANCH", DefaultAppsBranch), "/"),
		ThemesBranch:             strings.Trim(envOr("THEMES_BRANCH", DefaultThemesBranch), "/"),
		WebBranch:                strings.Trim(envOr("WEB_BRANCH", DefaultWebBranch), "/"),
		WebFallbackDir:           envOr("WEB_FALLBACK_DIR", "/srv/web"),
		TelemetryRatePerMin:      envFloat("TELEMETRY_RATE_PER_MIN", 30),
		TelemetryBurst:           envInt("TELEMETRY_BURST", 10, 1, 1000),
		SyncOnStart:              envBool("SYNC_ON_START", true),
		SubmissionsEnabled:       envBool("SUBMISSIONS_ENABLED", true),
		SubmissionPasscode:       strings.TrimSpace(os.Getenv("SUBMISSION_PASSCODE")),
		TurnstileSiteKey:         strings.TrimSpace(os.Getenv("TURNSTILE_SITE_KEY")),
		TurnstileSecretKey:       strings.TrimSpace(os.Getenv("TURNSTILE_SECRET_KEY")),
		SubmissionMaxOperatorMB:  envInt("SUBMISSION_MAX_OPERATOR_MB", 35, 5, 100),
		SubmissionMaxThemeMB:     envInt("SUBMISSION_MAX_THEME_MB", 10, 2, 30),
		SubmissionRatePerHour:    envFloat("SUBMISSION_RATE_PER_HOUR", 6),
		SubmissionRateBurst:      envInt("SUBMISSION_RATE_BURST", 3, 1, 100),
		GitHubArchiveToken:       archiveToken,
		GitHubOperatorArchiveTag: envOr("GITHUB_OPERATOR_ARCHIVE_TAG", DefaultOperatorArchiveTag),
	}
}

func LoadAssetConfig() AssetConfig {
	return AssetConfig{
		ListenAddr:           envOr("ASSET_LISTEN_ADDR", ":8081"),
		DataDir:              envOr("DATA_DIR", "/data"),
		GitHubRepo:           strings.Trim(envOr("GITHUB_REPO", DefaultGitHubRepo), "/"),
		GitHubToken:          strings.TrimSpace(os.Getenv("GITHUB_TOKEN")),
		GitHubAPIBase:        trimTrailingSlash(envOr("GITHUB_API_BASE", DefaultGitHubAPIBase)),
		GitHubRawBase:        trimTrailingSlash(envOr("GITHUB_RAW_BASE", DefaultGitHubRawBase)),
		UpstreamMirrorPrefix: strings.TrimSpace(os.Getenv("UPSTREAM_MIRROR_PREFIX")),
		InternalSyncToken:    strings.TrimSpace(os.Getenv("INTERNAL_SYNC_TOKEN")),
		FWRetainVersions:     envInt("FW_RETAIN_VERSIONS", 2, 1, 20),
		SyncInterval:         envDuration("SYNC_INTERVAL", 6*time.Hour),
		SyncConcurrency:      envInt("SYNC_CONCURRENCY", 4, 1, 32),
		AutoTranscodeHEVC:    envBool("AUTO_TRANSCODE_HEVC", true),
		TranscodeConcurrency: envInt("TRANSCODE_CONCURRENCY", 1, 1, 4),
		FFmpegPath:           strings.TrimSpace(os.Getenv("FFMPEG_PATH")),
		FFprobePath:          strings.TrimSpace(os.Getenv("FFPROBE_PATH")),
		OperatorsBranch:      strings.Trim(envOr("OPERATORS_BRANCH", DefaultOperatorsBranch), "/"),
		AppsBranch:           strings.Trim(envOr("APPS_BRANCH", DefaultAppsBranch), "/"),
		ThemesBranch:         strings.Trim(envOr("THEMES_BRANCH", DefaultThemesBranch), "/"),
		SyncOnStart:          envBool("SYNC_ON_START", true),
	}
}

func envOr(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

func envInt(key string, fallback, minVal, maxVal int) int {
	raw := strings.TrimSpace(os.Getenv(key))
	if raw == "" {
		return fallback
	}
	n, err := strconv.Atoi(raw)
	if err != nil {
		return fallback
	}
	if n < minVal {
		return minVal
	}
	if n > maxVal {
		return maxVal
	}
	return n
}

func envFloat(key string, fallback float64) float64 {
	raw := strings.TrimSpace(os.Getenv(key))
	if raw == "" {
		return fallback
	}
	v, err := strconv.ParseFloat(raw, 64)
	if err != nil || v <= 0 {
		return fallback
	}
	return v
}

func envDuration(key string, fallback time.Duration) time.Duration {
	raw := strings.TrimSpace(os.Getenv(key))
	if raw == "" {
		return fallback
	}
	d, err := time.ParseDuration(raw)
	if err != nil || d <= 0 {
		return fallback
	}
	return d
}

func envBool(key string, fallback bool) bool {
	raw := strings.TrimSpace(strings.ToLower(os.Getenv(key)))
	switch raw {
	case "1", "true", "yes", "on":
		return true
	case "0", "false", "no", "off":
		return false
	default:
		return fallback
	}
}

func trimTrailingSlash(s string) string {
	return strings.TrimRight(strings.TrimSpace(s), "/")
}
