package main

// Web interface settings, stored as JSON in the state directory.

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"sync"
	"syscall"
)

type Settings struct {
	Listen       string `json:"listen"`        // e.g. ":80"
	PasswordHash string `json:"password_hash"` // bcrypt, empty = not set yet
	SessionHours int    `json:"session_hours"`
	ShowLock     bool   `json:"show_lock"` // show mode: changes refused, blackout only

	path string
	mu   sync.Mutex
}

func defaultSettings(path string) *Settings {
	return &Settings{Listen: ":80", SessionHours: 12, path: path}
}

// LoadSettings reads the file; a missing file gives the defaults.
func LoadSettings(path string) (*Settings, error) {
	s := defaultSettings(path)
	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		return s, nil
	}
	if err != nil {
		return nil, err
	}
	if err := json.Unmarshal(data, s); err != nil {
		return nil, err
	}
	if s.SessionHours <= 0 {
		s.SessionHours = 12
	}
	if s.Listen == "" {
		s.Listen = ":80"
	}
	return s, nil
}

func (s *Settings) PasswordSet() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.PasswordHash != ""
}

func (s *Settings) Hash() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.PasswordHash
}

// SetPasswordHash stores the hash and saves the file atomically.
func (s *Settings) SetPasswordHash(hash string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	old := s.PasswordHash
	s.PasswordHash = hash
	if err := s.saveLocked(); err != nil {
		s.PasswordHash = old
		return err
	}
	return nil
}

func (s *Settings) Locked() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.ShowLock
}

func (s *Settings) SetLock(on bool) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	old := s.ShowLock
	s.ShowLock = on
	if err := s.saveLocked(); err != nil {
		s.ShowLock = old
		return err
	}
	return nil
}

func (s *Settings) saveLocked() error {
	data, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(s.path), 0o750); err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, append(data, '\n'), 0o600); err != nil {
		return err
	}
	// Run as root (-set-password): give the file to the owner of the state
	// directory, i.e. the service user
	if os.Geteuid() == 0 {
		if st, err := os.Stat(filepath.Dir(s.path)); err == nil {
			if sys, ok := st.Sys().(*syscall.Stat_t); ok {
				os.Chown(tmp, int(sys.Uid), int(sys.Gid))
			}
		}
	}
	return os.Rename(tmp, s.path)
}
