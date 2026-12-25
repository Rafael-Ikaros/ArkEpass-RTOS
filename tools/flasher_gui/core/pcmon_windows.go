package core

import (
	"fmt"
	"net"
	"os"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

var (
	modKernel32Mon = syscall.NewLazyDLL("kernel32.dll")
	modAdvapi32Mon = syscall.NewLazyDLL("advapi32.dll")
	modIphlpapi    = syscall.NewLazyDLL("iphlpapi.dll")
	modNvml        = syscall.NewLazyDLL("nvml.dll")

	procGetSystemTimes      = modKernel32Mon.NewProc("GetSystemTimes")
	procGlobalMemoryStatEx  = modKernel32Mon.NewProc("GlobalMemoryStatusEx")
	procGetTickCount64      = modKernel32Mon.NewProc("GetTickCount64")
	procRegOpenKeyExW       = modAdvapi32Mon.NewProc("RegOpenKeyExW")
	procRegQueryValueExW    = modAdvapi32Mon.NewProc("RegQueryValueExW")
	procRegCloseKey         = modAdvapi32Mon.NewProc("RegCloseKey")
	procGetIfTable          = modIphlpapi.NewProc("GetIfTable")

	procNvmlInitV2          = modNvml.NewProc("nvmlInit_v2")
	procNvmlShutdown        = modNvml.NewProc("nvmlShutdown")
	procNvmlDeviceGetByIdx  = modNvml.NewProc("nvmlDeviceGetHandleByIndex_v2")
	procNvmlDeviceGetName   = modNvml.NewProc("nvmlDeviceGetName")
	procNvmlDeviceGetUtil   = modNvml.NewProc("nvmlDeviceGetUtilizationRates")
	procNvmlDeviceGetTemp   = modNvml.NewProc("nvmlDeviceGetTemperature")
	procNvmlDeviceGetMem    = modNvml.NewProc("nvmlDeviceGetMemoryInfo")
	procNvmlDeviceGetPower  = modNvml.NewProc("nvmlDeviceGetPowerUsage")
)

type filetimeWin struct {
	Low  uint32
	High uint32
}

func (f filetimeWin) u64() uint64 {
	return uint64(f.High)<<32 | uint64(f.Low)
}

type memStatusEx struct {
	Length               uint32
	MemoryLoad           uint32
	TotalPhys            uint64
	AvailPhys            uint64
	TotalPageFile        uint64
	AvailPageFile        uint64
	TotalVirtual         uint64
	AvailVirtual         uint64
	AvailExtendedVirtual uint64
}

type nvmlUtil struct {
	GPU uint32
	Mem uint32
}

type nvmlMemory struct {
	Total uint64
	Free  uint64
	Used  uint64
}

// MIB_IFROW layout (Windows IP Helper, 860 bytes on amd64)
type mibIfRow struct {
	Name            [256]uint16
	Index           uint32
	Type            uint32
	Mtu             uint32
	Speed           uint32
	PhysAddrLen     uint32
	PhysAddr        [8]byte
	AdminStatus     uint32
	OperStatus      uint32
	LastChange      uint32
	InOctets        uint32
	InUcastPkts     uint32
	InNUcastPkts    uint32
	InDiscards      uint32
	InErrors        uint32
	InUnknownProtos uint32
	OutOctets       uint32
	OutUcastPkts    uint32
	OutNUcastPkts   uint32
	OutDiscards     uint32
	OutErrors       uint32
	OutQLen         uint32
	DescrLen        uint32
	Descr           [256]byte
}

type PCMonCollector struct {
	hostName   string
	cpuFreqMHz uint16

	prevIdle   uint64
	prevKernel uint64
	prevUser   uint64
	hasCPU     bool

	prevNetRx  uint64
	prevNetTx  uint64
	prevNetT   time.Time

	nvmlOK     bool
	nvmlHandle uintptr
	gpuName    string
}

func readCPUFreqMHz() uint16 {
	sub, _ := syscall.UTF16PtrFromString(`HARDWARE\DESCRIPTION\System\CentralProcessor\0`)
	valName, _ := syscall.UTF16PtrFromString("~MHz")
	var hKey uintptr
	const hkeyLocalMachine = 0x80000002
	const keyQueryValue = 0x0001
	r, _, _ := procRegOpenKeyExW.Call(hkeyLocalMachine, uintptr(unsafe.Pointer(sub)), 0, keyQueryValue, uintptr(unsafe.Pointer(&hKey)))
	if r != 0 {
		return 0
	}
	defer procRegCloseKey.Call(hKey)
	var mhz uint32
	sz := uint32(4)
	r2, _, _ := procRegQueryValueExW.Call(hKey, uintptr(unsafe.Pointer(valName)), 0, 0, uintptr(unsafe.Pointer(&mhz)), uintptr(unsafe.Pointer(&sz)))
	if r2 != 0 {
		return 0
	}
	return uint16(mhz)
}

func NewPCMonCollector() *PCMonCollector {
	c := &PCMonCollector{
		cpuFreqMHz: readCPUFreqMHz(),
	}
	if h, err := os.Hostname(); err == nil {
		c.hostName = h
	} else {
		c.hostName = "Windows-PC"
	}

	// Best-effort dynamic NVML init (zero dependency if non-NVIDIA PC)
	if err := modNvml.Load(); err == nil {
		if r, _, _ := procNvmlInitV2.Call(); r == 0 {
			var dev uintptr
			if r2, _, _ := procNvmlDeviceGetByIdx.Call(0, uintptr(unsafe.Pointer(&dev))); r2 == 0 && dev != 0 {
				c.nvmlOK = true
				c.nvmlHandle = dev
				var nameBuf [64]byte
				if r3, _, _ := procNvmlDeviceGetName.Call(dev, uintptr(unsafe.Pointer(&nameBuf[0])), 64); r3 == 0 {
					c.gpuName = strings.TrimSpace(strings.TrimRight(string(nameBuf[:]), "\x00"))
					c.gpuName = strings.TrimPrefix(c.gpuName, "NVIDIA GeForce ")
					c.gpuName = strings.TrimPrefix(c.gpuName, "NVIDIA ")
				}
			}
		}
	}
	return c
}

func (c *PCMonCollector) Close() {
	if c.nvmlOK {
		_, _, _ = procNvmlShutdown.Call()
		c.nvmlOK = false
	}
}

func readTotalNetOctets() (rx uint64, tx uint64, ok bool) {
	var sz uint32
	_, _, _ = procGetIfTable.Call(0, uintptr(unsafe.Pointer(&sz)), 0)
	if sz < 16 || sz > 2*1024*1024 {
		return 0, 0, false
	}
	buf := make([]byte, sz)
	r, _, _ := procGetIfTable.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&sz)), 0)
	if r != 0 {
		return 0, 0, false
	}
	count := *(*uint32)(unsafe.Pointer(&buf[0]))
	rowSz := unsafe.Sizeof(mibIfRow{})
	for i := uint32(0); i < count; i++ {
		off := uintptr(4) + uintptr(i)*rowSz
		if off+rowSz > uintptr(len(buf)) {
			break
		}
		row := (*mibIfRow)(unsafe.Pointer(&buf[off]))
		// Skip software loopback (type 24) and RNDIS device itself
		if row.Type == 24 {
			continue
		}
		descr := strings.ToLower(string(row.Descr[:row.DescrLen]))
		if strings.Contains(descr, "rndis") || strings.Contains(descr, "arkepass") {
			continue
		}
		rx += uint64(row.InOctets)
		tx += uint64(row.OutOctets)
	}
	return rx, tx, true
}

