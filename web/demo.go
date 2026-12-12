package main

// Simulated gateway for UI development and demonstrations (-demo): counters
// that move, animated node colours, an editable configuration and logs.

import (
	"context"
	_ "embed"
	"encoding/json"
	"fmt"
	"math"
	"math/rand"
	"sync"
	"time"

	"github.com/godbus/dbus/v5"
)

//go:embed demo_config.json
var demoConfig string

type Demo struct {
	mu      sync.Mutex
	cfg     string
	gen     uint32
	start   time.Time
	changes chan uint32
	logCh   chan LogEntry
	logs    []LogEntry

	blackout      bool
	pattern       string
	patternUntil  time.Time // zero = until stopped
	identify      int
	identifyUntil time.Time

	// Radio change on trial (as the gateway: reverted unless confirmed)
	trialPrev     string
	trialUntil    time.Time
	trialFromCh   int
	trialFromRate string

	survey *demoSurvey // radio survey (demo_survey.go)
}

const demoTrial = 30 * time.Second

// radioOf extracts the channel / data rate / beacon of a configuration
func radioOf(cfg string) (ch int, rate string, beacon int) {
	var c struct {
		Radio struct {
			Channel int    `json:"channel"`
			Rate    string `json:"data_rate"`
			Beacon  *int   `json:"beacon_interval_ms"`
		} `json:"radio"`
	}
	json.Unmarshal([]byte(cfg), &c)
	beacon = 1000
	if c.Radio.Beacon != nil {
		beacon = *c.Radio.Beacon
	}
	return c.Radio.Channel, c.Radio.Rate, beacon
}

// trialExpire reverts an unconfirmed radio change (called with d.mu held)
func (d *Demo) trialExpire() {
	if d.trialPrev == "" || time.Now().Before(d.trialUntil) {
		return
	}
	d.revertLocked()
}

func (d *Demo) revertLocked() {
	d.cfg, d.trialPrev = d.trialPrev, ""
	d.gen++
	gen := d.gen
	go func() {
		d.log("WRN", "Radio: change not confirmed — back to the previous channel")
		select {
		case d.changes <- gen:
		default:
		}
	}()
}

func (d *Demo) ConfirmRadio() (bool, string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.trialExpire()
	if d.trialPrev == "" {
		return false, "no radio change awaiting confirmation", nil
	}
	d.trialPrev = ""
	go d.log("INF", "Radio: radio change kept and saved")
	return true, "radio change kept and saved", nil
}

func (d *Demo) RevertRadio() (bool, string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.trialPrev == "" {
		return false, "no radio change awaiting confirmation", nil
	}
	d.revertLocked()
	return true, "reverting the radio change", nil
}

var demoPatterns = map[string]bool{"off": true, "": true, "white": true, "red": true, "green": true,
	"blue": true, "rainbow": true, "chase": true, "address": true}

func (d *Demo) overrides() (blackout bool, pattern string, pLeft interface{}, identify int, iLeft int) {
	d.mu.Lock()
	defer d.mu.Unlock()
	now := time.Now()
	if d.identify != 0 && now.After(d.identifyUntil) {
		d.identify = 0
	}
	if d.pattern != "off" && !d.patternUntil.IsZero() && now.After(d.patternUntil) {
		d.pattern = "off"
	}
	if d.pattern == "" {
		d.pattern = "off"
	}
	if d.pattern != "off" && !d.patternUntil.IsZero() {
		pLeft = int(time.Until(d.patternUntil).Seconds()) + 1
	}
	if d.identify != 0 {
		iLeft = int(time.Until(d.identifyUntil).Seconds()) + 1
	}
	return d.blackout, d.pattern, pLeft, d.identify, iLeft
}

// HostInfo simulates a Raspberry Pi 3 (see hostInfo)
func (d *Demo) HostInfo() HostInfo {
	t := time.Since(d.start).Seconds()
	temp := 47.5 + 2*math.Sin(t/20)
	return HostInfo{Hostname: "rpi3b", Model: "Raspberry Pi 3 Model B Rev 1.2",
		UptimeS: 3*86400 + 5*3600 + int64(t), Load1: 0.42 + 0.1*math.Sin(t/7), CPUs: 4, TempC: &temp,
		MemTotalM: 906, MemAvailM: 702, Addresses: []string{"eth0 192.168.40.139"}}
}

