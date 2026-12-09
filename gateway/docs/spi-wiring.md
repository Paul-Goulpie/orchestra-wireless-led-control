# NRF24L01+PA+LNA — SPI Wiring

> **Warning — 3.3 V only.** The bare NRF24L01+PA+LNA module has **no
> on-board regulator**: VCC accepts **1.9 – 3.6 V**. Connecting it to 5 V
> destroys it. 5 V is only possible through an adapter board ("NRF24L01
> socket adapter") that carries its own 3.3 V regulator.
> SPI and control lines are 3.3 V logic (5 V tolerant inputs on the nRF24
> side, but both SBCs below are 3.3 V anyway).
>
> **Never power the module without its antenna** — the PA stage can be
> damaged when transmitting into an open SMA connector.

---

## Module pinout

Generic NRF24L01+PA+LNA module (black PCB, 15 × 41 mm, right-angle SMA
connector, 2 × 4 header at 2.54 mm pitch). Top view, components up,
header on the left, antenna on the right:

```
      ┌──────────────────────────────────┐
      │ ■1 GND    ○2 VCC                 │
      │ ○3 CE     ○4 CSN             ┌───┤
      │ ○5 SCK    ○6 MOSI            │SMA│══ antenna
      │ ○7 MISO   ○8 IRQ             └───┤
      └──────────────────────────────────┘
```

Pin 1 (GND) is identified by its **square pad**.

---

## Orange Pi Zero 3 (default target)

The Orange Pi Zero 3 exposes SPI0 on its 26-pin GPIO header.
All signals are **3.3 V logic**.

### Pin mapping

| NRF24L01+ pin | Signal | OPi header pin | OPi GPIO | Notes |
|:---:|---|:---:|---|---|
| 1 | GND  |  6 | GND           | Ground |
| 2 | VCC  |  1 | 3.3 V         | 3.3 V supply |
| 3 | CE   | 22 | **PA0 / GPIO 0**  | Chip Enable |
| 4 | CSN  | 24 | SPI0_CS0      | Chip Select (hardware SPI) |
| 5 | SCK  | 23 | SPI0_CLK      | SPI clock |
| 6 | MOSI | 19 | SPI0_MOSI     | SPI data out |
| 7 | MISO | 21 | SPI0_MISO     | SPI data in |
| 8 | IRQ  | 18 | **PC6 / GPIO 70** | Interrupt — active LOW |

### Default config values (OPi Zero 3)

```json
"radio": {
  "spi_device":   "/dev/spidev0.0",
  "spi_speed_hz": 10000000,
  "ce_pin":       0,
  "channel":      76,
  "data_rate":    "1mbps",
  "repeat_count": 1,
  "irq_pin":      70
}
```

### Enable SPI (Debian / Armbian)

```bash
# Add to /boot/armbianEnv.txt (or /boot/orangepiEnv.txt):
overlays=spi-spidev
param_spidev_spi_bus=0
param_spidev_spi_cs=0

# Rebuild initramfs and reboot:
sudo update-initramfs -u
sudo reboot
```

Verify:

```bash
ls -l /dev/spidev0.0
# crw-rw---- 1 root spi 153, 0 ...
```

---

## Raspberry Pi (3B / 4 / Zero 2 W)

All signals are **3.3 V logic** (40-pin header, same SPI0 pinout on all
40-pin models).

| NRF24L01+ pin | Signal | RPi header pin | BCM GPIO | Notes |
|:---:|---|:---:|:---:|---|
| 1 | GND  | 20 | GND      | Ground |
| 2 | VCC  |  1 | 3.3 V    | 3.3 V supply |
| 3 | CE   | 22 | **25**   | Chip Enable |
| 4 | CSN  | 24 | 8 (CE0)  | Chip Select (hardware SPI) |
| 5 | SCK  | 23 | 11       | SPI clock |
| 6 | MOSI | 19 | 10       | SPI data out |
| 7 | MISO | 21 | 9        | SPI data in |
| 8 | IRQ  | 18 | **24**   | Interrupt — active LOW |

```
       RPi 40-pin header (top view, pin 1 at the SD-card end)
         3V3  (1) (2)  5V
              (3) (4)
              (5) (6)  GND
              ...
         3V3 (17)(18) GPIO24 ── IRQ
        MOSI (19)(20) GND    ── GND
        MISO (21)(22) GPIO25 ── CE
        SCLK (23)(24) CE0    ── CSN
         GND (25)(26)
```

VCC can be taken from pin 1 or pin 17 (3.3 V). See
[Power supply](#power-supply) below.

### Enable SPI (Raspberry Pi OS)

```bash
sudo raspi-config        # Interface Options → SPI → Yes
# or add to /boot/firmware/config.txt (/boot/config.txt on older releases):
#   dtparam=spi=on
sudo reboot
ls -l /dev/spidev0.0     # must exist
```

### Config values (RPi)

```json
"radio": {
  "spi_device":   "/dev/spidev0.0",
  "spi_speed_hz": 10000000,
  "ce_pin":       25,
  "channel":      76,
  "data_rate":    "1mbps",
  "repeat_count": 1,
  "irq_pin":      24
}
```

---

## IRQ pin — interrupt-driven TX

The NRF24L01+ IRQ pin (pin 8) is active LOW and asserts after a successful
transmission (TX_DS). `orchgateway` uses it to avoid busy-polling the STATUS
register over SPI after each packet:

- `maskIRQ(tx_ok=false, tx_fail=true, rx_ready=true)` — only TX_DS asserts the pin
- After `writeFast()`, the gateway does a `poll(POLLPRI, 5 ms)` on the GPIO sysfs
  value file and calls `whatHappened()` to clear the flag
- On timeout (no IRQ within 5 ms) the TX FIFO is flushed and the send is retried
  on the next cycle

To **disable** IRQ (blocking TX fallback): set `"irq_pin": -1`.

### Sysfs GPIO numbering offset (kernel ≥ 6.6)

`irq_pin` is used as a **sysfs** GPIO number (`/sys/class/gpio/gpio<N>`).
On recent kernels (Raspberry Pi OS Bookworm with kernel ≥ 6.6, recent
Armbian), the GPIO controller is no longer registered at base 0: the sysfs
number is `base + line`. On a Raspberry Pi the base is usually **512**, so
BCM GPIO 24 becomes **536**.

Check the base of the main GPIO controller:

```bash
grep -H . /sys/class/gpio/gpiochip*/base /sys/class/gpio/gpiochip*/label
```

If the base is not 0, set `"irq_pin"` to `base + line` (e.g. `536` on a
Raspberry Pi), or `-1` to fall back to blocking TX. `ce_pin` is not affected:
it is handled by the RF24 library.

---

## SPI bus speed

The NRF24L01+ supports SPI clock up to **10 MHz**. Lower to 2–4 MHz if you
experience wiring issues — typically with Dupont wires longer than ~10 cm.

---

## Power supply

The PA+LNA variant draws up to **~115 mA** during TX bursts. The SBC 3.3 V
rail usually copes, but it is noisy.

- Solder a **10 – 100 µF** electrolytic capacitor (≥ 6.3 V, optionally with a
  100 nF ceramic in parallel) **directly across module pins 1 (GND) and
  2 (VCC)**. Without it the radio may reset, lose packets or fail to init —
  this is the most common failure with PA+LNA modules.
- If the radio is still unstable, power it from a dedicated 3.3 V regulator
  (e.g. AMS1117-3.3 fed from the SBC 5 V pin, grounds tied together), or use
  a socket adapter board powered from 5 V.

---

## RF placement

- Keep the antenna away from the SBC: the on-board Wi-Fi / Bluetooth of the
  Raspberry Pi 3B also uses 2.4 GHz.
- Channel 76 (2.476 GHz) sits above Wi-Fi channels 1 – 13, which limits
  interference.
