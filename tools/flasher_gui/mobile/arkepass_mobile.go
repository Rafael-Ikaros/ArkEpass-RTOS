package arkepassmobile

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"arkepass-flasher/core"
)

const (
	defaultWriteTimeoutMs = 5000
	defaultReadTimeoutMs  = 20000
	maxAndroidBulkChunk   = 16384 // Android usbdevfs safe single-URB ceiling (16 KiB)
)

// BulkTransport is implemented by Android Kotlin (UsbEpmManager) and passed across gomobile.
// All parameter/return types obey gomobile bind rules (primitives, []byte, error).
type BulkTransport interface {
	IsConnected() bool
	Open() bool
	Close()
	WriteBulk(data []byte, timeoutMs int32) (int32, error)
	ReadBulk(maxLen int32, timeoutMs int32) ([]byte, error)
	ListDevicesJSON() string
	SelectDevice(deviceID string) bool
}

// FELTransport is implemented by Android Kotlin (UsbFelManager) for zero-PC USB OTG
// Allwinner FEL (0x1F3A:0xEFE8) flashing and recovery.
type FELTransport interface {
	HasDevice() bool
	IsConnected() bool
	Open() bool
	Close()
	WriteBulk(data []byte, timeoutMs int32) (int32, error)
	ReadBulk(maxLen int32, timeoutMs int32) ([]byte, error)
}

// URLOpener allows the mobile host shell to open external links (e.g. GitHub Releases)
// in the system browser when triggered from the WebUI backend.
type URLOpener interface {
	OpenURL(url string)
}

// APKInstaller allows the Android host shell to launch the system package installer
// for a verified local APK downloaded by the Go updater.
type APKInstaller interface {
	InstallAPK(apkPath string) error
}

// androidTransportHub serializes access to the single Android UsbDeviceConnection
// across EPMClient sessions opened by core.OpenEPMClient().
type androidTransportHub struct {
	mu   sync.Mutex
	impl BulkTransport
}

func newAndroidTransportHub(impl BulkTransport) *androidTransportHub {
	return &androidTransportHub{impl: impl}
}

func (h *androidTransportHub) openSession() (core.EPMTransport, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.impl == nil {
		return nil, errors.New("android usb transport is nil")
	}
	if !h.impl.IsConnected() && !h.impl.Open() {
		return nil, errors.New("未检测到 ePass USB OTG 设备或尚未授予 USB 权限")
	}
	return &androidEPMSession{
		hub:           h,
		readTimeoutMs: defaultReadTimeoutMs,
	}, nil
}

func (h *androidTransportHub) closeHardware() {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.impl != nil {
		h.impl.Close()
	}
}

func (h *androidTransportHub) listDevices() []core.EPMDeviceEntry {
	h.mu.Lock()
	impl := h.impl
	h.mu.Unlock()
	if impl == nil {
		return nil
	}
	raw := strings.TrimSpace(impl.ListDevicesJSON())
	if raw == "" {
		return nil
	}
	var entries []core.EPMDeviceEntry
	if err := json.Unmarshal([]byte(raw), &entries); err != nil {
		return nil
	}
	return entries
}

func (h *androidTransportHub) selectDevice(deviceID string) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.impl == nil {
		return errors.New("android usb transport is nil")
	}
	if !h.impl.SelectDevice(deviceID) && strings.TrimSpace(deviceID) != "" {
		return fmt.Errorf("未找到指定的 USB 通行证设备: %s", deviceID)
	}
	return nil
}

// androidEPMSession adapts BulkTransport to core.EPMTransport with 16 KiB chunking,
// JNI byte-slice isolation, per-session read timeouts, and overflow buffering.
type androidEPMSession struct {
	hub           *androidTransportHub
	mu            sync.Mutex
	readTimeoutMs uint32
	rxOverflow    []byte
	closed        bool
}

