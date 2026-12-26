package core

import (
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"
)

func TestFormatTimeSetCommand(t *testing.T) {
	baseUTC := time.Date(2026, 12, 27, 4, 15, 30, 0, time.UTC)
	epoch := baseUTC.Unix()

	cases := []struct {
		name        string
		loc         *time.Location
		wantTZ      int
		wantCmd     string
		wantDisplay string
	}{
		{
			name:        "UTC+8",
			loc:         time.FixedZone("CST", 8*3600),
			wantTZ:      8,
			wantCmd:     "time set 1798344930 8",
			wantDisplay: "2026-12-27 12:15:30 (UTC+8)",
		},
		{
			name:        "UTC+0",
			loc:         time.UTC,
			wantTZ:      0,
			wantCmd:     "time set 1798344930 0",
			wantDisplay: "2026-12-27 04:15:30 (UTC+0)",
		},
		{
			name:        "UTC-5",
			loc:         time.FixedZone("EST", -5*3600),
			wantTZ:      -5,
			wantCmd:     "time set 1798344930 -5",
			wantDisplay: "2026-12-26 23:15:30 (UTC-5)",
		},
	}

	if epoch != 1798344930 {
		t.Fatalf("unexpected reference unix epoch: %d", epoch)
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			cmd, tz, disp := formatTimeSetCommand(baseUTC.In(tc.loc))
			if tz != tc.wantTZ {
				t.Fatalf("tzHours = %d, want %d", tz, tc.wantTZ)
			}
			if cmd != tc.wantCmd {
				t.Fatalf("cmd = %q, want %q", cmd, tc.wantCmd)
			}
			if disp != tc.wantDisplay {
				t.Fatalf("display = %q, want %q", disp, tc.wantDisplay)
			}
		})
	}
}

func TestRemoteSyncTimeEndpointAndAutoSyncThrottle(t *testing.T) {
	devA := newMockEPMDevice()
	devB := newMockEPMDevice()
	devA.cmdHandlers["time set"] = "SoftClock: 2026-12-27 04:15:30 (HM=04:15, set=1)\n"
	devB.cmdHandlers["time set"] = "SoftClock: 2026-12-27 04:15:30 (HM=04:15, set=1)\n"

	entries := []EPMDeviceEntry{
		{ID: "EP-0203-1111AAAA", Serial: "EP-0203-1111AAAA", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-1111aaaa#{guid}`, Label: "EP-0203-1111AAAA"},
		{ID: "EP-0203-2222BBBB", Serial: "EP-0203-2222BBBB", Path: `\\?\usb#vid_1d6b&pid_0203#ep-0203-2222bbbb#{guid}`, Label: "EP-0203-2222BBBB"},
	}

	SetEPMDeviceEnumerator(func() []EPMDeviceEntry {
		cp := make([]EPMDeviceEntry, len(entries))
		copy(cp, entries)
		return cp
	})
	defer SetEPMDeviceEnumerator(nil)

	SetEPMTransportOpener(func() (EPMTransport, error) {
		chosen, ok := ResolveSelectedEPMDevice(entries, GetSelectedEPMDeviceID())
		if !ok {
			return devA, nil
		}
		setLastOpenedEPMDevice(chosen)
		if chosen.ID == "EP-0203-2222BBBB" {
			return devB, nil
		}
		return devA, nil
	})
	defer func() {
		_ = SetSelectedEPMDeviceID("")
		SetEPMTransportOpener(nil)
	}()
	_ = SetSelectedEPMDeviceID("EP-0203-1111AAAA")

	app := newAppStateWithOptions(AppStateOptions{DataDir: t.TempDir()})
	baseURL, srv, err := app.startHTTPServer()
	if err != nil {
		t.Fatalf("startHTTPServer failed: %v", err)
	}
	defer func() {
		app.shutdown()
		_ = srv.Close()
	}()

	// Probe device A so EPM is marked connected
	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("Probe(devA) failed: %v", err)
	}

	countTimeSetCmds := func(d *mockEPMDevice) int {
		d.mu.Lock()
		defer d.mu.Unlock()
		n := 0
		for _, c := range d.commands {
			if strings.HasPrefix(c, "time set ") {
				n++
			}
		}
		return n
	}

	// 1. POST /api/remote/sync-time sends `time set <epoch> <tz>` over EPM and updates /api/state time_sync
	resp, err := http.Post(baseURL+"/api/remote/sync-time", "application/json", strings.NewReader(`{}`))
	if err != nil {
		t.Fatalf("POST /api/remote/sync-time failed: %v", err)
	}
	var body map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&body)
	resp.Body.Close()

	if body["ok"] != true {
		t.Fatalf("expected ok=true from /api/remote/sync-time, got %+v", body)
	}
	syncedAt, _ := body["synced_at"].(string)
	if syncedAt == "" || !strings.Contains(syncedAt, "(UTC") {
		t.Fatalf("unexpected synced_at value: %q", syncedAt)
	}
	if got := countTimeSetCmds(devA); got != 1 {
		t.Fatalf("expected 1 `time set` command on devA after manual sync, got %d", got)
	}

	// Verify /api/state exposes time_sync
	stResp, err := http.Get(baseURL + "/api/state")
	if err != nil {
		t.Fatalf("GET /api/state failed: %v", err)
	}
	var st map[string]any
	_ = json.NewDecoder(stResp.Body).Decode(&st)
	stResp.Body.Close()
	tsObj, _ := st["time_sync"].(map[string]any)
	if tsObj["synced_at"] != syncedAt || tsObj["device"] != "epm:EP-0203-1111AAAA" {
		t.Fatalf("unexpected /api/state time_sync: %+v", tsObj)
	}

	// 2. maybeAutoSyncDeviceTime throttles duplicate sync for the same device within 10 minutes
	app.maybeAutoSyncDeviceTime("epm:EP-0203-1111AAAA")
	time.Sleep(100 * time.Millisecond)
	if got := countTimeSetCmds(devA); got != 1 {
		t.Fatalf("expected same-device auto-sync throttled within 10 minutes (still 1), got %d", got)
	}

	// 3. Switching to a different deviceKey immediately triggers auto-sync without waiting 10 minutes
	_ = SetSelectedEPMDeviceID("EP-0203-2222BBBB")
	app.appStore.CloseClient()
	if _, err := app.appStore.Probe(); err != nil {
		t.Fatalf("Probe(devB) failed: %v", err)
	}
	app.maybeAutoSyncDeviceTime("epm:EP-0203-2222BBBB")

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if countTimeSetCmds(devB) >= 1 {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if got := countTimeSetCmds(devB); got != 1 {
		t.Fatalf("expected immediate auto-sync on new device devB, got %d commands", got)
	}

	// Wait briefly for defer to clear timeSyncInFlight, then confirm devB is now throttled too
	time.Sleep(50 * time.Millisecond)
	app.maybeAutoSyncDeviceTime("epm:EP-0203-2222BBBB")
	time.Sleep(80 * time.Millisecond)
	if got := countTimeSetCmds(devB); got != 1 {
		t.Fatalf("expected second auto-sync on devB throttled within 10 minutes, got %d", got)
	}
}
