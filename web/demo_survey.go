package main

// Simulated radio survey (-demo): the same document as the gateway's
// GetSurvey, from a simple link model (distance, PA level, data rate
// sensitivity, receiver overload, Wi-Fi on the channel), and the same
// ranking rules (gateway/src/survey.c).

import (
	"encoding/json"
	"fmt"
	"math"
	"math/rand"
	"time"
)

var (
	svRates  = []string{"250kbps", "1mbps", "2mbps"}
	svLevels = []string{"min", "low", "high", "max"}
	svAirUs  = []float64{1290, 362, 190}
	svSens   = []float64{-94, -85, -82} // nRF24L01+ sensitivity per data rate
	svTxDbm  = []float64{2, 8, 14, 20}  // PA+LNA module output per level
)

type svParams struct {
	Channels     []int    `json:"channels"`
	AutoChannels int      `json:"auto_channels"`
	Rates        []string `json:"data_rates"`
	Levels       []string `json:"pa_levels"`
	Packets      int      `json:"packets"`
	TargetPct    float64  `json:"target_pct"`
	MarginDb     int      `json:"margin_db"`
}

type svPoint struct {
	ch, rate, level int
	rx              []int // -1 = no reply
	rpd             []int
	worst, mean     float64
	strong          float64
	replied         int
}

type svSum struct {
	ch, rate, lo, hi, level, margin, repeat int
	usable, atLeast, meets, overload        bool
	worst, mean, latency                    float64
}

type demoSurvey struct {
	p        svParams
	state    string
	message  string
	start    time.Time
	base     demoCfg
	nodes    []int
	absent   []int
	hits     []int
	channels []int
	plan     [][3]int
	points   []*svPoint
	cancel   bool
	numNodes int
}

func svIndex(list []string, v string) int {
	for i, s := range list {
		if s == v {
			return i
		}
	}
	return -1
}

func (d *Demo) StartSurvey(params string) (bool, string, error) {
	p := svParams{AutoChannels: 4, Rates: svRates, Levels: svLevels, Packets: 200, TargetPct: 99, MarginDb: 12}
	if params != "" && params != "null" {
		if err := json.Unmarshal([]byte(params), &p); err != nil {
			return false, "parameters must be a JSON object", nil
		}
	}
	if p.Packets < 20 || p.Packets > 1000 {
		return false, "'packets': 20-1000", nil
	}
	if p.MarginDb < 0 || p.MarginDb > 18 {
		return false, "'margin_db': 0-18", nil
	}
	for _, r := range p.Rates {
		if svIndex(svRates, r) < 0 {
			return false, "'data_rates': unknown value", nil
		}
	}
	for _, l := range p.Levels {
		if svIndex(svLevels, l) < 0 {
			return false, "'pa_levels': unknown value", nil
		}
	}
	c := d.parsed()
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.survey != nil && (d.survey.state == "running" || d.survey.state == "starting") {
		return false, "a radio survey is already running", nil
	}
	if d.trialPrev != "" {
		return false, "a radio channel change is awaiting confirmation: keep or revert it first", nil
	}
	s := &demoSurvey{p: p, state: "running", message: "scanning the band", start: time.Now(), base: c,
		numNodes: len(c.Nodes)}
	for _, n := range c.Nodes {
		if n.Poll != nil && !*n.Poll {
			continue
		}
		if n.Address == 23 || n.Address == 47 {
			s.absent = append(s.absent, n.Address)
			continue
		}
		s.nodes = append(s.nodes, n.Address)
	}
	d.survey = s
	go d.runSurvey(s)
	go d.log("INF", "Radio survey requested")
	return true, "radio survey started", nil
}

func (d *Demo) CancelSurvey() (bool, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.survey == nil || d.survey.state != "running" {
		return false, nil
	}
	d.survey.cancel = true
	return true, nil
}

func (d *Demo) GetSurvey() (json.RawMessage, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.survey == nil {
		return json.RawMessage(`{"state":"idle"}`), nil
	}
	return d.survey.doc(), nil
}

func (d *Demo) surveyRunning() bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.survey != nil && d.survey.state == "running"
}