func (c *PCMonCollector) Sample(seq uint16) PCMonPacket {
	now := time.Now()
	p := PCMonPacket{
		Seq:        seq,
		CPUFreqMHz: c.cpuFreqMHz,
		CPUTempX10: -1,
		GPUTempX10: -1,
		HostName:   c.hostName,
		GPUName:    c.gpuName,
		HH:         uint8(now.Hour()),
		MM:         uint8(now.Minute()),
		SS:         uint8(now.Second()),
	}

	// CPU utilization via GetSystemTimes delta
	var idle, kernel, user filetimeWin
	if r, _, _ := procGetSystemTimes.Call(
		uintptr(unsafe.Pointer(&idle)),
		uintptr(unsafe.Pointer(&kernel)),
		uintptr(unsafe.Pointer(&user)),
	); r != 0 {
		i64, k64, u64 := idle.u64(), kernel.u64(), user.u64()
		if c.hasCPU {
			di := i64 - c.prevIdle
			dk := k64 - c.prevKernel
			du := u64 - c.prevUser
			tot := dk + du
			if tot > 0 && tot >= di {
				busy := tot - di
				pct := uint16((busy * 1000) / tot)
				if pct > 1000 {
					pct = 1000
				}
				p.CPUPctX10 = pct
			}
		}
		c.prevIdle, c.prevKernel, c.prevUser = i64, k64, u64
		c.hasCPU = true
	}

	// Memory
	var ms memStatusEx
	ms.Length = uint32(unsafe.Sizeof(ms))
	if r, _, _ := procGlobalMemoryStatEx.Call(uintptr(unsafe.Pointer(&ms))); r != 0 && ms.TotalPhys > 0 {
		p.RAMTotalMB = uint32(ms.TotalPhys / (1024 * 1024))
		p.RAMUsedMB = uint32((ms.TotalPhys - ms.AvailPhys) / (1024 * 1024))
	}

	// Uptime
	ticks, _, _ := procGetTickCount64.Call()
	p.UptimeSec = uint32(uint64(ticks) / 1000)

	// Network throughput
	if rx, tx, ok := readTotalNetOctets(); ok {
		if !c.prevNetT.IsZero() {
			dt := now.Sub(c.prevNetT).Seconds()
			if dt > 0.05 {
				if rx >= c.prevNetRx {
					p.NetRxKBps = uint32(float64(rx-c.prevNetRx) / 1024.0 / dt)
				}
				if tx >= c.prevNetTx {
					p.NetTxKBps = uint32(float64(tx-c.prevNetTx) / 1024.0 / dt)
				}
			}
		}
		c.prevNetRx, c.prevNetTx, c.prevNetT = rx, tx, now
	}

	// NVIDIA GPU telemetry via dynamic NVML
	if c.nvmlOK {
		var u nvmlUtil
		if r, _, _ := procNvmlDeviceGetUtil.Call(c.nvmlHandle, uintptr(unsafe.Pointer(&u))); r == 0 {
			p.Flags |= PCMonFlagGPU
			p.GPUPctX10 = uint16(u.GPU * 10)
		}
		var temp uint32
		if r, _, _ := procNvmlDeviceGetTemp.Call(c.nvmlHandle, 0, uintptr(unsafe.Pointer(&temp))); r == 0 {
			p.Flags |= PCMonFlagGPUTemp
			p.GPUTempX10 = int16(temp * 10)
		}
		var mem nvmlMemory
		if r, _, _ := procNvmlDeviceGetMem.Call(c.nvmlHandle, uintptr(unsafe.Pointer(&mem))); r == 0 && mem.Total > 0 {
			p.Flags |= PCMonFlagVRAM
			p.VRAMTotalMB = uint32(mem.Total / (1024 * 1024))
			p.VRAMUsedMB = uint32(mem.Used / (1024 * 1024))
		}
		var mw uint32
		if r, _, _ := procNvmlDeviceGetPower.Call(c.nvmlHandle, uintptr(unsafe.Pointer(&mw))); r == 0 && mw > 0 {
			p.Flags |= PCMonFlagGPUPower
			p.GPUPowerX10 = uint16(mw / 100) // mW -> 0.1W
		}
	}

	return p
}