func (s *androidEPMSession) Write(p []byte) (int, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0, errors.New("epm session closed")
	}
	s.mu.Unlock()

	if len(p) == 0 {
		return 0, nil
	}

	s.hub.mu.Lock()
	defer s.hub.mu.Unlock()

	if s.hub.impl == nil {
		return 0, errors.New("android usb transport is nil")
	}
	if !s.hub.impl.IsConnected() && !s.hub.impl.Open() {
		return 0, errors.New("usb epm device not connected")
	}

	written := 0
	for written < len(p) {
		end := written + maxAndroidBulkChunk
		if end > len(p) {
			end = len(p)
		}
		// Copy into an isolated slice before crossing JNI boundary.
		chunk := make([]byte, end-written)
		copy(chunk, p[written:end])

		n, err := s.hub.impl.WriteBulk(chunk, int32(defaultWriteTimeoutMs))
		if err != nil {
			// Reset USB handle on I/O error so the next operation re-claims cleanly.
			s.hub.impl.Close()
			return written, fmt.Errorf("android bulk out at %d/%d: %w", written, len(p), err)
		}
		if n <= 0 {
			return written, io.ErrShortWrite
		}
		written += int(n)
	}
	return written, nil
}

func (s *androidEPMSession) Read(p []byte) (int, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0, errors.New("epm session closed")
	}
	if len(s.rxOverflow) > 0 {
		n := copy(p, s.rxOverflow)
		s.rxOverflow = s.rxOverflow[n:]
		s.mu.Unlock()
		return n, nil
	}
	timeout := int(s.readTimeoutMs)
	s.mu.Unlock()

	if len(p) == 0 {
		return 0, nil
	}
	if timeout <= 0 {
		timeout = defaultReadTimeoutMs
	}
	want := len(p)
	if want > maxAndroidBulkChunk {
		want = maxAndroidBulkChunk
	}

	s.hub.mu.Lock()
	if s.hub.impl == nil {
		s.hub.mu.Unlock()
		return 0, errors.New("android usb transport is nil")
	}
	if !s.hub.impl.IsConnected() && !s.hub.impl.Open() {
		s.hub.mu.Unlock()
		return 0, errors.New("usb epm device not connected")
	}
	raw, err := s.hub.impl.ReadBulk(int32(want), int32(timeout))
	s.hub.mu.Unlock()

	if err != nil {
		return 0, fmt.Errorf("android bulk in: %w", err)
	}
	if len(raw) == 0 {
		return 0, nil
	}

	// Copy out of JNI-managed byte[] into Go-managed memory.
	n := copy(p, raw)
	if n < len(raw) {
		extra := make([]byte, len(raw)-n)
		copy(extra, raw[n:])
		s.mu.Lock()
		s.rxOverflow = append(s.rxOverflow, extra...)
		s.mu.Unlock()
	}
	return n, nil
}

func (s *androidEPMSession) SetReadTimeout(timeoutMs uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if timeoutMs == 0 {
		timeoutMs = defaultReadTimeoutMs
	}
	s.readTimeoutMs = timeoutMs
	return nil
}

// Close marks this logical EPMClient session closed without tearing down the
// underlying Android UsbDeviceConnection (which stays claimed until USB detach or StopServer).
func (s *androidEPMSession) Close() error {
	s.mu.Lock()
	s.closed = true
	s.rxOverflow = nil
	s.mu.Unlock()
	return nil
}

// ---- Android USB OTG FEL transport hub ----

type androidFELHub struct {
	mu   sync.Mutex
	impl FELTransport
}

func newAndroidFELHub(impl FELTransport) *androidFELHub {
	return &androidFELHub{impl: impl}
}

func (h *androidFELHub) hasDevice() bool {
	h.mu.Lock()
	impl := h.impl
	h.mu.Unlock()
	if impl == nil {
		return false
	}
	return impl.HasDevice()
}

func (h *androidFELHub) openSession() (core.FELBulkTransport, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.impl == nil {
		return nil, errors.New("android usb fel transport is nil")
	}
	if !h.impl.IsConnected() && !h.impl.Open() {
		return nil, errors.New("未检测到全志 USB OTG FEL 设备或尚未授予 USB 权限")
	}
	return &androidFELSession{
		hub:           h,
		readTimeoutMs: 10000,
	}, nil
}

func (h *androidFELHub) closeHardware() {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.impl != nil {
		h.impl.Close()
	}
}

type androidFELSession struct {
	hub           *androidFELHub
	mu            sync.Mutex
	readTimeoutMs uint32
	rxOverflow    []byte
	closed        bool
}

