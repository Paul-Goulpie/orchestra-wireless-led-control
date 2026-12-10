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

### 2. cJSON

```bash
sudo apt-get install libcjson-dev
```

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

## Install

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

## SPI / GPIO access

By default the service runs as root to access `/dev/spidev0.0` and GPIO.

To run as a dedicated user, create udev rules and add the user to the
`spi` and `gpio` groups:

```bash
sudo usermod -aG spi,gpio <username>
```

See `docs/spi-wiring.md` for SPI wiring and overlay configuration.