// PCMonService pushes telemetry packets over UDP to 192.168.7.1:9001.
type PCMonService struct {
	mu      sync.Mutex
	running bool
	stopCh  chan struct{}
	hz      int
	target  string
	sent    uint64
	lastPkt PCMonPacket
	lastErr string
}

func NewPCMonService() *PCMonService {
	s := &PCMonService{
		hz:     4,
		target: fmt.Sprintf("%s:%d", DefaultDeviceIP, PCMonUDPPort),
	}
	go func() {
		col := NewPCMonCollector()
		_ = col.Sample(0)
		time.Sleep(350 * time.Millisecond)
		pkt := col.Sample(1)
		col.Close()
		s.mu.Lock()
		if !s.running {
			s.lastPkt = pkt
		}
		s.mu.Unlock()
	}()
	return s
}

func (s *PCMonService) Snapshot() (running bool, hz int, sent uint64, pkt PCMonPacket, lastErr string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.running, s.hz, s.sent, s.lastPkt, s.lastErr
}

func (s *PCMonService) SetHz(hz int) {
	s.mu.Lock()
	s.hz = hz
	s.mu.Unlock()
}

func (s *PCMonService) SetTargetIP(ip string) {
	if ip == "" {
		ip = DefaultDeviceIP
	}
	s.mu.Lock()
	s.target = fmt.Sprintf("%s:%d", ip, PCMonUDPPort)
	s.mu.Unlock()
}