// noise per channel as the demo scan: Wi-Fi 6 and 11 busy
func svHits(ch int) float64 {
	switch {
	case ch >= 22 && ch <= 42:
		return 0.55 - math.Abs(float64(ch-32))*0.04
	case ch >= 47 && ch <= 67:
		return 0.25 - math.Abs(float64(ch-57))*0.02
	}
	return 0.01
}

func (d *Demo) runSurvey(s *demoSurvey) {
	time.Sleep(1500 * time.Millisecond)
	d.mu.Lock()
	s.hits = make([]int, 84)
	for c := range s.hits {
		for i := 0; i < 20; i++ {
			if rand.Float64() < svHits(c) {
				s.hits[c]++
			}
		}
	}
	s.pickChannels()
	for _, ch := range s.channels {
		for _, r := range s.p.Rates {
			ri := svIndex(svRates, r)
			if ri == 2 && ch >= 83 {
				continue
			}
			for l := 3; l >= 0; l-- {
				if svIndex(s.p.Levels, svLevels[l]) >= 0 {
					s.plan = append(s.plan, [3]int{ch, ri, l})
				}
			}
		}
	}
	d.mu.Unlock()

	for _, pt := range s.plan {
		d.mu.Lock()
		if s.cancel {
			s.state = "cancelled"
			s.message = fmt.Sprintf("cancelled after %d of %d point(s)", len(s.points), len(s.plan))
			d.mu.Unlock()
			break
		}
		s.message = fmt.Sprintf("channel %d, %s, PA %s", pt[0], svRates[pt[1]], svLevels[pt[2]])
		d.mu.Unlock()
		time.Sleep(time.Duration(150+50*pt[1]) * time.Millisecond)
		m := s.measure(pt[0], pt[1], pt[2])
		d.mu.Lock()
		s.points = append(s.points, m)
		d.mu.Unlock()
	}
	d.mu.Lock()
	if s.state == "running" {
		s.state = "done"
		s.message = fmt.Sprintf("%d point(s) measured in %.1f s", len(s.points), time.Since(s.start).Seconds())
	}
	msg := s.message
	st := s.state
	d.mu.Unlock()
	d.log("INF", "Radio survey "+st+": "+msg)
}

func (s *demoSurvey) noise(c int) int {
	if s.hits == nil || c < 0 || c >= len(s.hits) {
		return 0
	}
	n := 2 * s.hits[c]
	if c > 0 {
		n += s.hits[c-1]
	}
	if c+1 < len(s.hits) {
		n += s.hits[c+1]
	}
	return n
}

func (s *demoSurvey) pickChannels() {
	if len(s.p.Channels) > 0 {
		s.channels = s.p.Channels
		return
	}
	s.channels = []int{s.base.Radio.Channel}
	abs := func(x int) int {
		if x < 0 {
			return -x
		}
		return x
	}
	for len(s.channels) < s.p.AutoChannels {
		best, bk := -1, [3]int{}
		for c := 0; c < 83; c++ {
			dist := 1000
			for _, o := range s.channels {
				if abs(c-o) < dist {
					dist = abs(c - o)
				}
			}
			if dist < 5 {
				continue
			}
			wifi := 0
			if abs(c-12) <= 8 || abs(c-37) <= 8 || abs(c-62) <= 8 {
				wifi = 1
			}
			k := [3]int{s.noise(c), wifi, -dist}
			if best < 0 || k[0] < bk[0] || (k[0] == bk[0] && (k[1] < bk[1] || (k[1] == bk[1] && k[2] < bk[2]))) {
				best, bk = c, k
			}
		}
		if best < 0 {
			break
		}
		s.channels = append(s.channels, best)
	}
}