func (d *Demo) Identify(address uint8, seconds uint32) error {
	d.mu.Lock()
	d.identify, d.identifyUntil = int(address), time.Now().Add(time.Duration(seconds)*time.Second)
	if seconds == 0 {
		d.identify = 0
	}
	d.mu.Unlock()
	if seconds == 0 {
		d.log("INF", "Identify stopped")
	} else {
		d.log("INF", fmt.Sprintf("Identify node %d for %d s", address, seconds))
	}
	return nil
}

func (d *Demo) SetBlackout(on bool) error {
	d.mu.Lock()
	d.blackout = on
	d.mu.Unlock()
	d.log("WRN", fmt.Sprintf("Blackout %v", on))
	return nil
}

func (d *Demo) SetTestPattern(name string, seconds uint32) error {
	if !demoPatterns[name] {
		return dbus.Error{Name: gwIface + ".Error.UnknownPattern",
			Body: []interface{}{"unknown pattern '" + name + "'"}}
	}
	d.mu.Lock()
	d.pattern, d.patternUntil = name, time.Time{}
	if seconds > 0 {
		d.patternUntil = time.Now().Add(time.Duration(seconds) * time.Second)
	}
	d.mu.Unlock()
	d.log("WRN", "Test pattern '"+name+"'")
	return nil
}

func NewDemo() *Demo {
	d := &Demo{cfg: demoConfig, start: time.Now(), changes: make(chan uint32, 8), logCh: make(chan LogEntry, 64)}
	d.log("INF", "orchgateway v1.8.1 starting (demo)")
	d.log("INF", "Radio OK — chip=nRF24L01+ channel=76 rate=250kbps pa=low")
	d.log("INF", "Gateway running — 60 node(s), 4 universe(s).")
	go func() {
		for range time.Tick(7 * time.Second) {
			d.log("INF", fmt.Sprintf("TX bursts : %d (avg 123.0 pkt, avg 175.3 ms)", 40+time.Now().Second()%20))
		}
	}()
	return d
}

func (d *Demo) log(level, msg string) {
	e := LogEntry{Time: time.Now().UnixMilli(), Level: level, Msg: msg}
	d.mu.Lock()
	d.logs = append(d.logs, e)
	d.mu.Unlock()
	select {
	case d.logCh <- e:
	default:
	}
}

type demoCfg struct {
	Radio struct {
		Channel int    `json:"channel"`
		Rate    string `json:"data_rate"`
		PA      string `json:"pa_level"`
		Repeat  int    `json:"repeat_count"`
		Sync    int    `json:"sync_count"`
		Poll    int    `json:"poll_interval_ms"`
		Idle    *int   `json:"poll_idle_ms"`
		HomeCh  *int   `json:"home_channel"`
		HomeRt  string `json:"home_data_rate"`
		Beacon  *int   `json:"beacon_interval_ms"`
	} `json:"radio"`
	Universes []struct {
		ID   int    `json:"id"`
		Name string `json:"name"`
	} `json:"universes"`
	Nodes []struct {
		Name     string `json:"name"`
		Address  int    `json:"address"`
		NumLeds  int    `json:"num_leds"`
		Universe int    `json:"universe_id"`
		DmxStart int    `json:"dmx_start"`
		Poll     *bool  `json:"poll"`
	} `json:"nodes"`
}

func (d *Demo) parsed() demoCfg {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.trialExpire()
	var c demoCfg
	json.Unmarshal([]byte(d.cfg), &c)
	return c
}

func (d *Demo) trialStatus() interface{} {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.trialPrev == "" {
		return nil
	}
	return map[string]interface{}{"remaining_ms": time.Until(d.trialUntil).Milliseconds(),
		"from_channel": d.trialFromCh, "from_data_rate": d.trialFromRate, "reverting": false}
}

