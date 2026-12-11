package main

// HTTP API (JSON) and static UI.

import (
	"encoding/json"

	"github.com/godbus/dbus/v5"
	"fmt"
	"io"
	"io/fs"
	"log"
	"net/http"
	"strconv"
	"strings"
	"time"
)

const maxConfigBytes = 512 * 1024

type Server struct {
	gw    GatewayClient
	auth  *Auth
	hub   *Hub
	set   *Settings
	ui    fs.FS
	files http.Handler
	logs  LogSource
	mux   *http.ServeMux
}

func NewServer(gw GatewayClient, logs LogSource, auth *Auth, hub *Hub, set *Settings, ui fs.FS) *Server {
	s := &Server{gw: gw, logs: logs, auth: auth, hub: hub, set: set, ui: ui,
		files: http.FileServer(http.FS(ui)), mux: http.NewServeMux()}

	// Public
	s.mux.HandleFunc("/api/session", s.handleSession)
	s.mux.HandleFunc("/api/login", s.post(s.handleLogin))
	s.mux.HandleFunc("/api/setup", s.post(s.handleSetup))

	// Authenticated
	s.mux.HandleFunc("/api/logout", s.authed(s.post(s.handleLogout)))
	s.mux.HandleFunc("/api/password", s.authed(s.post(s.handlePassword)))
	s.mux.HandleFunc("/api/status", s.authed(s.handleStatus))
	s.mux.HandleFunc("/api/nodes", s.authed(s.handleNodes))
	s.mux.HandleFunc("/api/config", s.authed(s.handleConfig))
	s.mux.HandleFunc("/api/config/validate", s.authed(s.post(s.handleValidate)))
	s.mux.HandleFunc("/api/config/apply", s.authed(s.post(s.handleApply)))
	s.mux.HandleFunc("/api/config/reload", s.authed(s.post(s.handleReload)))
	s.mux.HandleFunc("/api/config/export", s.authed(s.handleExport))
	s.mux.HandleFunc("/api/identify", s.authed(s.post(s.handleIdentify)))
	s.mux.HandleFunc("/api/blackout", s.authed(s.post(s.handleBlackout)))
	s.mux.HandleFunc("/api/pattern", s.authed(s.post(s.handlePattern)))
	s.mux.HandleFunc("/api/logs", s.authed(s.handleLogs))
	s.mux.HandleFunc("/api/logs/stream", s.authed(s.handleLogStream))
	s.mux.HandleFunc("/api/live", s.authed(s.handleLive))
	s.mux.HandleFunc("/api/", func(w http.ResponseWriter, r *http.Request) {
		writeError(w, http.StatusNotFound, "unknown API endpoint")
	})

	s.mux.HandleFunc("/", s.handleUI)
	return s
}

func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("X-Frame-Options", "DENY")
	w.Header().Set("Referrer-Policy", "same-origin")
	s.mux.ServeHTTP(w, r)
}

// ---- helpers ----------------------------------------------------------------

func writeJSON(w http.ResponseWriter, code int, v interface{}) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, code int, msg string) {
	writeJSON(w, code, map[string]string{"error": msg})
}

func (s *Server) authed(h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !s.auth.Valid(r) {
			writeError(w, http.StatusUnauthorized, "authentication required")
			return
		}
		h(w, r)
	}
}

// post accepts POST only, with a JSON content type: a cross-site form
// cannot send one without a CORS preflight (CSRF protection, on top of
// the SameSite=Strict cookie).
func (s *Server) post(h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost {
			writeError(w, http.StatusMethodNotAllowed, "POST required")
			return
		}
		if !strings.HasPrefix(r.Header.Get("Content-Type"), "application/json") {
			writeError(w, http.StatusUnsupportedMediaType, "Content-Type must be application/json")
			return
		}
		r.Body = http.MaxBytesReader(w, r.Body, maxConfigBytes)
		h(w, r)
	}
}

func decode(r *http.Request, v interface{}) error {
	return json.NewDecoder(r.Body).Decode(v)
}

func gatewayError(w http.ResponseWriter, err error) {
	writeError(w, http.StatusBadGateway, "gateway unavailable: "+err.Error())
}

// ---- session ----------------------------------------------------------------