// measure: free-space loss over a node distance of 6-45 m plus 12 dB (walls, people), overload above
// -25 dBm at the node, Wi-Fi on the channel costs a few dB
func (s *demoSurvey) measure(ch, rate, level int) *svPoint {
	n := len(s.nodes)
	pt := &svPoint{ch: ch, rate: rate, level: level, rx: make([]int, n), rpd: make([]int, n)}
	sum, strong := 0.0, 0.0
	pt.worst = 100
	for i, a := range s.nodes {
		dist := 6 + float64((a*37)%40)
		rx := svTxDbm[level] - 40 - 20*math.Log10(dist) - 12 - svHits(ch)*20 + rand.NormFloat64()*1.5
		margin := rx - svSens[rate]
		pdr := 1 / (1 + math.Exp(-(margin-3)/1.2))
		if rx > -25 {
			pdr *= math.Max(0.05, 1-(rx+25)*0.15)
		}
		got := 0
		for k := 0; k < s.p.Packets; k++ {
			if rand.Float64() < pdr {
				got++
			}
		}
		if rand.Float64() > math.Min(1, pdr*1.5+0.3) { // the reply was lost too
			pt.rx[i] = -1
		} else {
			pt.rx[i] = got
			pt.replied++
			if rx > -64 {
				pt.rpd[i] = got
				if got > 0 {
					strong += 100
				}
			}
		}
		pct := 0.0
		if pt.rx[i] >= 0 {
			pct = 100 * float64(got) / float64(s.p.Packets)
		}
		pt.worst = math.Min(pt.worst, pct)
		sum += pct
	}
	if n > 0 {
		pt.mean = sum / float64(n)
	}
	if pt.replied > 0 {
		pt.strong = strong / float64(pt.replied)
	}
	return pt
}

func (s *demoSurvey) find(ch, rate, level int) *svPoint {
	for _, p := range s.points {
		if p.ch == ch && p.rate == rate && p.level == level {
			return p
		}
	}
	return nil
}

func (s *demoSurvey) pass(p *svPoint) bool {
	return p != nil && p.replied == len(s.nodes) && p.worst >= s.p.TargetPct
}

func (s *demoSurvey) summarize(ch, rate int) svSum {
	sm := svSum{ch: ch, rate: rate, lo: -1, hi: -1, level: -1}
	bestLen := 0
	for l := 0; l < 4; l++ {
		if !s.pass(s.find(ch, rate, l)) {
			continue
		}
		h := l
		for h+1 < 4 && s.pass(s.find(ch, rate, h+1)) {
			h++
		}
		if h-l+1 >= bestLen {
			bestLen, sm.lo, sm.hi = h-l+1, l, h
		}
		l = h
	}
	if sm.lo < 0 {
		for l := 0; l < 4; l++ {
			if p := s.find(ch, rate, l); p != nil && (sm.level < 0 || p.worst > sm.worst) {
				sm.level, sm.worst, sm.mean = l, p.worst, p.mean
			}
		}
		return sm
	}
	sm.usable = true
	steps := (s.p.MarginDb + 5) / 6
	sm.level = sm.hi
	if sm.lo+steps < sm.hi {
		sm.level = sm.lo + steps
	}
	sm.margin = (sm.level - sm.lo) * 6
	sm.atLeast = sm.lo == 0
	sm.meets = sm.margin >= s.p.MarginDb
	for l := sm.hi + 1; l < 4; l++ {
		if p := s.find(ch, rate, l); p != nil && !s.pass(p) {
			sm.overload = true
		}
	}
	p := s.find(ch, rate, sm.level)
	sm.worst, sm.mean = p.worst, p.mean
	loss := math.Max(1-sm.worst/100, 1/float64(s.p.Packets))
	for sm.repeat < 3 && math.Pow(loss, float64(1+sm.repeat)) > 1e-3 {
		sm.repeat++
	}
	sync := s.base.Radio.Sync
	sm.latency = (float64(s.numNodes)*float64(1+sm.repeat) + float64(sync)) * svAirUs[rate] / 1000
	return sm
}

func (s *demoSurvey) better(a, b svSum) bool {
	if a.meets != b.meets {
		return a.meets
	}
	if a.meets && a.rate != b.rate {
		return a.rate > b.rate
	}
	if a.margin != b.margin {
		return a.margin > b.margin
	}
	if a.rate != b.rate {
		return a.rate > b.rate
	}
	if na, nb := s.noise(a.ch), s.noise(b.ch); na != nb {
		return na < nb
	}
	if a.ch == s.base.Radio.Channel {
		return true
	}
	if b.ch == s.base.Radio.Channel {
		return false
	}
	return a.mean > b.mean
}