func (d *Demo) Status() (json.RawMessage, error) {
	c := d.parsed()
	up := time.Since(d.start).Seconds()
	univs := []map[string]interface{}{}
	for i, u := range c.Universes {
		n := 0
		for _, nd := range c.Nodes {
			if nd.Universe == u.ID {
				n++
			}
		}
		univs = append(univs, map[string]interface{}{
			"id": u.ID, "name": u.Name, "nodes": n, "receiver": true, "active": i < 4,
			"source": "QLC+", "source_ip": "192.168.40.51", "packets": int(up * 44), "last_rx_ms_ago": 12,
		})
	}
	wave := 0.5 + 0.5*math.Sin(up/6)
	idle := 300
	if c.Radio.Idle != nil {
		idle = *c.Radio.Idle
	}
	polls := 0
	if c.Radio.Poll > 0 {
		polls = int(up * 1000 / float64(c.Radio.Poll) / 3) // only while the DMX is still
	}
	st := map[string]interface{}{
		"version": "1.13.0", "uptime_s": int(up), "dry_run": false,
		"config_path": "/etc/orchgateway.json", "config_generation": d.gen,
		"radio": map[string]interface{}{"chip": "nRF24L01+", "channel": c.Radio.Channel,
			"data_rate": c.Radio.Rate, "pa_level": c.Radio.PA, "repeat_count": c.Radio.Repeat, "sync_count": c.Radio.Sync,
			"poll_interval_ms": c.Radio.Poll, "poll_idle_ms": idle,
			"home_channel": orInt(c.Radio.HomeCh, 76), "home_data_rate": orStr(c.Radio.HomeRt, "1mbps"),
			"beacon_interval_ms": orInt(c.Radio.Beacon, 1000), "trial": d.trialStatus(),
			"survey_running": d.surveyRunning()},
		"num_nodes": len(c.Nodes), "sacn_timeout_ms": 2000,
		"override": d.overrideStatus(),
		"counters": map[string]interface{}{
			"sacn_rx": int(up * 176), "sacn_skipped": 0, "sacn_timeouts": 0,
			"radio_tx": int(up * 300), "radio_tx_failed": 0, "radio_refresh": int(up * 4),
			"radio_sync": int(up * 5), "bursts": int(up * 5),
			"burst_packets": int(up * (400 + 200*wave)), "burst_time_us": int(up * (500000 + 250000*wave)),
			"latency_samples": int(up * 300), "latency_total_us": int(up * 300 * (60000 + 30000*wave)),
			"poll_sent": polls, "poll_ok": polls * 58 / 60,
		},
		"universes": univs,
	}
	b, err := json.Marshal(st)
	return b, err
}

func hsv(h float64) (int, int, int) {
	h = math.Mod(h, 1) * 6
	x := 1 - math.Abs(math.Mod(h, 2)-1)
	var r, g, b float64
	switch int(h) {
	case 0:
		r, g = 1, x
	case 1:
		r, g = x, 1
	case 2:
		g, b = 1, x
	case 3:
		g, b = x, 1
	case 4:
		r, b = x, 1
	default:
		r, b = 1, x
	}
	return int(r * 255), int(g * 255), int(b * 255)
}

func (d *Demo) Nodes() (json.RawMessage, error) {
	c := d.parsed()
	t := time.Since(d.start).Seconds()
	blackout, pattern, _, identify, _ := d.overrides()
	out := []map[string]interface{}{}
	for i, n := range c.Nodes {
		rgb := ""
		lit := math.Sin(t*1.5-float64(i)*0.35) > -0.2
		over := true
		for l := 0; l < n.NumLeds; l++ {
			r, g, b := 0, 0, 0
			switch {
			case identify == n.Address:
				if int(t*4)%2 == 0 {
					r, g, b = 255, 255, 255
				}
			case blackout:
			case pattern == "white":
				r, g, b = 255, 255, 255
			case pattern == "red":
				r = 255
			case pattern == "green":
				g = 255
			case pattern == "blue":
				b = 255
			case pattern == "rainbow":
				r, g, b = hsv(t/8 + float64(i)/float64(len(c.Nodes)))
			case pattern == "chase":
				if int(t*5)%len(c.Nodes) == i {
					r, g, b = 255, 255, 255
				}
			case pattern == "address":
				if l < 6 && (n.Address>>l)&1 == 1 {
					g = 255
				} else if l < 6 {
					r = 40
				}
			default:
				over = false
				if lit {
					r, g, b = hsv(t/8 + float64(i)/60 + float64(l)/40)
				}
			}
			rgb += fmt.Sprintf("%02x%02x%02x", r, g, b)
		}
		out = append(out, map[string]interface{}{
			"address": n.Address, "name": n.Name, "universe_id": n.Universe, "dmx_start": n.DmxStart,
			"num_leds": n.NumLeds, "active": true, "rgb": rgb, "last_tx_ms_ago": 40, "overridden": over,
			"poll":   n.Poll == nil || *n.Poll,
			"uplink": demoUplink(c.Radio.Poll, n.Address, i, len(c.Nodes), t, n.Poll != nil && !*n.Poll),
		})
	}
	return json.Marshal(out)
}

func orInt(p *int, def int) int {
	if p == nil {
		return def
	}
	return *p
}

