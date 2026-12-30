package admin

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/telemetry"
)

func TestTelemetryRegistrationHistoryNotesAndAdminAuth(t *testing.T) {
	dbPath := filepath.Join(t.TempDir(), "devices.db")
	store, err := telemetry.OpenStore(dbPath)
	if err != nil {
		t.Fatalf("open store: %v", err)
	}
	defer store.Close()

	mux := http.NewServeMux()
	mux.Handle("/api/v1/telemetry/device", telemetry.NewHandler(store, 600, 100))

	adminToken := "admin-secret-token-42"
	adminSrv := New(Options{
		AdminToken: adminToken,
		Store:      store,
	})
	adminSrv.Register(mux)

	// 1. Unauthenticated access to /api/admin/* must return 401
	for _, tc := range []struct {
		method string
		path   string
	}{
		{http.MethodGet, "/api/admin/devices"},
		{http.MethodPatch, "/api/admin/devices/EPM-0001"},
		{http.MethodGet, "/api/admin/sync/status"},
		{http.MethodPost, "/api/admin/sync/trigger"},
	} {
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(tc.method, tc.path, nil))
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("%s %s without token: want 401, got %d", tc.method, tc.path, rec.Code)
		}
	}

	// 2. Reject invalid serial
	badTel := httptest.NewRequest(http.MethodPost, "/api/v1/telemetry/device", strings.NewReader(`{"serial":"bad serial!"}`))
	badTel.RemoteAddr = "10.0.0.1:1234"
	badRec := httptest.NewRecorder()
	mux.ServeHTTP(badRec, badTel)
	if badRec.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 for invalid serial, got %d", badRec.Code)
	}

	// 3. Silent device registration (v1.5.0 -> v1.5.0 -> v1.5.1)
	postTelemetry := func(payload string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPost, "/api/v1/telemetry/device", strings.NewReader(payload))
		req.RemoteAddr = "203.0.113.10:5555"
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		return rec
	}

	r1 := postTelemetry(`{"serial":"EPM-2026-A001","fw_version":"v1.5.0","hw_model":"F1C200S","screen_type":"GC9503V","active_theme_id":"rhine","client_type":"webusb","client_version":"1.5.0"}`)
	if r1.Code != http.StatusNoContent || r1.Header().Get("Access-Control-Allow-Origin") != "*" {
		t.Fatalf("first telemetry failed: HTTP %d cors=%q", r1.Code, r1.Header().Get("Access-Control-Allow-Origin"))
	}
	// Same version again -> seen_count increments, no duplicate history row
	r2 := postTelemetry(`{"serial":"EPM-2026-A001","fw_version":"v1.5.0","client_type":"toolbox"}`)
	if r2.Code != http.StatusNoContent {
		t.Fatalf("second telemetry HTTP %d", r2.Code)
	}
	// Upgraded version -> appends device_history row
	r3 := postTelemetry(`{"serial":"EPM-2026-A001","fw_version":"v1.5.1","client_type":"toolbox"}`)
	if r3.Code != http.StatusNoContent {
		t.Fatalf("third telemetry HTTP %d", r3.Code)
	}

	// 4. Login via /api/admin/login and verify HttpOnly; SameSite=Strict cookie
	loginReq := httptest.NewRequest(http.MethodPost, "/api/admin/login", bytes.NewReader([]byte(`{"token":"`+adminToken+`"}`)))
	loginRec := httptest.NewRecorder()
	mux.ServeHTTP(loginRec, loginReq)
	if loginRec.Code != http.StatusOK {
		t.Fatalf("login failed: HTTP %d", loginRec.Code)
	}
	cookies := loginRec.Result().Cookies()
	if len(cookies) == 0 || !cookies[0].HttpOnly || cookies[0].SameSite != http.SameSiteStrictMode {
		t.Fatalf("expected HttpOnly SameSite=Strict cookie, got %+v", cookies)
	}
	sessionCookie := cookies[0]

	// 5. Query devices via cookie auth
	listReq := httptest.NewRequest(http.MethodGet, "/api/admin/devices?q=A001&limit=100", nil)
	listReq.AddCookie(sessionCookie)
	listRec := httptest.NewRecorder()
	mux.ServeHTTP(listRec, listReq)
	if listRec.Code != http.StatusOK {
		t.Fatalf("list devices HTTP %d: %s", listRec.Code, listRec.Body.String())
	}
	var listResp struct {
		Total   int64                    `json:"total"`
		Devices []telemetry.DeviceRecord `json:"devices"`
	}
	if err := json.Unmarshal(listRec.Body.Bytes(), &listResp); err != nil {
		t.Fatalf("decode list: %v", err)
	}
	if listResp.Total != 1 || len(listResp.Devices) != 1 {
		t.Fatalf("expected 1 device, got %+v", listResp)
	}
	dev := listResp.Devices[0]
	if dev.Serial != "EPM-2026-A001" || dev.SeenCount != 3 || dev.FWVersion != "v1.5.1" {
		t.Fatalf("unexpected device record: %+v", dev)
	}

	// 6. Update after-sales notes via Bearer token
	patchReq := httptest.NewRequest(http.MethodPatch, "/api/admin/devices/EPM-2026-A001", strings.NewReader(`{"notes":"已更换排线，保修至 2027-12"}`))
	patchReq.Header.Set("Authorization", "Bearer "+adminToken)
	patchRec := httptest.NewRecorder()
	mux.ServeHTTP(patchRec, patchReq)
	if patchRec.Code != http.StatusOK {
		t.Fatalf("patch notes HTTP %d: %s", patchRec.Code, patchRec.Body.String())
	}

	// 7. Fetch device detail + history and verify updated notes + 2 version transitions
	detailReq := httptest.NewRequest(http.MethodGet, "/api/admin/devices/EPM-2026-A001", nil)
	detailReq.Header.Set("Authorization", "Bearer "+adminToken)
	detailRec := httptest.NewRecorder()
	mux.ServeHTTP(detailRec, detailReq)
	if detailRec.Code != http.StatusOK {
		t.Fatalf("device detail HTTP %d", detailRec.Code)
	}
	var detailResp struct {
		Device  telemetry.DeviceRecord         `json:"device"`
		History []telemetry.DeviceHistoryEntry `json:"history"`
	}
	if err := json.Unmarshal(detailRec.Body.Bytes(), &detailResp); err != nil {
		t.Fatalf("decode detail: %v", err)
	}
	if detailResp.Device.Notes != "已更换排线，保修至 2027-12" {
		t.Fatalf("notes not persisted: %q", detailResp.Device.Notes)
	}
	if len(detailResp.History) != 2 {
		t.Fatalf("expected 2 version history rows (v1.5.0 -> v1.5.1), got %d: %+v", len(detailResp.History), detailResp.History)
	}
	if detailResp.History[0].FWVersion != "v1.5.1" || detailResp.History[1].FWVersion != "v1.5.0" {
		t.Fatalf("unexpected history order: %+v", detailResp.History)
	}

	// 8. Admin HTML page served
	pageRec := httptest.NewRecorder()
	mux.ServeHTTP(pageRec, httptest.NewRequest(http.MethodGet, "/admin", nil))
	if pageRec.Code != http.StatusOK || !strings.Contains(pageRec.Body.String(), "ADMIN_TOKEN") {
		t.Fatalf("unexpected /admin response: HTTP %d", pageRec.Code)
	}
}
