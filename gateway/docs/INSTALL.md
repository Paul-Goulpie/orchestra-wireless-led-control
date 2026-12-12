# orchgateway — Build & Installation

## Target

Orange Pi Zero 3 running Debian/Armbian (aarch64), or any Linux host with SPI.
Can also be compiled natively on Raspberry Pi OS.

---

## Dependencies

### 1. Build tools

```bash
sudo apt-get install build-essential xxd
```

### 2. cJSON and libsystemd

```bash
sudo apt-get install libcjson-dev libsystemd-dev
```

libsystemd provides sd-bus for the D-Bus control interface.

### 3. RF24 library

The RF24 library for Linux is not packaged in Debian; build it from source.

```bash
# Install prerequisites
sudo apt-get install cmake git

# Clone and build
git clone https://github.com/nRF24/RF24.git
cd RF24
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
sudo make install
sudo ldconfig
```

---

## Build (native on target)

```bash
cd gateway
make
```

Binary is placed in `gateway/build/orchgateway`.

### Build modes

| Command | Flags | Output |
|---|---|---|
| `make` (= `BUILD=release`) | `-O2 -DNDEBUG`, no debug info, unused sections dropped, stripped | `build/orchgateway` |
| `make BUILD=debug` | `-O0 -g3` (gdb) | `build/debug/orchgateway` |
| `make BUILD=profile` | `-O2 -g -fno-omit-frame-pointer`, not stripped (perf) | `build/profile/orchgateway` |

`MCPU=<cpu>` adds `-mcpu=<cpu>` (e.g. `MCPU=native` when building on the
target). Aarch64 cross builds default to `MCPU=cortex-a53` (RPi 3B and
Orange Pi Zero 3).

---

## Cross-compile (from x86 host to aarch64)

Dependencies are built once as **static libraries** into a local prefix
(`gateway/cross/aarch64-linux-gnu/`, git-ignored) by a helper script, which
fetches RF24 (v1.5.0, SPIDEV driver), sACN (v4.0.0.5) + EtcPal and cJSON:

```bash
sudo apt-get install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu cmake git

cd gateway
./tools/build-cross-deps.sh                      # once
make CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu
```

The binary is placed in `gateway/build/aarch64-linux-gnu/orchgateway`
(native and cross objects are kept apart; `BUILD=debug|profile` builds go to
a `debug/` or `profile/` sub-directory). RF24, sACN, EtcPal, cJSON,
libstdc++ and libgcc are linked statically: the binary only depends on the
target's glibc, so **nothing has to be installed on the target**.

The host glibc must not be newer than the target's (e.g. Ubuntu 22.04 host,
glibc 2.35 → Debian 13 / Armbian trixie target, glibc 2.41). Check with:

```bash
aarch64-linux-gnu-objdump -T build/aarch64-linux-gnu/orchgateway \
  | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1
```

### Deploy and run without root

```bash
scp build/aarch64-linux-gnu/orchgateway <user>@<target>:
ssh <user>@<target> './orchgateway -v -f orchgateway.json'
```

The user must be in the `spi` and `gpio` groups (access to `/dev/spidev0.0`
and `/dev/gpiochip0`).

---

## Debian package (recommended)

Build the package on the host (after `tools/build-cross-deps.sh`, see above):

```bash
cd gateway
make deb CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu
# → build/aarch64-linux-gnu/orchgateway_<version>_arm64.deb
```

A native `make deb` on the target works too (architecture from
`dpkg --print-architecture`). The version comes from `APP_VERSION` in
`src/main.c`, the maintainer from git `user.name`/`user.email`
(override with `DEB_MAINTAINER="Name <mail>"`).

Install on the target:

```bash
scp build/aarch64-linux-gnu/orchgateway_*_arm64.deb <user>@<target>:/tmp/
ssh <user>@<target> sudo apt install /tmp/orchgateway_*_arm64.deb
```

