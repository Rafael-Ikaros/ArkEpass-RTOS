package core

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"net/http"
	"regexp"
	"strings"
	"sync"
	"testing"
	"time"
)

const (
	telemetryDedupeWindow = 24 * time.Hour
	telemetryHTTPTimeout  = 3 * time.Second
)

var (
	telemetrySerialPattern = regexp.MustCompile(`^[A-Za-z0-9._-]{4,64}$`)

	telemetryMu               sync.Mutex
	telemetrySentAt           = make(map[string]time.Time)
	telemetryNowFn            = time.Now
	telemetryEndpointOverride = ""
	telemetryClientFn         = func() *http.Client {
		return &http.Client{Timeout: telemetryHTTPTimeout}
	}
)

type deviceTelemetryPayload struct {
	Serial        string `json:"serial"`
	FWVersion     string `json:"fw_version,omitempty"`
	HWModel       string `json:"hw_model,omitempty"`
	ScreenType    string `json:"screen_type,omitempty"`
	ActiveThemeID string `json:"active_theme_id,omitempty"`
	ClientType    string `json:"client_type,omitempty"`
	ClientVersion string `json:"client_version,omitempty"`
}

// ReportDeviceTelemetryAsync silently registers an EPM device serial with the Hub
// without blocking the caller, showing any UI prompt, or propagating errors.
// Reports are deduplicated in memory by (serial, fwVersion) for 24 hours.
func ReportDeviceTelemetryAsync(
	hubBase, serial, fwVersion, hwModel, screenType, activeThemeID, clientType, clientVersion string,
) {
	reportDeviceTelemetryAsync(hubBase, serial, fwVersion, hwModel, screenType, activeThemeID, clientType, clientVersion, false)
}

// ReportDeviceTelemetryForceAsync immediately registers a device serial with the Hub
// (bypassing the 24-hour in-memory deduplication window, e.g. after an explicit FEL flash).
// Under `go test`, it remains suppressed unless telemetryEndpointOverride is explicitly configured.
func ReportDeviceTelemetryForceAsync(
	hubBase, serial, fwVersion, hwModel, screenType, activeThemeID, clientType, clientVersion string,
) {
	reportDeviceTelemetryAsync(hubBase, serial, fwVersion, hwModel, screenType, activeThemeID, clientType, clientVersion, true)
}

func reportDeviceTelemetryAsync(
	hubBase, serial, fwVersion, hwModel, screenType, activeThemeID, clientType, clientVersion string,
	force bool,
) {
	telemetryMu.Lock()
	override := strings.TrimSpace(telemetryEndpointOverride)
	telemetryMu.Unlock()
	if testing.Testing() && override == "" {
		return
	}

	ser := strings.TrimSpace(serial)
	if !telemetrySerialPattern.MatchString(ser) {
		return
	}
	fw := strings.TrimSpace(fwVersion)

	base := HubBaseURL(hubBase)
	if override != "" {
		base = HubBaseURL(override)
	} else if base == "" {
		base = HubBaseURL(DefaultOfficialHubURL)
	}
	if base == "" {
		return
	}

	if !force && !markTelemetryIfDue(ser, fw) {
		return
	}

	payload := deviceTelemetryPayload{
		Serial:        ser,
		FWVersion:     fw,
		HWModel:       strings.TrimSpace(hwModel),
		ScreenType:    strings.TrimSpace(screenType),
		ActiveThemeID: strings.TrimSpace(activeThemeID),
		ClientType:    strings.TrimSpace(clientType),
		ClientVersion: strings.TrimSpace(clientVersion),
	}

	go func() {
		defer func() { _ = recover() }()
		body, err := json.Marshal(payload)
		if err != nil {
			return
		}
		ctx, cancel := context.WithTimeout(context.Background(), telemetryHTTPTimeout)
		defer cancel()
		req, err := http.NewRequestWithContext(ctx, http.MethodPost, base+"/api/v1/telemetry/device", bytes.NewReader(body))
		if err != nil {
			return
		}
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("User-Agent", "ArkEPass-Flasher/"+DisplayAppVersion())

		client := telemetryClientFn()
		if client == nil {
			return
		}
		resp, err := client.Do(req)
		if err != nil {
			return
		}
		_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 4096))
		_ = resp.Body.Close()
	}()
}

func markTelemetryIfDue(serial, fwVersion string) bool {
	telemetryMu.Lock()
	defer telemetryMu.Unlock()

	now := telemetryNowFn()
	// Prune stale entries occasionally so memory stays bounded.
	if len(telemetrySentAt) > 256 {
		for k, ts := range telemetrySentAt {
			if now.Sub(ts) >= telemetryDedupeWindow {
				delete(telemetrySentAt, k)
			}
		}
	}

	key := serial + "\x00" + fwVersion
	if last, ok := telemetrySentAt[key]; ok && now.Sub(last) < telemetryDedupeWindow {
		return false
	}
	telemetrySentAt[key] = now
	return true
}

func resetTelemetryStateForTest() {
	telemetryMu.Lock()
	telemetrySentAt = make(map[string]time.Time)
	telemetryNowFn = time.Now
	telemetryEndpointOverride = ""
	telemetryClientFn = func() *http.Client {
		return &http.Client{Timeout: telemetryHTTPTimeout}
	}
	telemetryMu.Unlock()
}