func r1(x float64) float64 { return math.Round(x*10) / 10 }

func (sm svSum) json() map[string]interface{} {
	o := map[string]interface{}{"channel": sm.ch, "data_rate": svRates[sm.rate], "usable": sm.usable,
		"pa_level": nil, "worst_pct": r1(sm.worst), "mean_pct": r1(sm.mean)}
	if sm.level >= 0 {
		o["pa_level"] = svLevels[sm.level]
	}
	if sm.usable {
		o["lowest_level"], o["highest_level"] = svLevels[sm.lo], svLevels[sm.hi]
		o["margin_db"], o["margin_at_least"], o["meets_margin"] = sm.margin, sm.atLeast, sm.meets
		o["overload"], o["repeat_count"], o["full_update_ms"] = sm.overload, sm.repeat, r1(sm.latency)
	}
	return o
}

// doc: called with d.mu held
func (s *demoSurvey) doc() json.RawMessage {
	pa := s.base.Radio.PA
	if pa == "" {
		pa = "max"
	}
	rate := s.base.Radio.Rate
	if rate == "" {
		rate = "1mbps"
	}
	root := map[string]interface{}{
		"state": s.state, "message": s.message, "elapsed_ms": time.Since(s.start).Milliseconds(),
		"progress": map[string]int{"done": len(s.points), "total": len(s.plan)},
		"params":   map[string]interface{}{"packets": s.p.Packets, "target_pct": s.p.TargetPct, "margin_db": s.p.MarginDb},
		"base": map[string]interface{}{"channel": s.base.Radio.Channel, "data_rate": rate, "pa_level": pa,
			"repeat_count": s.base.Radio.Repeat},
		"nodes": s.nodes, "absent": s.absent, "old_firmware": []int{}, "channels": s.channels,
	}
	if root["absent"] == nil || len(s.absent) == 0 {
		root["absent"] = []int{}
	}
	hits := make([]int, 84)
	copy(hits, s.hits)
	root["scan"] = map[string]interface{}{"sweeps": 20, "hits": hits}
	pts := []interface{}{}
	for _, p := range s.points {
		nodes := make([]interface{}, len(s.nodes))
		for i, a := range s.nodes {
			if p.rx[i] < 0 {
				nodes[i] = map[string]interface{}{"address": a, "rx": nil}
			} else {
				nodes[i] = map[string]interface{}{"address": a, "rx": p.rx[i], "rpd": p.rpd[i]}
			}
		}
		pts = append(pts, map[string]interface{}{"channel": p.ch, "data_rate": svRates[p.rate],
			"pa_level": svLevels[p.level], "sent": s.p.Packets, "worst_pct": r1(p.worst), "mean_pct": r1(p.mean),
			"strong_pct": r1(p.strong), "replied": p.replied, "pass": s.pass(p), "nodes": nodes})
	}
	root["points"] = pts
	if s.state == "done" || s.state == "cancelled" {
		sums := []interface{}{}
		var best *svSum
		for _, ch := range s.channels {
			for r := 0; r < 3; r++ {
				any := false
				for l := 0; l < 4; l++ {
					any = any || s.find(ch, r, l) != nil
				}
				if !any {
					continue
				}
				sm := s.summarize(ch, r)
				sums = append(sums, sm.json())
				if sm.usable && (best == nil || s.better(sm, *best)) {
					b := sm
					best = &b
				}
			}
		}
		root["summary"] = sums
		root["recommendation"] = nil
		if best != nil {
			rec := best.json()
			switch {
			case best.meets:
				rec["reason"] = fmt.Sprintf("fastest data rate keeping %d dB of margin on the weakest node", s.p.MarginDb)
			case best.atLeast:
				rec["reason"] = fmt.Sprintf("headroom only provable to %d dB: every node already hears the lowest PA level", best.margin)
			default:
				rec["reason"] = fmt.Sprintf("no setting keeps %d dB of margin: the one with the most headroom (%d dB)", s.p.MarginDb, best.margin)
			}
			root["recommendation"] = rec
		}
	}
	b, _ := json.Marshal(root)
	return b
}
