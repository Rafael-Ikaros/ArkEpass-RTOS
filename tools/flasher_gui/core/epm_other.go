//go:build (!windows && !linux) || android

package core

import "fmt"

// FindEPMDevicePaths returns nil on non-Windows platforms where USB Host devices
// are discovered and injected by the platform host (e.g. Android UsbManager).
func FindEPMDevicePaths() []string {
	return nil
}

// MTPDeviceStatus describes whether an ArkEPass device is attached in USB MTP mode.
type MTPDeviceStatus struct {
	Connected bool   `json:"connected"`
	Count     int    `json:"count"`
	Name      string `json:"name"`
	Serial    string `json:"serial"`
}

func ProbeMTPDevice() MTPDeviceStatus {
	return MTPDeviceStatus{}
}

func defaultListEPMDevices() []EPMDeviceEntry {
	return nil
}

func probeEPMDeviceModelByPath(entry EPMDeviceEntry) string {
	return ""
}

func defaultOpenEPMTransport() (EPMTransport, error) {
	return nil, fmt.Errorf("未检测到 ePass 设备管理器 (WebUSB/OTG) 设备，请通过 USB 连接并授予权限")
}