func (s *androidFELSession) Write(p []byte) (int, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0, errors.New("fel session closed")
	}
	s.mu.Unlock()
	if len(p) == 0 {
		return 0, nil
	}

	s.hub.mu.Lock()
	defer s.hub.mu.Unlock()
	if s.hub.impl == nil {
		return 0, errors.New("android usb fel transport is nil")
	}
	if !s.hub.impl.IsConnected() && !s.hub.impl.Open() {
		return 0, errors.New("usb fel device not connected")
	}
	written := 0
	for written < len(p) {
		end := written + maxAndroidBulkChunk
		if end > len(p) {
			end = len(p)
		}
		chunk := make([]byte, end-written)
		copy(chunk, p[written:end])
		n, err := s.hub.impl.WriteBulk(chunk, int32(10000))
		if err != nil {
			s.hub.impl.Close()
			return written, fmt.Errorf("android fel bulk out at %d/%d: %w", written, len(p), err)
		}
		if n <= 0 {
			return written, io.ErrShortWrite
		}
		written += int(n)
	}
	return written, nil
}

func (s *androidFELSession) Read(p []byte) (int, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0, errors.New("fel session closed")
	}
	if len(s.rxOverflow) > 0 {
		n := copy(p, s.rxOverflow)
		s.rxOverflow = s.rxOverflow[n:]
		s.mu.Unlock()
		return n, nil
	}
	timeout := int(s.readTimeoutMs)
	s.mu.Unlock()
	if len(p) == 0 {
		return 0, nil
	}
	if timeout <= 0 {
		timeout = 10000
	}
	want := len(p)
	if want > maxAndroidBulkChunk {
		want = maxAndroidBulkChunk
	}
	s.hub.mu.Lock()
	if s.hub.impl == nil {
		s.hub.mu.Unlock()
		return 0, errors.New("android usb fel transport is nil")
	}
	if !s.hub.impl.IsConnected() && !s.hub.impl.Open() {
		s.hub.mu.Unlock()
		return 0, errors.New("usb fel device not connected")
	}
	raw, err := s.hub.impl.ReadBulk(int32(want), int32(timeout))
	s.hub.mu.Unlock()
	if err != nil {
		return 0, fmt.Errorf("android fel bulk in: %w", err)
	}
	if len(raw) == 0 {
		return 0, nil
	}
	n := copy(p, raw)
	if n < len(raw) {
		extra := make([]byte, len(raw)-n)
		copy(extra, raw[n:])
		s.mu.Lock()
		s.rxOverflow = append(s.rxOverflow, extra...)
		s.mu.Unlock()
	}
	return n, nil
}

func (s *androidFELSession) SetReadTimeout(timeoutMs uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if timeoutMs == 0 {
		timeoutMs = 10000
	}
	s.readTimeoutMs = timeoutMs
	return nil
}

func (s *androidFELSession) Close() error {
	s.mu.Lock()
	s.closed = true
	s.rxOverflow = nil
	s.mu.Unlock()
	return nil
}

// ---- Global mobile server lifecycle exported to Kotlin ----

var (
	srvMu        sync.Mutex
	srvCancel    context.CancelFunc
	srvDone      <-chan struct{}
	srvURL       string
	srvApp       *core.AppState
	srvHub       *androidTransportHub
	srvFelHub    *androidFELHub
	urlOpener    URLOpener
	apkInstaller APKInstaller
)

// SetFELTransport registers the Android USB OTG FEL transport for zero-PC flashing.
func SetFELTransport(transport FELTransport) {
	srvMu.Lock()
	if transport == nil {
		old := srvFelHub
		srvFelHub = nil
		srvMu.Unlock()
		core.SetFELTransportOpener(nil)
		core.SetFELPresenceChecker(nil)
		if old != nil {
			old.closeHardware()
		}
		return
	}
	hub := newAndroidFELHub(transport)
	srvFelHub = hub
	srvMu.Unlock()
	core.SetFELTransportOpener(hub.openSession)
	core.SetFELPresenceChecker(hub.hasDevice)
}

// SetURLOpener registers a callback used to launch external URLs in the mobile browser.
func SetURLOpener(opener URLOpener) {
	srvMu.Lock()
	urlOpener = opener
	srvMu.Unlock()
}

// SetAPKInstaller registers a callback used to invoke Android's package installer for verified APKs.
func SetAPKInstaller(installer APKInstaller) {
	srvMu.Lock()
	apkInstaller = installer
	srvMu.Unlock()
}

