# orchgateway-web

Web interface of the Orchestra wireless LED gateway: dashboard, configuration
editor, logs. A Go server (single static binary, UI embedded) that talks to
`orchgateway` over D-Bus and reads its logs from journald.

![Dashboard](../docs/images/web/dashboard.png)

## Screenshots

| | |
|---|---|
| ![Show control](../docs/images/web/show-control.png) **Show control** — a rainbow test pattern and an identify running; the banner on top of every page stops them. | ![Configuration](../docs/images/web/config.png) **Configuration** — form editor validated live by the gateway. |
| ![History](../docs/images/web/history.png) **History** — every version the gateway ran, diffed against the active one. | ![Radio spectrum](../docs/images/web/scan.png) **Radio spectrum** — channel activity with the Wi-Fi channels drawn underneath. |
| ![Logs](../docs/images/web/logs.png) **Logs** — live journal with level filters and search. | ![Show mode](../docs/images/web/show-mode.png) **Show mode** — locked: configuration read-only, blackout still available. |
| ![Radio change on trial](../docs/images/web/radio-trial.png) **Radio change on trial** — the nodes follow; keep it within 30 s or it is reverted. | ![Radio survey](../docs/images/web/survey.png) **Radio survey** — weakest node per channel × data rate × PA level, and the recommended setting. |
| ![Sign in](../docs/images/web/login.png) **Sign in** — the password is chosen at first start. | <img src="../docs/images/web/mobile.png" alt="Mobile" width="240"> **Mobile** — the same interface on a phone. |

The screenshots come from the demo mode (simulated gateway and host); `make
screenshots` regenerates them.

## Features

- **Dashboard** — sACN universes and their sources (name, IP, frame rate),
  radio activity (packets/s, airtime, burst time, DMX→air latency), live node
  colours as sent, host health (temperature, load, memory, addresses).
- **Node presence** — with `radio.poll_interval_ms` set (Configuration →
  Radio), the gateway asks the nodes in turn whether they are there, only
  while the DMX is still: a green dot on a node that answered, a red one
  (and a red border) after two unanswered polls. The tooltip gives the
  firmware version, when it was last seen and its frame loss; the nodes
  header counts present / absent nodes. Needs firmware ≥ 2.6. Addresses
  with no node behind them can be left out (Poll column of the node table,
  or "Don't poll absent" to untick every node the gateway found absent).
- **Show control** — blackout, test patterns (colours, rainbow, chase, node
  address in binary to check the jumpers) for a chosen duration; click a
  node in the grid to make it blink (identify). A banner on every page shows
  an active override with a button to stop it.
- **Configuration** — form and JSON editors, validated live by the gateway;
  a summary of the changes before applying; node generator; import a file,
  export the active configuration, download the draft. Applying switches the
  gateway live (no restart) and saves `/etc/orchgateway.json` (previous
  version kept as `.bak`).
- **History** — every configuration the gateway ran (last 50, whatever
  applied it: web, D-Bus, reload), with its source, a diff against the active
  one, download, and "load into the editor" to apply it again.
- **Radio channel change** — change the channel or data rate in the
  configuration: the nodes (firmware ≥ 2.7) are told to follow. A banner on
  every page shows how many polled nodes answer on the new channel and a
  30 s countdown: "Keep" saves it (the nodes store it), otherwise the
  gateway goes back by itself. The home channel and the beacon are under
  Configuration → Radio → Home channel & beacon.
- **Radio survey** — Configuration → Radio → Survey: the gateway measures
  every answering node on the current channel and three quiet ones, at each
  data rate and PA level (firmware ≥ 2.8), and recommends the fastest
  setting that keeps a safety margin (6 / 12 / 18 dB, found by lowering
  the power). A table shows the weakest node per setting (hover for the
  weakest nodes), the margin and the time a full update of the rig takes;
  "Use in the draft" fills the form, applying it goes through the radio
  trial. The LED output stops while it runs (20 s to 1 min): soundcheck
  only.
- **Radio spectrum** — scan of the 126 channels (from the dashboard or the
  radio section of the configuration), Wi-Fi channels drawn underneath,
  quietest channel suggested within the 2.4 GHz ISM band (0–83).
- **Show mode** — one click locks the interface for the show: configuration
  changes, test patterns, identify and scans are refused (HTTP 423); the
  blackout stays available. Unlocking asks for the password. Saved in the
  settings, so it survives a restart.
- **Logs** — `orchgateway.service` journal, live, with level filters,
  search, pause and download.
- **Password** — chosen by the first visitor after installation, changed in
  Settings. Sessions are HttpOnly SameSite=Strict cookies (12 h).

## Install

```bash
sudo apt install ./orchgateway_<ver>_arm64.deb ./orchgateway-web_<ver>_arm64.deb
```

Then open `http://<hostname>.local/` (announced over mDNS by Avahi,
recommended package) or `http://<gateway-address>/` and choose the
password. If `listen` is changed, update the port in
`/etc/avahi/services/orchgateway-web.service`. The service
runs as the `orchgateway-web` user (groups `orchgateway`, `systemd-journal`),
listens on port 80 and stores its settings in
`/var/lib/orchgateway-web/settings.json` (configuration history in
`/var/lib/orchgateway-web/history/`):

```json
{ "listen": ":80", "password_hash": "...", "session_hours": 12, "show_lock": false }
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

The documentation screenshots (`docs/images/web/`) are taken from the demo
with headless Chrome (`google-chrome` and Node.js >= 20 needed; compressed
with `pngquant` when installed):

```bash
make screenshots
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
| `POST /api/identify` `{address, seconds}` | blink a node (0 s = stop) |
| `POST /api/blackout` `{on}` | |
| `POST /api/pattern` `{name, seconds}` | test pattern, `off` to stop |
| `POST /api/radio/scan` `{duration_ms}` | spectrum scan → `{sweeps, hits[126]}` |
| `GET /api/history` | configuration versions, newest first |
| `GET /api/history/{id}` | one version, with its configuration |
| `GET /api/history/{id}/download` | as a file |
| `POST /api/history/{id}/restore` | apply it again |
| `POST /api/lock` `{on, password}` | show mode (password needed to unlock) |
| `GET /api/logs?lines=N` | last journal entries |
| `GET /api/logs/stream` | Server-Sent Events, `log` events |
| `GET /api/live` | Server-Sent Events: `status` (1 Hz), `nodes` (4 Hz), `config` |
