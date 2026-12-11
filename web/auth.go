package main

// Password authentication with in-memory sessions (HttpOnly cookie).

import (
	"crypto/rand"
	"encoding/hex"
	"net"
	"net/http"
	"sync"
	"time"

	"golang.org/x/crypto/bcrypt"
)

const (
	sessionCookie  = "orchweb_session"
	minPasswordLen = 6
	maxFailures    = 5               // per client IP ...
	failureWindow  = time.Minute     // ... within this window
	failureDelay   = 1 * time.Second // slows down guessing
)

type Auth struct {
	settings *Settings
	mu       sync.Mutex
	sessions map[string]time.Time      // token -> expiry
	failures map[string][]time.Time    // client IP -> recent failures
}

func NewAuth(s *Settings) *Auth {
	return &Auth{settings: s, sessions: map[string]time.Time{}, failures: map[string][]time.Time{}}
}

func newToken() string {
	b := make([]byte, 32)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	return hex.EncodeToString(b)
}

func clientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

// Valid reports whether the request carries a live session.
func (a *Auth) Valid(r *http.Request) bool {
	c, err := r.Cookie(sessionCookie)
	if err != nil {
		return false
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	exp, ok := a.sessions[c.Value]
	if !ok {
		return false
	}
	if time.Now().After(exp) {
		delete(a.sessions, c.Value)
		return false
	}
	return true
}

// Blocked reports whether the client exceeded the failure budget.
func (a *Auth) Blocked(ip string) bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	recent := a.failures[ip][:0]
	for _, t := range a.failures[ip] {
		if time.Since(t) < failureWindow {
			recent = append(recent, t)
		}
	}
	a.failures[ip] = recent
	return len(recent) >= maxFailures
}

func (a *Auth) fail(ip string) {
	a.mu.Lock()
	a.failures[ip] = append(a.failures[ip], time.Now())
	a.mu.Unlock()
	time.Sleep(failureDelay)
}

func (a *Auth) CheckPassword(password string) bool {
	hash := a.settings.Hash()
	return hash != "" && bcrypt.CompareHashAndPassword([]byte(hash), []byte(password)) == nil
}

func HashPassword(password string) (string, error) {
	h, err := bcrypt.GenerateFromPassword([]byte(password), bcrypt.DefaultCost)
	return string(h), err
}

// StartSession creates a session and sets its cookie.
func (a *Auth) StartSession(w http.ResponseWriter) {
	token := newToken()
	ttl := time.Duration(a.settings.SessionHours) * time.Hour
	a.mu.Lock()
	now := time.Now()
	for t, exp := range a.sessions { // drop expired sessions
		if now.After(exp) {
			delete(a.sessions, t)
		}
	}
	a.sessions[token] = now.Add(ttl)
	a.mu.Unlock()
	http.SetCookie(w, &http.Cookie{
		Name: sessionCookie, Value: token, Path: "/",
		HttpOnly: true, SameSite: http.SameSiteStrictMode, MaxAge: int(ttl.Seconds()),
	})
}

func (a *Auth) EndSession(w http.ResponseWriter, r *http.Request) {
	if c, err := r.Cookie(sessionCookie); err == nil {
		a.mu.Lock()
		delete(a.sessions, c.Value)
		a.mu.Unlock()
	}
	http.SetCookie(w, &http.Cookie{Name: sessionCookie, Value: "", Path: "/", MaxAge: -1,
		HttpOnly: true, SameSite: http.SameSiteStrictMode})
}

// EndAllSessions logs everybody out (password change).
func (a *Auth) EndAllSessions() {
	a.mu.Lock()
	a.sessions = map[string]time.Time{}
	a.mu.Unlock()
}
