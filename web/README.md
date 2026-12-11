# orchgateway-web

Web interface of the Orchestra wireless LED gateway: dashboard, configuration
editor, logs. A Go server (single static binary, UI embedded) that talks to
`orchgateway` over D-Bus and reads its logs from journald.

## Features

- **Dashboard** — sACN universes and their sources (name, IP, frame rate),
  radio activity (packets/s, airtime, burst time, DMX→air latency), live node
  colours as sent, host health (temperature, load, memory, addresses).
- **Configuration** — form and JSON editors, validated live by the gateway;
  a summary of the changes before applying; node generator; import a file,
  export the active configuration, download the draft. Applying switches the
  gateway live (no restart) and saves `/etc/orchgateway.json` (previous
  version kept as `.bak`).
- **Logs** — `orchgateway.service` journal, live, with level filters,
  search, pause and download.
- **Password** — chosen by the first visitor after installation, changed in
  Settings. Sessions are HttpOnly SameSite=Strict cookies (12 h).

## Install

```bash
sudo apt install ./orchgateway_<ver>_arm64.deb ./orchgateway-web_<ver>_arm64.deb
```

Then open `http://<gateway-address>/` and choose the password. The service
runs as the `orchgateway-web` user (groups `orchgateway`, `systemd-journal`),
listens on port 80 and stores its settings in
`/var/lib/orchgateway-web/settings.json`:

```json
{ "listen": ":80", "password_hash": "...", "session_hours": 12 }
```

Forgotten password:

```bash
sudo orchgateway-web -set-password      # type the new one
sudo systemctl restart orchgateway-web
```

The interface has no TLS: use it on the show's private network.

## Build

Requirements: Go >= 1.18, Node.js >= 20.

```bash
make                  # native binary: build/orchgateway-web
make deb ARCH=arm64   # build/arm64/orchgateway-web_<ver>_arm64.deb
```

UI development (Vite dev server with hot reload, API proxied to a running
gateway):

```bash
ORCHWEB_TARGET=http://192.168.40.139 make dev
```

Without a gateway at hand, the server can simulate one (moving counters,
animated nodes, editable configuration, logs):

```bash
make && ./build/orchgateway-web -demo -listen 127.0.0.1:8090 -settings /tmp/orchweb.json
```

## API

All endpoints are under `/api/` and need a session, except `session`,
`login` and `setup`. POST bodies are JSON (`Content-Type: application/json`).

| Endpoint | |
|---|---|
| `GET /api/session` | `{authenticated, setup_needed, version}` |
| `POST /api/login` `{password}` · `/api/setup` `{password}` · `/api/logout` | |
| `POST /api/password` `{current, new}` | |
| `GET /api/status` | gateway status and host information |
| `GET /api/nodes` | node mapping and current RGB |
| `GET /api/config` | `{text}`: active configuration |
| `POST /api/config/validate` `{text}` | `{valid, problems}` |
| `POST /api/config/apply` `{text}` | `{applied, messages}` |
| `POST /api/config/reload` | re-read the configuration file |
| `GET /api/config/export` | active configuration as a file |
| `GET /api/logs?lines=N` | last journal entries |
| `GET /api/logs/stream` | Server-Sent Events, `log` events |
| `GET /api/live` | Server-Sent Events: `status` (1 Hz), `nodes` (4 Hz), `config` |
