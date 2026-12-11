package main

// Live updates pushed to browsers with Server-Sent Events. One poller
// queries the gateway while at least one client is connected.

import (
	"encoding/json"
	"sync"
	"time"
)

const (
	statusPeriod = 1 * time.Second
	nodesPeriod  = 250 * time.Millisecond
)

type Event struct {
	Name string
	Data []byte
}

type Hub struct {
	gw      GatewayClient
	mu      sync.Mutex
	clients map[chan Event]struct{}
	wake    chan struct{}
}

func NewHub(gw GatewayClient) *Hub {
	h := &Hub{gw: gw, clients: map[chan Event]struct{}{}, wake: make(chan struct{}, 1)}
	go h.run()
	return h
}

func (h *Hub) Subscribe() chan Event {
	ch := make(chan Event, 16)
	h.mu.Lock()
	h.clients[ch] = struct{}{}
	h.mu.Unlock()
	select {
	case h.wake <- struct{}{}:
	default:
	}
	return ch
}

func (h *Hub) Unsubscribe(ch chan Event) {
	h.mu.Lock()
	delete(h.clients, ch)
	h.mu.Unlock()
}

func (h *Hub) count() int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.clients)
}

// broadcast drops the event for clients that are not keeping up
func (h *Hub) broadcast(name string, v interface{}) {
	data, err := json.Marshal(v)
	if err != nil {
		return
	}
	h.mu.Lock()
	for ch := range h.clients {
		select {
		case ch <- Event{name, data}:
		default:
		}
	}
	h.mu.Unlock()
}

type liveStatus struct {
	Online  bool            `json:"online"`
	Error   string          `json:"error,omitempty"`
	Gateway json.RawMessage `json:"gateway,omitempty"`
	Host    HostInfo        `json:"host"`
	Time    int64           `json:"t"`
}

func (h *Hub) pollStatus() {
	st := liveStatus{Host: ReadHostInfo(), Time: time.Now().UnixMilli()}
	if g, err := h.gw.Status(); err != nil {
		st.Error = err.Error()
	} else {
		st.Online, st.Gateway = true, g
	}
	h.broadcast("status", st)
}

func (h *Hub) run() {
	statusTick := time.NewTicker(statusPeriod)
	nodesTick := time.NewTicker(nodesPeriod)
	defer statusTick.Stop()
	defer nodesTick.Stop()
	for {
		select {
		case <-h.wake:
			h.pollStatus() // new client: immediate first status
		case <-statusTick.C:
			if h.count() > 0 {
				h.pollStatus()
			}
		case <-nodesTick.C:
			if h.count() > 0 {
				if n, err := h.gw.Nodes(); err == nil {
					h.broadcast("nodes", n)
				}
			}
		case gen := <-h.gw.ConfigChanges():
			h.broadcast("config", map[string]uint32{"generation": gen})
		}
	}
}