func orStr(s, def string) string {
	if s == "" {
		return def
	}
	return s
}

// demoUplink simulates the presence polls: two nodes of the rig never answer
func demoUplink(pollMs, addr, i, count int, t float64, off bool) interface{} {
	if pollMs <= 0 || off {
		return nil
	}
	round := float64(pollMs*count) / 1000 * 3 // seconds per full round, DMX still 1/3 of the time
	polls := int(t/round) + 1
	if addr == 23 || addr == 47 {
		return map[string]interface{}{"polls": polls + 1, "replies": 0, "miss_streak": polls + 1,
			"presence": "absent", "seen_ms_ago": nil}
	}
	seen := int(math.Mod(t+float64(i)*round/float64(count), round) * 1000)
	return map[string]interface{}{"polls": polls, "replies": polls, "miss_streak": 0, "presence": "present",
		"firmware": "2.8", "seen_ms_ago": seen, "loss_pct": float64(i%4) * 0.1, "rx_frames": int(t * 30),
		"lost_frames": i % 4, "rtt_us": 1880, "react_us": 304}
}

func (d *Demo) overrideStatus() map[string]interface{} {
	blackout, pattern, pLeft, identify, iLeft := d.overrides()
	return map[string]interface{}{"blackout": blackout, "pattern": pattern, "pattern_remaining_s": pLeft,
		"identify": identify, "identify_remaining_s": iLeft}
}

func (d *Demo) Config() (string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.cfg, nil
}

func (d *Demo) Validate(cfg string) ([]string, error) {
	var v map[string]interface{}
	if err := json.Unmarshal([]byte(cfg), &v); err != nil {
		return []string{"JSON syntax error: " + err.Error()}, nil
	}
	return []string{}, nil
}

func (d *Demo) Apply(cfg string) (bool, []string, error) {
	if p, _ := d.Validate(cfg); len(p) > 0 {
		return false, p, nil
	}
	if d.surveyRunning() {
		return false, []string{"a radio survey is running: wait for it or cancel it"}, nil
	}
	d.mu.Lock()
	d.trialExpire()
	if d.trialPrev != "" {
		d.mu.Unlock()
		return false, []string{"a radio channel change is awaiting confirmation: keep or revert it first"}, nil
	}
	msg := "applied (demo)"
	och, orate, obeacon := radioOf(d.cfg)
	nch, nrate, nbeacon := radioOf(cfg)
	if obeacon > 0 && nbeacon > 0 && (och != nch || orate != nrate) {
		d.trialPrev, d.trialUntil = d.cfg, time.Now().Add(demoTrial)
		d.trialFromCh, d.trialFromRate = och, orate
		msg += " — radio change on trial: keep it within 30 s or it is reverted"
	}
	d.cfg = cfg
	d.gen++
	gen := d.gen
	d.mu.Unlock()
	d.log("INF", "Configuration applied (demo): "+msg)
	select {
	case d.changes <- gen:
	default:
	}
	return true, []string{msg}, nil
}

// ScanChannels: a Wi-Fi access point on channel 6 (nRF 22-42), a weaker
// one on channel 11 (47-67), and random noise
func (d *Demo) ScanChannels(durationMs uint32) (uint32, []uint16, error) {
	time.Sleep(time.Duration(durationMs) * time.Millisecond)
	sweeps := durationMs / 95
	hits := make([]uint16, 126)
	for ch := range hits {
		p := 0.01
		if ch >= 22 && ch <= 42 {
			p = 0.55 - math.Abs(float64(ch-32))*0.04
		} else if ch >= 47 && ch <= 67 {
			p = 0.25 - math.Abs(float64(ch-57))*0.02
		}
		for i := uint32(0); i < sweeps; i++ {
			if rand.Float64() < p {
				hits[ch]++
			}
		}
	}
	d.log("INF", fmt.Sprintf("Radio scan: %d ms, %d sweep(s)", durationMs, sweeps))
	return sweeps, hits, nil
}

func (d *Demo) Reload() (bool, []string, error) { return true, []string{"reloaded (demo)"}, nil }

func (d *Demo) ConfigChanges() <-chan uint32 { return d.changes }

func (d *Demo) Recent(ctx context.Context, lines int) ([]LogEntry, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return append([]LogEntry{}, d.logs...), nil
}

func (d *Demo) Follow(ctx context.Context, fn func(LogEntry)) error {
	for {
		select {
		case <-ctx.Done():
			return nil
		case e := <-d.logCh:
			fn(e)
		}
	}
}