// StartServer prepares Android private storage dirs, wires the USB BulkTransport into core,
// and starts the local WebUI HTTP server. Returns e.g. "http://127.0.0.1:43210/?mobile=1".
func StartServer(dataDir string, transport BulkTransport) (string, error) {
	srvMu.Lock()
	defer srvMu.Unlock()

	if srvURL != "" && srvCancel != nil {
		return srvURL, nil
	}
	if dataDir == "" {
		return "", errors.New("dataDir must not be empty")
	}
	if err := prepareAndroidEnv(dataDir); err != nil {
		return "", err
	}

	hub := newAndroidTransportHub(transport)
	core.SetEPMTransportOpener(hub.openSession)
	core.SetEPMDeviceEnumerator(hub.listDevices)
	core.SetEPMDeviceSelector(hub.selectDevice)

	ctx, cancel := context.WithCancel(context.Background())
	var installFn func(string) error
	if apkInstaller != nil {
		installFn = func(apkPath string) error {
			srvMu.Lock()
			cb := apkInstaller
			srvMu.Unlock()
			if cb == nil {
				return errors.New("android apk installer is not registered")
			}
			return cb.InstallAPK(apkPath)
		}
	}
	url, done, app, err := core.StartMobileServer(ctx, core.AppStateOptions{
		DataDir: dataDir,
		OpenURL: func(rawURL string) {
			srvMu.Lock()
			cb := urlOpener
			srvMu.Unlock()
			if cb != nil {
				cb.OpenURL(rawURL)
			}
		},
		InstallAPK: installFn,
	})
	if err != nil {
		cancel()
		core.SetEPMTransportOpener(nil)
		core.SetEPMDeviceEnumerator(nil)
		core.SetEPMDeviceSelector(nil)
		return "", fmt.Errorf("start mobile webui server: %w", err)
	}

	srvCancel = cancel
	srvDone = done
	srvURL = url
	srvApp = app
	srvHub = hub
	return url, nil
}

// TriggerProbe notifies the Go backend immediately upon USB attach/permission/detach events.
func TriggerProbe() {
	srvMu.Lock()
	app := srvApp
	srvMu.Unlock()
	if app != nil {
		app.TriggerProbe()
	}
}

// StopServer shuts down the local WebUI server and releases the Android USB handle.
func StopServer() {
	srvMu.Lock()
	cancel := srvCancel
	done := srvDone
	hub := srvHub
	felHub := srvFelHub
	srvCancel = nil
	srvDone = nil
	srvURL = ""
	srvApp = nil
	srvHub = nil
	srvFelHub = nil
	srvMu.Unlock()

	core.SetEPMTransportOpener(nil)
	core.SetEPMDeviceEnumerator(nil)
	core.SetEPMDeviceSelector(nil)
	core.SetFELTransportOpener(nil)
	core.SetFELPresenceChecker(nil)
	if cancel != nil {
		cancel()
	}
	if done != nil {
		select {
		case <-done:
		case <-time.After(2 * time.Second):
		}
	}
	if hub != nil {
		hub.closeHardware()
	}
	if felHub != nil {
		felHub.closeHardware()
	}
}

// CurrentURL returns the active loopback WebUI URL, or empty if not running.
func CurrentURL() string {
	srvMu.Lock()
	defer srvMu.Unlock()
	return srvURL
}

// IsRunning reports whether the embedded Go WebUI server is active.
func IsRunning() bool {
	srvMu.Lock()
	defer srvMu.Unlock()
	return srvCancel != nil && srvURL != ""
}

// prepareAndroidEnv ensures os.UserConfigDir/UserCacheDir/TempDir resolve inside the app sandbox.
func prepareAndroidEnv(dataDir string) error {
	dirs := map[string]string{
		"HOME":            dataDir,
		"XDG_CONFIG_HOME": filepath.Join(dataDir, "config"),
		"XDG_CACHE_HOME":  filepath.Join(dataDir, "cache"),
		"TMPDIR":          filepath.Join(dataDir, "tmp"),
	}
	for k, dir := range dirs {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return fmt.Errorf("mkdir %s (%s): %w", k, dir, err)
		}
		_ = os.Setenv(k, dir)
	}
	return nil
}
