//go:build windows

package core

import (
	"bytes"
	"encoding/json"
	"net/http"
	"testing"
)

func TestDynamicTargetIPPropagationAndHTTPAPI(t *testing.T) {
	app := newAppState()
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Default target IP should be 192.168.7.1 across all services
	if got := app.getTargetIP(); got != DefaultDeviceIP {
		t.Fatalf("default targetIP = %q, want %q", got, DefaultDeviceIP)
	}
	if got := app.castSvc.TargetAddr(); got != "192.168.7.1:9000" {
		t.Fatalf("default cast target = %q", got)
	}
	if got := app.pcmonSvc.TargetAddr(); got != "192.168.7.1:9001" {
		t.Fatalf("default pcmon target = %q", got)
	}

	// Switch to a Wi-Fi LAN IP via HTTP API
	body := bytes.NewBufferString(`{"ip":"192.168.31.142"}`)
	resp, err := http.Post(baseURL+"/api/device/ip", "application/json", body)
	if err != nil {
		t.Fatalf("POST /api/device/ip failed: %v", err)
	}
	var res map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&res)
	resp.Body.Close()
	if res["ok"] != true || res["ip"] != "192.168.31.142" {
		t.Fatalf("unexpected /api/device/ip response: %+v", res)
	}

	if got := app.castSvc.TargetAddr(); got != "192.168.31.142:9000" {
		t.Fatalf("cast target after switch = %q, want 192.168.31.142:9000", got)
	}
	if got := app.pcmonSvc.TargetAddr(); got != "192.168.31.142:9001" {
		t.Fatalf("pcmon target after switch = %q, want 192.168.31.142:9001", got)
	}

	// Verify /api/state reflects new target_ip, is_wifi_ip, and wifi block
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	_ = json.NewDecoder(stResp.Body).Decode(&st)
	stResp.Body.Close()

	rndis, _ := st["rndis"].(map[string]any)
	if rndis["target_ip"] != "192.168.31.142" || rndis["is_wifi_ip"] != true {
		t.Fatalf("unexpected rndis state: %+v", rndis)
	}
	if _, ok := st["wifi"].(map[string]any); !ok {
		t.Fatalf("missing wifi block in /api/state")
	}

	// Reject invalid IP
	badResp, err := http.Post(baseURL+"/api/device/ip", "application/json", bytes.NewBufferString(`{"ip":"999.1.2.3"}`))
	if err != nil {
		t.Fatalf("POST invalid ip failed: %v", err)
	}
	var badRes map[string]any
	_ = json.NewDecoder(badResp.Body).Decode(&badRes)
	badResp.Body.Close()
	if badRes["error"] == nil {
		t.Fatalf("expected error for invalid IP, got %+v", badRes)
	}
	if got := app.getTargetIP(); got != "192.168.31.142" {
		t.Fatalf("targetIP changed on invalid input: %q", got)
	}

	// Reset back to default RNDIS IP with empty string
	rstResp, err := http.Post(baseURL+"/api/device/ip", "application/json", bytes.NewBufferString(`{"ip":""}`))
	if err != nil {
		t.Fatalf("POST reset ip failed: %v", err)
	}
	var rstRes map[string]any
	_ = json.NewDecoder(rstResp.Body).Decode(&rstRes)
	rstResp.Body.Close()
	if rstRes["ip"] != DefaultDeviceIP {
		t.Fatalf("expected reset to %s, got %+v", DefaultDeviceIP, rstRes)
	}
}
