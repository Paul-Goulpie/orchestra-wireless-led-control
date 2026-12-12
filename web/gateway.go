package main

// D-Bus client of the orchgateway control interface (org.orchestra.Gateway1).

import (
	"context"
	"encoding/json"
	"fmt"
	"sync"
	"time"

	"github.com/godbus/dbus/v5"
)

const (
	gwBusName = "org.orchestra.Gateway1"
	gwPath    = "/org/orchestra/Gateway1"
	gwIface   = "org.orchestra.Gateway1"
)

// GatewayClient is implemented by the D-Bus client and by the demo
// simulator (-demo).
type GatewayClient interface {
	Status() (json.RawMessage, error)
	Nodes() (json.RawMessage, error)
	Config() (string, error)
	Validate(cfg string) ([]string, error)
	Apply(cfg string) (bool, []string, error)
	Reload() (bool, []string, error)
	Identify(address uint8, seconds uint32) error
	SetBlackout(on bool) error
	SetTestPattern(name string, seconds uint32) error
	ScanChannels(durationMs uint32) (uint32, []uint16, error)
	ConfirmRadio() (bool, string, error)
	RevertRadio() (bool, string, error)
	StartSurvey(params string) (bool, string, error)
	GetSurvey() (json.RawMessage, error)
	CancelSurvey() (bool, error)
	ConfigChanges() <-chan uint32
}

// Gateway wraps the system bus connection. A lost connection is re-opened
// on the next call.
type Gateway struct {
	mu   sync.Mutex
	conn *dbus.Conn

	// ConfigChanged notifications (generation numbers)
	Changes chan uint32
}

func NewGateway() *Gateway {
	return &Gateway{Changes: make(chan uint32, 8)}
}

func (g *Gateway) object() (dbus.BusObject, error) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.conn != nil && g.conn.Connected() {
		return g.conn.Object(gwBusName, gwPath), nil
	}
	conn, err := dbus.ConnectSystemBus()
	if err != nil {
		return nil, fmt.Errorf("system bus: %w", err)
	}
	if err := conn.AddMatchSignal(dbus.WithMatchInterface(gwIface),
		dbus.WithMatchMember("ConfigChanged")); err != nil {
		conn.Close()
		return nil, fmt.Errorf("signal match: %w", err)
	}
	sigs := make(chan *dbus.Signal, 8)
	conn.Signal(sigs)
	go func() {
		for s := range sigs {
			if s.Name == gwIface+".ConfigChanged" && len(s.Body) == 1 {
				if gen, ok := s.Body[0].(uint32); ok {
					select {
					case g.Changes <- gen:
					default:
					}
				}
			}
		}
	}()
	g.conn = conn
	return conn.Object(gwBusName, gwPath), nil
}

func (g *Gateway) call(timeout time.Duration, method string, args []interface{}, out ...interface{}) error {
	obj, err := g.object()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	return obj.CallWithContext(ctx, gwIface+"."+method, 0, args...).Store(out...)
}

// Connect opens the bus connection early so that ConfigChanged signals are
// received even before the first call.
func (g *Gateway) Connect() error {
	_, err := g.object()
	return err
}

// json methods return the raw JSON document produced by the gateway
func (g *Gateway) jsonCall(method string) (json.RawMessage, error) {
	var s string
	if err := g.call(3*time.Second, method, nil, &s); err != nil {
		return nil, err
	}
	if !json.Valid([]byte(s)) {
		return nil, fmt.Errorf("%s: invalid JSON from the gateway", method)
	}
	return json.RawMessage(s), nil
}

func (g *Gateway) ConfigChanges() <-chan uint32 { return g.Changes }

func (g *Gateway) Status() (json.RawMessage, error) { return g.jsonCall("GetStatus") }
func (g *Gateway) Nodes() (json.RawMessage, error)  { return g.jsonCall("GetNodes") }

// Config returns the active configuration source text (kept verbatim)
func (g *Gateway) Config() (string, error) {
	var s string
	err := g.call(3*time.Second, "GetConfig", nil, &s)
	return s, err
}

func (g *Gateway) Validate(cfg string) ([]string, error) {
	var problems []string
	err := g.call(5*time.Second, "ValidateConfig", []interface{}{cfg}, &problems)
	return problems, err
}

// Apply validates, saves and applies; applying may re-initialize the radio
func (g *Gateway) Apply(cfg string) (bool, []string, error) {
	var ok bool
	var msgs []string
	err := g.call(15*time.Second, "ApplyConfig", []interface{}{cfg}, &ok, &msgs)
	return ok, msgs, err
}

func (g *Gateway) Identify(address uint8, seconds uint32) error {
	return g.call(3*time.Second, "Identify", []interface{}{address, seconds})
}

func (g *Gateway) SetBlackout(on bool) error {
	return g.call(3*time.Second, "SetBlackout", []interface{}{on})
}

func (g *Gateway) SetTestPattern(name string, seconds uint32) error {
	return g.call(3*time.Second, "SetTestPattern", []interface{}{name, seconds})
}

func (g *Gateway) ScanChannels(durationMs uint32) (sweeps uint32, hits []uint16, err error) {
	err = g.call(time.Duration(durationMs)*time.Millisecond+6*time.Second, "ScanChannels",
		[]interface{}{durationMs}, &sweeps, &hits)
	return
}

// ConfirmRadio keeps a radio channel change on trial (gateway >= 1.12).
func (g *Gateway) ConfirmRadio() (ok bool, msg string, err error) {
	err = g.call(5*time.Second, "ConfirmRadio", nil, &ok, &msg)
	return
}

// RevertRadio goes back to the previous channel now.
func (g *Gateway) RevertRadio() (ok bool, msg string, err error) {
	err = g.call(5*time.Second, "RevertRadio", nil, &ok, &msg)
	return
}

// StartSurvey starts a radio survey (gateway >= 1.13); params is JSON.
func (g *Gateway) StartSurvey(params string) (ok bool, msg string, err error) {
	err = g.call(5*time.Second, "StartSurvey", []interface{}{params}, &ok, &msg)
	return
}

// GetSurvey returns the progress / last result of the radio survey.
func (g *Gateway) GetSurvey() (json.RawMessage, error) {
	var s string
	if err := g.call(5*time.Second, "GetSurvey", nil, &s); err != nil {
		return nil, err
	}
	return json.RawMessage(s), nil
}

// CancelSurvey stops the running survey after the current point.
func (g *Gateway) CancelSurvey() (ok bool, err error) {
	err = g.call(5*time.Second, "CancelSurvey", nil, &ok)
	return
}

func (g *Gateway) Reload() (bool, []string, error) {
	var ok bool
	var msgs []string
	err := g.call(15*time.Second, "Reload", nil, &ok, &msgs)
	return ok, msgs, err
}