| Path | Content |
|---|---|
| `/usr/bin/orchgateway` | gateway binary (only depends on glibc) |
| `/usr/lib/systemd/system/orchgateway.service` | service, enabled and started on install |
| `/etc/orchgateway.json` | created on first install if absent (CE/IRQ set to GPIO25/GPIO24 on a Raspberry Pi), never overwritten |
| `/usr/share/orchgateway/` | default config, `tools/nrf24-check.py`, `tools/sacn-bench.py` |

- Upgrade: install the newer `.deb`; the service is restarted, the config kept.
- `sudo apt remove orchgateway`: stops and disables the service, keeps the config.
- `sudo apt purge orchgateway`: also deletes `/etc/orchgateway.json`.

If the gateway was previously installed with `make install`, remove that copy
first, otherwise `/etc/systemd/system/orchgateway.service` shadows the
packaged unit:

```bash
sudo systemctl disable --now orchgateway
sudo rm /etc/systemd/system/orchgateway.service /usr/local/bin/orchgateway
sudo systemctl daemon-reload
```

---

## Install with make (without package)

```bash
sudo make install
```

This installs:
- `/usr/local/bin/orchgateway`
- `/etc/orchgateway.json` (default config, if not already present)
- `/etc/systemd/system/orchgateway.service`

---

## Autostart with systemd

```bash
sudo systemctl enable --now orchgateway
sudo systemctl status orchgateway
sudo journalctl -u orchgateway -f
```

---

## Changing the configuration live

The gateway applies a new configuration without restarting, between two
radio bursts:

- RF settings (channel, data rate, PA, repeats, SYNC) are rewritten in
  place; a change of SPI device/speed, CE or IRQ line re-initializes the
  radio (if that fails, the previous settings are restored).
- Node state is kept by address. A node whose universe/channels changed, or
  that was removed, gets a blackout; the controller's next frame lights it.
- sACN receivers are added/removed to match the universe list.

A configuration is **validated strictly** before being applied: any problem
(unknown key, value out of range, duplicate address, node on an unknown
universe, channels past slot 512...) rejects it and the running
configuration stays untouched. At startup the same problems are only
warnings, so that a hand-edited file never keeps the gateway from starting.

```bash
orchgateway --check-config /etc/orchgateway.json   # validate a file (exit 0 = valid)
sudo systemctl reload orchgateway                  # apply the file (SIGHUP)
```

### D-Bus control interface

The gateway serves `org.orchestra.Gateway1` on the system bus (object
`/org/orchestra/Gateway1`). Root and members of the `orchgateway` group
(created by the package) may call it.

