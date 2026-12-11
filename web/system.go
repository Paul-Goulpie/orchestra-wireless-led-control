package main

// Host information (Raspberry Pi / SBC health).

import (
	"net"
	"os"
	"strconv"
	"strings"
)

type HostInfo struct {
	Hostname  string   `json:"hostname"`
	Model     string   `json:"model"`
	UptimeS   int64    `json:"uptime_s"`
	Load1     float64  `json:"load1"`
	CPUs      int      `json:"cpus"`
	TempC     *float64 `json:"temp_c"`
	MemTotalM int64    `json:"mem_total_mb"`
	MemAvailM int64    `json:"mem_avail_mb"`
	Addresses []string `json:"addresses"`
}

func readTrim(path string) string {
	b, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	return strings.TrimSpace(strings.TrimRight(string(b), "\x00"))
}

// hostInfo is replaced by a simulated Raspberry Pi in demo mode, so that
// the developer's machine (name, interfaces) never shows in the UI
var hostInfo = ReadHostInfo

func ReadHostInfo() HostInfo {
	h := HostInfo{Model: readTrim("/proc/device-tree/model")}
	h.Hostname, _ = os.Hostname()

	if f := strings.Fields(readTrim("/proc/uptime")); len(f) > 0 {
		v, _ := strconv.ParseFloat(f[0], 64)
		h.UptimeS = int64(v)
	}
	if f := strings.Fields(readTrim("/proc/loadavg")); len(f) > 0 {
		h.Load1, _ = strconv.ParseFloat(f[0], 64)
	}
	for _, l := range strings.Split(readTrim("/proc/cpuinfo"), "\n") {
		if strings.HasPrefix(l, "processor") {
			h.CPUs++
		}
	}
	if t := readTrim("/sys/class/thermal/thermal_zone0/temp"); t != "" {
		if v, err := strconv.ParseFloat(t, 64); err == nil {
			c := v / 1000
			h.TempC = &c
		}
	}
	for _, l := range strings.Split(readTrim("/proc/meminfo"), "\n") {
		f := strings.Fields(l)
		if len(f) < 2 {
			continue
		}
		kb, _ := strconv.ParseInt(f[1], 10, 64)
		switch f[0] {
		case "MemTotal:":
			h.MemTotalM = kb / 1024
		case "MemAvailable:":
			h.MemAvailM = kb / 1024
		}
	}
	if ifs, err := net.Interfaces(); err == nil {
		for _, i := range ifs {
			if i.Flags&net.FlagUp == 0 || i.Flags&net.FlagLoopback != 0 {
				continue
			}
			addrs, _ := i.Addrs()
			for _, a := range addrs {
				if ipn, ok := a.(*net.IPNet); ok && ipn.IP.To4() != nil {
					h.Addresses = append(h.Addresses, i.Name+" "+ipn.IP.String())
				}
			}
		}
	}
	return h
}