func (s *Server) handleSession(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]interface{}{
		"authenticated": s.auth.Valid(r),
		"setup_needed":  !s.set.PasswordSet(),
		"version":       version,
	})
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
	ip := clientIP(r)
	if s.auth.Blocked(ip) {
		writeError(w, http.StatusTooManyRequests, "too many failed attempts, wait a minute")
		return
	}
	var req struct{ Password string `json:"password"` }
	if decode(r, &req) != nil {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if !s.auth.CheckPassword(req.Password) {
		log.Printf("login failed from %s", ip)
		s.auth.fail(ip)
		writeError(w, http.StatusUnauthorized, "wrong password")
		return
	}
	log.Printf("login from %s", ip)
	s.auth.StartSession(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

// First start: the first visitor chooses the password
func (s *Server) handleSetup(w http.ResponseWriter, r *http.Request) {
	if s.set.PasswordSet() {
		writeError(w, http.StatusConflict, "password already set")
		return
	}
	var req struct{ Password string `json:"password"` }
	if decode(r, &req) != nil {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if len(req.Password) < minPasswordLen {
		writeError(w, http.StatusBadRequest, fmt.Sprintf("password must have at least %d characters", minPasswordLen))
		return
	}
	hash, err := HashPassword(req.Password)
	if err == nil {
		err = s.set.SetPasswordHash(hash)
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "cannot save the password: "+err.Error())
		return
	}
	log.Printf("password set from %s", clientIP(r))
	s.auth.StartSession(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
	s.auth.EndSession(w, r)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) handlePassword(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Current string `json:"current"`
		New     string `json:"new"`
	}
	if decode(r, &req) != nil {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if !s.auth.CheckPassword(req.Current) {
		s.auth.fail(clientIP(r))
		writeError(w, http.StatusForbidden, "current password is wrong")
		return
	}
	if len(req.New) < minPasswordLen {
		writeError(w, http.StatusBadRequest, fmt.Sprintf("password must have at least %d characters", minPasswordLen))
		return
	}
	hash, err := HashPassword(req.New)
	if err == nil {
		err = s.set.SetPasswordHash(hash)
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "cannot save the password: "+err.Error())
		return
	}
	log.Printf("password changed from %s", clientIP(r))
	s.auth.EndAllSessions()
	s.auth.StartSession(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

// ---- gateway ----------------------------------------------------------------

func (s *Server) handleStatus(w http.ResponseWriter, r *http.Request) {
	st, err := s.gw.Status()
	if err != nil {
		gatewayError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"gateway": st, "host": ReadHostInfo()})
}

func (s *Server) handleNodes(w http.ResponseWriter, r *http.Request) {
	n, err := s.gw.Nodes()
	if err != nil {
		gatewayError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, n)
}

func (s *Server) handleConfig(w http.ResponseWriter, r *http.Request) {
	cfg, err := s.gw.Config()
	if err != nil {
		gatewayError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]string{"text": cfg})
}

type configBody struct {
	Text string `json:"text"`
}

func readConfigBody(w http.ResponseWriter, r *http.Request) (string, bool) {
	var b configBody
	if err := decode(r, &b); err != nil {
		writeError(w, http.StatusBadRequest, "invalid request (configuration too large?)")
		return "", false
	}
	return b.Text, true
}

func (s *Server) handleValidate(w http.ResponseWriter, r *http.Request) {
	text, ok := readConfigBody(w, r)
	if !ok {
		return
	}
	problems, err := s.gw.Validate(text)
	if err != nil {
		gatewayError(w, err)
		return
	}
	if problems == nil {
		problems = []string{}
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"valid": len(problems) == 0, "problems": problems})
}

func (s *Server) handleApply(w http.ResponseWriter, r *http.Request) {
	text, ok := readConfigBody(w, r)
	if !ok {
		return
	}
	applied, msgs, err := s.gw.Apply(text)
	if err != nil {
		gatewayError(w, err)
		return
	}
	log.Printf("configuration apply from %s: applied=%v", clientIP(r), applied)
	if msgs == nil {
		msgs = []string{}
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"applied": applied, "messages": msgs})
}

func (s *Server) handleReload(w http.ResponseWriter, r *http.Request) {
	applied, msgs, err := s.gw.Reload()
	if err != nil {
		gatewayError(w, err)
		return
	}
	if msgs == nil {
		msgs = []string{}
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"applied": applied, "messages": msgs})
}

func (s *Server) handleExport(w http.ResponseWriter, r *http.Request) {
	cfg, err := s.gw.Config()
	if err != nil {
		gatewayError(w, err)
		return
	}
	name := "orchgateway-" + time.Now().Format("20060102-150405") + ".json"
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Content-Disposition", `attachment; filename="`+name+`"`)
	w.Header().Set("Cache-Control", "no-store")
	io.WriteString(w, cfg)
}

// ---- overrides --------------------------------------------------------------

