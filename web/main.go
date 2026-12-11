// orchgateway-web — web interface of the Orchestra wireless LED gateway.
//
// Talks to orchgateway over D-Bus (org.orchestra.Gateway1), reads its logs
// from journald and serves a single-page UI embedded in the binary.
package main

import (
	"bufio"
	"embed"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"
)

const version = "1.2.1"

//go:embed all:ui/dist
var uiFiles embed.FS

func main() {
	settingsPath := flag.String("settings", "/var/lib/orchgateway-web/settings.json", "settings file")
	listen := flag.String("listen", "", "listen address, overrides the settings (e.g. :8080)")
	setPassword := flag.Bool("set-password", false, "read a new password on stdin, save it and exit")
	showVersion := flag.Bool("version", false, "print the version and exit")
	demo := flag.Bool("demo", false, "simulate a gateway (UI development, no D-Bus needed)")
	flag.Parse()

	if *showVersion {
		fmt.Println("orchgateway-web", version)
		return
	}
	log.SetFlags(0) // journald adds timestamps

	set, err := LoadSettings(*settingsPath)
	if err != nil {
		log.Fatalf("settings %s: %v", *settingsPath, err)
	}

	if *setPassword {
		fmt.Fprint(os.Stderr, "New password: ")
		line, _ := bufio.NewReader(os.Stdin).ReadString('\n')
		pw := strings.TrimRight(line, "\r\n")
		if len(pw) < minPasswordLen {
			log.Fatalf("password must have at least %d characters", minPasswordLen)
		}
		hash, err := HashPassword(pw)
		if err == nil {
			err = set.SetPasswordHash(hash)
		}
		if err != nil {
			log.Fatalf("cannot save the password: %v", err)
		}
		fmt.Fprintln(os.Stderr, "Password saved (restart the service to close open sessions).")
		return
	}

	ui, err := fs.Sub(uiFiles, "ui/dist")
	if err != nil {
		log.Fatal(err)
	}

	var gw GatewayClient
	var logs LogSource = journalLogs{}
	if *demo {
		d := NewDemo()
		gw, logs = d, d
		hostInfo = d.HostInfo
		log.Printf("DEMO mode: simulated gateway")
	} else {
		real := NewGateway()
		if err := real.Connect(); err != nil {
			log.Printf("warning: %v (retrying on each request)", err)
		}
		gw = real
	}
	hist := NewHistory(filepath.Join(filepath.Dir(*settingsPath), "history"), gw)
	hub := NewHub(gw)
	hub.OnConfig = func(gen uint32) { hist.Capture(gen, "external (D-Bus, reload or file)") }
	hub.Locked = set.Locked
	hub.Start()
	go hist.Capture(0, "running configuration")
	srv := NewServer(gw, logs, NewAuth(set), hub, set, hist, ui)

	addr := set.Listen
	if *listen != "" {
		addr = *listen
	}
	if !set.PasswordSet() {
		log.Printf("no password set yet: the first visitor will be asked to choose one")
	}
	log.Printf("orchgateway-web %s listening on %s", version, addr)
	hs := &http.Server{
		Addr:              addr,
		Handler:           srv,
		ReadHeaderTimeout: 10 * time.Second,
	}
	log.Fatal(hs.ListenAndServe())
}
