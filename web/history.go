package main

// Configuration history: every configuration the gateway runs is kept in
// the state directory (one JSON file per version, newest maxHistory), so a
// previous one can be compared or restored.

import (
	"encoding/json"
	"fmt"
	"log"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const (
	maxHistory  = 50
	noteTimeout = 10 * time.Second // a source note applies to a change this recent
)

type HistoryEntry struct {
	ID         int64  `json:"id"` // unix milliseconds
	Time       string `json:"time"`
	Source     string `json:"source"`
	Generation uint32 `json:"generation"`
	Config     string `json:"config,omitempty"`
}

type HistorySummary struct {
	HistoryEntry
	Nodes     int    `json:"nodes"`
	Universes int    `json:"universes"`
	Channel   int    `json:"channel"`
	DataRate  string `json:"data_rate"`
	Bytes     int    `json:"bytes"`
	Current   bool   `json:"current"`
}

type History struct {
	dir string
	gw  GatewayClient

	mu       sync.Mutex
	entries  []HistoryEntry // oldest first
	note     string
	noteTime time.Time
}

func NewHistory(dir string, gw GatewayClient) *History {
	h := &History{dir: dir, gw: gw}
	if err := os.MkdirAll(dir, 0o750); err != nil {
		log.Printf("history: %v", err)
	}
	files, _ := filepath.Glob(filepath.Join(dir, "*.json"))
	for _, f := range files {
		data, err := os.ReadFile(f)
		var e HistoryEntry
		if err == nil && json.Unmarshal(data, &e) == nil && e.ID != 0 {
			h.entries = append(h.entries, e)
		}
	}
	sort.Slice(h.entries, func(i, j int) bool { return h.entries[i].ID < h.entries[j].ID })
	return h
}

// Note sets where the next configuration change comes from (web apply,
// restore); changes without a recent note are reported as external.
func (h *History) Note(source string) {
	h.mu.Lock()
	h.note, h.noteTime = source, time.Now()
	h.mu.Unlock()
}

// Capture records the running configuration if it differs from the newest
// entry. Called at startup and on every ConfigChanged signal.
func (h *History) Capture(gen uint32, fallback string) {
	cfg, err := h.gw.Config()
	if err != nil {
		return
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	if n := len(h.entries); n > 0 && h.entries[n-1].Config == cfg {
		return
	}
	source := fallback
	if h.note != "" && time.Since(h.noteTime) < noteTimeout {
		source = h.note
	}
	h.note = ""

	now := time.Now()
	id := now.UnixMilli()
	if n := len(h.entries); n > 0 && id <= h.entries[n-1].ID {
		id = h.entries[n-1].ID + 1
	}
	e := HistoryEntry{ID: id, Time: now.Format(time.RFC3339), Source: source, Generation: gen, Config: cfg}
	if err := h.save(e); err != nil {
		log.Printf("history: %v", err)
		return
	}
	h.entries = append(h.entries, e)
	for len(h.entries) > maxHistory {
		os.Remove(h.path(h.entries[0].ID))
		h.entries = h.entries[1:]
	}
}

func (h *History) path(id int64) string {
	return filepath.Join(h.dir, fmt.Sprintf("%d.json", id))
}

func (h *History) save(e HistoryEntry) error {
	data, err := json.Marshal(e)
	if err != nil {
		return err
	}
	tmp := h.path(e.ID) + ".tmp"
	if err := os.WriteFile(tmp, data, 0o640); err != nil {
		return err
	}
	return os.Rename(tmp, h.path(e.ID))
}

// List returns summaries, newest first.
func (h *History) List() []HistorySummary {
	h.mu.Lock()
	defer h.mu.Unlock()
	out := make([]HistorySummary, 0, len(h.entries))
	for i := len(h.entries) - 1; i >= 0; i-- {
		e := h.entries[i]
		s := HistorySummary{HistoryEntry: e, Bytes: len(e.Config), Current: i == len(h.entries)-1}
		s.Config = ""
		var c struct {
			Radio struct {
				Channel  int    `json:"channel"`
				DataRate string `json:"data_rate"`
			} `json:"radio"`
			Universes []json.RawMessage `json:"universes"`
			Nodes     []json.RawMessage `json:"nodes"`
		}
		if json.Unmarshal([]byte(e.Config), &c) == nil {
			s.Nodes, s.Universes = len(c.Nodes), len(c.Universes)
			s.Channel, s.DataRate = c.Radio.Channel, c.Radio.DataRate
		}
		out = append(out, s)
	}
	return out
}

func (h *History) Get(id int64) (HistoryEntry, bool) {
	h.mu.Lock()
	defer h.mu.Unlock()
	for _, e := range h.entries {
		if e.ID == id {
			return e, true
		}
	}
	return HistoryEntry{}, false
}

// sourceLabel: "web · 192.168.1.10"
func sourceLabel(what, ip string) string {
	return strings.TrimSpace(what + " · " + ip)
}