// overrideError: a D-Bus error from the gateway (unknown node or pattern) is
// the caller's mistake; anything else means the gateway is unreachable
func overrideError(w http.ResponseWriter, err error) {
	if de, ok := err.(dbus.Error); ok && strings.HasPrefix(de.Name, gwIface+".Error.") {
		writeError(w, http.StatusBadRequest, de.Error())
		return
	}
	if de, ok := err.(*dbus.Error); ok && strings.HasPrefix(de.Name, gwIface+".Error.") {
		writeError(w, http.StatusBadRequest, de.Error())
		return
	}
	gatewayError(w, err)
}

func (s *Server) handleIdentify(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Address int `json:"address"`
		Seconds int `json:"seconds"`
	}
	if decode(r, &req) != nil || req.Address < 0 || req.Address > 255 || req.Seconds < 0 {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if err := s.gw.Identify(uint8(req.Address), uint32(req.Seconds)); err != nil {
		overrideError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) handleBlackout(w http.ResponseWriter, r *http.Request) {
	var req struct{ On bool `json:"on"` }
	if decode(r, &req) != nil {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if err := s.gw.SetBlackout(req.On); err != nil {
		overrideError(w, err)
		return
	}
	log.Printf("blackout %v from %s", req.On, clientIP(r))
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) handlePattern(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Name    string `json:"name"`
		Seconds int    `json:"seconds"`
	}
	if decode(r, &req) != nil || req.Seconds < 0 {
		writeError(w, http.StatusBadRequest, "invalid request")
		return
	}
	if err := s.gw.SetTestPattern(req.Name, uint32(req.Seconds)); err != nil {
		overrideError(w, err)
		return
	}
	log.Printf("test pattern %q from %s", req.Name, clientIP(r))
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

// ---- logs -------------------------------------------------------------------

func (s *Server) handleLogs(w http.ResponseWriter, r *http.Request) {
	n, _ := strconv.Atoi(r.URL.Query().Get("lines"))
	if n <= 0 || n > 5000 {
		n = 500
	}
	entries, err := s.logs.Recent(r.Context(), n)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "journalctl: "+err.Error())
		return
	}
	writeJSON(w, http.StatusOK, entries)
}

func sseStart(w http.ResponseWriter) (http.Flusher, bool) {
	fl, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "streaming unsupported")
		return nil, false
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Accel-Buffering", "no")
	w.WriteHeader(http.StatusOK)
	fl.Flush()
	return fl, true
}

func (s *Server) handleLogStream(w http.ResponseWriter, r *http.Request) {
	fl, ok := sseStart(w)
	if !ok {
		return
	}
	err := s.logs.Follow(r.Context(), func(e LogEntry) {
		data, _ := json.Marshal(e)
		fmt.Fprintf(w, "event: log\ndata: %s\n\n", data)
		fl.Flush()
	})
	if err != nil && r.Context().Err() == nil {
		fmt.Fprintf(w, "event: error\ndata: %q\n\n", err.Error())
		fl.Flush()
	}
}

func (s *Server) handleLive(w http.ResponseWriter, r *http.Request) {
	fl, ok := sseStart(w)
	if !ok {
		return
	}
	ch := s.hub.Subscribe()
	defer s.hub.Unsubscribe(ch)
	keepalive := time.NewTicker(20 * time.Second)
	defer keepalive.Stop()
	for {
		select {
		case <-r.Context().Done():
			return
		case ev := <-ch:
			fmt.Fprintf(w, "event: %s\ndata: %s\n\n", ev.Name, ev.Data)
			fl.Flush()
		case <-keepalive.C:
			io.WriteString(w, ": keepalive\n\n")
			fl.Flush()
		}
	}
}

// ---- static UI --------------------------------------------------------------

// Single-page app: unknown paths serve index.html. Vite puts hashed files
// under /assets/, which can be cached forever.
func (s *Server) handleUI(w http.ResponseWriter, r *http.Request) {
	path := strings.TrimPrefix(r.URL.Path, "/")
	if path != "" && path != "index.html" {
		if f, err := s.ui.Open(path); err == nil {
			st, _ := f.Stat()
			f.Close()
			if st != nil && !st.IsDir() {
				if strings.HasPrefix(path, "assets/") {
					w.Header().Set("Cache-Control", "public, max-age=31536000, immutable")
				} else {
					w.Header().Set("Cache-Control", "no-cache")
				}
				s.files.ServeHTTP(w, r)
				return
			}
		}
	}
	index, err := fs.ReadFile(s.ui, "index.html")
	if err != nil {
		http.Error(w, "UI not built (make ui)", http.StatusNotFound)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Write(index)
}