| Member | Signature | |
|---|---|---|
| `GetConfig()` | → `s` | active configuration (JSON text) |
| `GetStatus()` | → `s` | version, radio, cumulative counters, universes and their sACN source (JSON) |
| `GetNodes()` | → `s` | node mapping and current RGB, as sent (JSON) |
| `ValidateConfig(s json)` | → `as` | problems found, empty if valid |
| `ApplyConfig(s json)` | → `b as` | validate, save to the config file (previous one kept as `.bak`), apply; `b` = applied. A channel / data rate change goes on trial instead: saved by `ConfirmRadio`, reverted after 30 s otherwise (another ApplyConfig is refused meanwhile) |
| `Reload()` | → `b as` | re-read the config file and apply it |
| `Identify(y address, u seconds)` | | blink a node white at 2 Hz, even during a blackout (0 s = stop) |
| `SetBlackout(b on)` | | every node off; DMX keeps being received and comes back on release |
| `SetTestPattern(s name, u seconds)` | | `white`, `red`, `green`, `blue`, `rainbow`, `chase`, `address` (node address in binary on the LEDs), `off`; 0 s = until stopped |
| `ConfirmRadio()` | → `b s` | keep the radio channel / data rate change on trial (saved; the nodes store it) |
| `RevertRadio()` | → `b s` | go back to the previous channel now (otherwise automatic after 30 s) |
| `ScanChannels(u duration_ms)` | → `u aq` | spectrum scan: number of sweeps, and per channel (126) the sweeps that saw a carrier above −64 dBm. 100–1500 ms (below the nodes' 2 s timeout); transmission pauses meanwhile, the LEDs keep their colour |
| `StartSurvey(s params)` | → `b s` | radio survey (channel × data rate × PA level, firmware ≥ 2.8): `{}` for the defaults, or `channels` (list), `auto_channels` (4), `data_rates`, `pa_levels`, `packets` (200), `target_pct` (99), `margin_db` (12). The LED output stops while it runs; configuration changes and scans are refused |
| `GetSurvey()` | → `s` | progress and last result (JSON: `state`, `progress`, `points`, `summary`, `recommendation`) |
| `CancelSurvey()` | → `b` | stop after the current point |
| `Version` | property `s` | |
| `ConfigGeneration` | property `u` | incremented at each applied configuration |
| `ConfigChanged(u)` | signal | emitted after each applied configuration |

```bash
O="org.orchestra.Gateway1 /org/orchestra/Gateway1 org.orchestra.Gateway1"
sudo busctl call $O GetStatus
sudo busctl call $O ApplyConfig s "$(cat new-config.json)"
sudo busctl monitor --match "type=signal,interface=org.orchestra.Gateway1"
```

Overrides take priority over DMX (identify > blackout > test pattern > DMX);
`GetStatus` reports them under `override`, and `GetNodes` reports the colours
actually transmitted. They are not saved: a restart returns to DMX.

Counters in `GetStatus` are cumulative: compute rates from the difference
between two calls. Without a system bus (or without the policy file
`/usr/share/dbus-1/system.d/org.orchestra.Gateway1.conf`) the gateway runs
normally, with a warning, and only SIGHUP reloads are available.

---

## SPI / GPIO access

By default the service runs as root to access `/dev/spidev0.0` and GPIO.

To run as a dedicated user, create udev rules and add the user to the
`spi` and `gpio` groups:

```bash
sudo usermod -aG spi,gpio <username>
```

See `docs/spi-wiring.md` for SPI wiring and overlay configuration.

---

## Performance

### Statistics

With `-s <seconds>` the gateway prints, for each interval:

| Line | Meaning |
|---|---|
| `TX bursts` | one burst per main loop wake-up: count, average size in radio packets (repeats included), average/max duration |
| `Time per radio pkt` | burst time divided by packets; the floor is the on-air time (~324 µs at 1 Mbps, ~165 µs at 2 Mbps for 32-byte payloads) |
| `Latency DMX->air` | from the arrival of a DMX change to the end of the burst carrying it |

### Benchmark without QLC+

`tools/sacn-bench.py` sends sACN patterns on chosen universes. Run the
gateway with a copy of its config remapped to universes the show controller
does not use (e.g. 11-14), then:

```bash
./tools/sacn-bench.py --universes 11-14 --pattern change --rate 44 --duration 10
```

Reference (RPi 3B, 60 nodes, 1 Mbps, `repeat_count` 1):

| Pattern | Burst | Time / pkt | Latency avg / max |
|---|---|---|---|
| `static` (refresh only, 1 s) | 60 pkt, 19 ms | 329 µs | — |
| `change` (all nodes, 44 fps) | 119 pkt, 38.6 ms | 324 µs | 66 / 78 ms |
| `chase` (one node per frame) | 7 pkt, 2.7 ms | 378 µs | 4.2 / 6.0 ms |

Each node receives every packet (broadcast pipe); the RF-Nano firmware keeps
up with back-to-back packets (~3100 pkt/s, no frame lost).

### Scheduling and CPU frequency

The systemd unit runs the gateway with `SCHED_FIFO` priority 40 (below the
kernel's threaded IRQ handlers), so bursts stay on time when the board is
busy. The radio path is bound by on-air time, not CPU: the `ondemand`
governor is fine. To remove frequency ramp-up jitter anyway:

```bash
echo performance | sudo tee /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
```

### Profiling

```bash
make BUILD=profile CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu
# on the target (packages: linux-perf, strace, sysstat)
pidstat -t -w -p $(pgrep -x orchgateway) 1     # CPU and context switches per thread
sudo strace -c -f -p $(pgrep -x orchgateway)   # syscall count per type
sudo perf record -g -p $(pgrep -x orchgateway) -- sleep 10 && sudo perf report
```