func (s *PCMonService) TargetAddr() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.target == "" {
		return fmt.Sprintf("%s:%d", DefaultDeviceIP, PCMonUDPPort)
	}
	return s.target
}

func (s *PCMonService) Start(onUpdate func(), onLog func(string)) {
	s.mu.Lock()
	if s.running {
		s.mu.Unlock()
		return
	}
	s.running = true
	s.stopCh = make(chan struct{})
	s.lastErr = ""
	stopCh := s.stopCh
	target := s.target
	s.mu.Unlock()

	if onLog != nil {
		onLog("已启动电脑性能监控推送 -> UDP " + target)
	}

	go func() {
		col := NewPCMonCollector()
		defer col.Close()

		addr, err := net.ResolveUDPAddr("udp4", target)
		if err != nil {
			s.mu.Lock()
			s.running = false
			s.lastErr = err.Error()
			s.mu.Unlock()
			return
		}
		conn, err := net.DialUDP("udp4", nil, addr)
		if err != nil {
			s.mu.Lock()
			s.running = false
			s.lastErr = err.Error()
			s.mu.Unlock()
			return
		}
		defer conn.Close()

		// Prime first delta sample
		_ = col.Sample(0)
		var seq uint16 = 1

		for {
			s.mu.Lock()
			hz := s.hz
			s.mu.Unlock()
			if hz < 1 {
				hz = 2
			}
			interval := time.Second / time.Duration(hz)
			select {
			case <-stopCh:
				return
			case <-time.After(interval):
			}

			pkt := col.Sample(seq)
			seq++
			raw := EncodePCMonPacket(&pkt)
			_, werr := conn.Write(raw[:])

			s.mu.Lock()
			s.lastPkt = pkt
			if werr != nil {
				s.lastErr = werr.Error()
			} else {
				s.lastErr = ""
				s.sent++
			}
			s.mu.Unlock()

			if onUpdate != nil {
				onUpdate()
			}
		}
	}()
}

func (s *PCMonService) Stop(onLog func(string)) {
	s.mu.Lock()
	if !s.running {
		s.mu.Unlock()
		return
	}
	s.running = false
	close(s.stopCh)
	s.mu.Unlock()
	if onLog != nil {
		onLog("已停止电脑性能监控推送。")
	}
}
