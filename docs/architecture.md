# Orchestra Wireless LED Control — Architecture

## System overview

```
QLC+ (sACN / E1.31 — unicast or multicast UDP port 5568)
        |
    Ethernet / Wi-Fi
        |
  orchgateway  (Orange Pi Zero 3 + NRF24L01+PA+LNA via SPI)
        |
   2.4 GHz broadcast  (1 Mbps, channel 76, no ACK)
        |
  Up to 60 x Arduino Nano Nodes (RF-Nano)
        |
  WS2812B LED strip (10 LEDs / node)
```

The gateway receives DMX universes from QLC+ via sACN (E1.31) and sends
one 32-byte radio frame per node. Only nodes whose RGB values have changed
receive an immediate update (differential mode); all other nodes are
refreshed once per second. Each node filters on its own address and applies
the embedded RGB data directly to the LED strip.

---

## Hardware — Node

**Board:** RF-Nano (ATmega328P QFN32 + NRF24L01+ 2.4 GHz on-board)

### Pin assignment

| Pin | Function | Notes |
|-----|----------|-------|
| **A0** | **WS2812B data** | Isolated on analog side |
| D2  | Test mode jumper | Pull LOW → chenillard mode |
| D3  | Address bit 0 (LSB) | Active LOW + internal pull-up |
| D4  | Address bit 1 | |
| D5  | Address bit 2 | |
| D6  | Address bit 3 | |
| D7  | Address bit 4 | |
| D8  | Address bit 5 (MSB) | 6 bits → addresses 1-63 |
| D9  | NRF24L01 CSN | Built-in on RF-Nano |
| D10 | NRF24L01 CE  | Built-in on RF-Nano |
| D11-13 | SPI | Built-in |

Jumper changes take effect immediately without reset.

Strip wiring, power supply and bill of materials: see
[node-wiring.md](node-wiring.md).

### Address encoding

6 bits → valid node addresses **1–60** (0 = unconfigured, ignored).

### Test mode (chenillard)

Pulling `D2` LOW disables radio processing and runs an LED chase
(one LED lit at a time with a fading tail, 100 ms/step). The color changes
at each lap (8 hues across the color wheel). Used to verify wiring before
deployment.

---

## Radio protocol

| Parameter | Value |
|-----------|-------|
| Chip | NRF24L01+ |
| Frequency | 2.4 GHz, channel 76 by default (changeable live, see below); 0–83 only (ISM band, 0–82 at 2 Mbps) |
| Data rate | **1 Mbps** by default (`make RADIO_RATE_KBPS=250` on the bench) |
| Payload size | 32 bytes (fixed) |
| Auto-ACK | Disabled (broadcast) |
| CRC | Hardware CRC-16 (NRF24L01 built-in) |
| Pipe address | `0xE8E8F0F0E1` |

The gateway writes to the shared pipe; all nodes open it as reading pipe 1.
Software CRC is not used — the radio's built-in CRC-16 provides integrity.

---

## Packet format — `node_packet_v1`

```c
struct __attribute__((packed)) node_packet_v1 {
    uint8_t dst_addr;   /* destination node address (1-63) */
    uint8_t frame_id;   /* wrapping counter, incremented per frame */
    uint8_t rgb[30];    /* 10 LED × 3 bytes (R, G, B) */
};
/* sizeof == 32 bytes == NRF24L01 payload size */
```

- **dst_addr** — node filters any packet where `dst_addr != my_address`.
- **frame_id** — monotonically increasing uint8 (wraps 255→0). Used to
  detect duplicates, late packets, and dropped frames.
- **rgb[30]** — raw RGB values; `rgb[i*3]` = R, `rgb[i*3+1]` = G,
  `rgb[i*3+2]` = B for LED `i`.

### Display sync packet

Same 32-byte payload, broadcast to every node:

```
[ 0xFF | seq | 'S' 'Y' 'N' 'C' | 0 × 26 ]
```

The gateway sends `sync_count` copies (default 3) at the end of every burst,
and a lone one when the radio has been idle for 1 s (keepalive).

Node behaviour (firmware ≥ 2.2.0):

| State | New frame for this node |
|---|---|
| SYNC received less than 3 s ago (sync mode) | kept pending, shown on the next SYNC: every node of the burst changes at the same time |
| no SYNC for 150 ms after the frame (all copies lost) | shown anyway (`sync_fallback`) |
| no SYNC for 3 s, or never (gateway < 1.3.0) | shown immediately (previous behaviour) |

Without sync, a node shows its frame as soon as it is received: on a
60-node global change the last node lights up ~19 ms after the first. With
sync, the spread is reduced to the SYNC propagation (well under 1 ms); every
node shows the frame at the end of the burst (+1 ms for the SYNC copies).

Compatibility: firmware < 2.2.0 ignores SYNC (`0xFF` is not a node address,
counted in `rx_wrong_addr`); `sync_count: 0` disables sync on the gateway.
Nodes at address 0 stay silent.

### Uplink: poll and reply (gateway ≥ 1.9, firmware ≥ 2.6)

Nodes only listen, except when the gateway asks one of them to reply. The
request rides on the **last** SYNC of a burst (no extra packet):

```
[ 0xFF | seq | 'S' 'Y' 'N' 'C' | poll_addr | token | 0 × 24 ]
```

The polled node waits `REPLY_DELAY_US` (300 µs, time for the gateway to
switch to receive mode), then sends a 10-byte reply on its own address
(`0xE8E8F0F0D2`, which the other nodes do not listen to), no auto-ACK:

| Byte | Field | |
|---|---|---|
| 0 | `'R'` | magic |
| 1 | `addr` | replying node |
| 2 | `token` | copied from the request |
| 3 | `fw` | firmware version, major << 4 \| minor |
| 4-5 | `rx_frames` | frames accepted since boot (wrapping) |
| 6-7 | `lost_frames` | frames missed since boot, from `frame_id` gaps |
| 8-9 | `react_us` | node time between the request and the reply |

The gateway listens `poll_window_us` (default 2.5 ms) after the request and
derives each node's frame loss from the counter deltas between two replies
(`GetNodes` → `uplink`). One node per burst at most, round robin, no more
often than `poll_interval_ms` (0 = off, the default). A lost reply is not
retried: the node is asked again on its next turn. Firmware < 2.6 ignores
the request; address 0 never replies.

**Free radio only** (gateway ≥ 1.10): no poll while DMX changes are going out.
A poll waits until no change, override or blackout was sent for
`poll_idle_ms` (default 300 ms), so a cue or an effect is never delayed by
one: during a chase the nodes are simply not polled. A static scene, even
with the controller still streaming, polls normally (the refreshes are not
changes). Only the first change after a still period can wait for the poll
in progress, ≤ 5 ms. `poll_idle_ms: 0` restores polling at any time.

**Presence** (`uplink.presence` in `GetNodes`, dot on each node in the web
interface): `present` once the node answered and as long as fewer than 2
polls in a row went unanswered, `absent` after 2 unanswered polls (node off,
out of range, or firmware < 2.6), `pending` before. A node with
`"poll": false` in the configuration (an address with no hardware behind it
yet) is never asked: no airtime spent on it, no presence reported
(`GetNodes` → `"poll": false`, `uplink` null). With `poll_interval_ms`
at 250, a 60-node rig is checked every 15 s of stillness: a node is reported
absent ~30 s after it disappears, for ~2 % of airtime (~5 ms per poll).

Bench measurements (250 kbps, node 1, RPi 3B):

| | |
|---|---|
| replies | 100 % (699/700 under full load) |
| round trip (end of request → reply read) | 1.9 ms |
| radio time per poll | 4.3 ms with a reply, 5.4 ms without (window expiry), of which 1.4 ms is the SYNC copy it replaces |
| DMX→air latency, light chase | 17.9-19.4 ms without polls, 19.7 ms at 10 polls/s |
| DMX→air latency, 60 nodes changing (175 ms bursts) | 338 ms without, 338.6 ms polling node 1, 341.2 ms with 59 absent nodes (+0.9 %) |
| frames lost by the polled node | 0 / 1430 |
| polls during a chase or a full change, `poll_idle_ms` 300 | 0 (latency identical to polling off) |
| polls on a still scene (controller streaming), 100 ms interval | 179 in 20 s |

### Channel changes: announced switch and beacon (gateway ≥ 1.12, firmware ≥ 2.7)

The working channel and data rate can be changed from the gateway without
reflashing the nodes, and a node can never be stranded on the wrong
channel:

- **Home channel** — the channel / data rate the firmware is built with
  (`RADIO_CHANNEL`, `RADIO_RATE_KBPS`, default 76 / 1 Mbps). It never
  changes; the gateway knows it as `radio.home_channel` / `home_data_rate`.
- **Beacon** — every `beacon_interval_ms` (default 1 s) the gateway sends
  the working channel on it and, with a ~3 ms hop, on the home channel
  (2 copies). Not while DMX changes flow, unless 3 periods overdue.
- **Announced switch** — on a channel / rate change the gateway sends 6
  SWITCH copies over 300 ms, each giving the time left, then gateway and
  nodes move together.
- **Lost node** — a node that hears nothing for 4 s alternates between the
  home channel and its stored channel (2.5 s each). On the home channel the
  beacon tells it where the gateway is: it goes there.
- **Stored channel** — the node boots on the channel stored in its EEPROM
  (home if none). It stores a channel only when the beacon says it is
  confirmed: two A/B records with a sequence number and a checksum, the
  newest valid one wins, so a power cut while writing keeps the previous one.
- **Trial** — a change applied from the web interface or `ApplyConfig`
  is on trial for 30 s: the nodes follow it but do not store it, the
  configuration file keeps the previous channel, presence polls run every
  100 ms whatever the DMX does. Keep it (`ConfirmRadio`, the web banner):
  saved, the next beacon tells the nodes to store it. Otherwise
  (`RevertRadio`, or the deadline) the gateway announces the way back.
  Other configuration changes are refused meanwhile.

```
SWITCH  [ 0xFF | 0 | 'C' 'H' 'A' 'N' | 'S' | ch | rate | 0     | delay_ms (LE) | check | 0 × 21 ]
BEACON  [ 0xFF | 0 | 'C' 'H' 'A' 'N' | 'B' | ch | rate | flags | 0 0           | check | 0 × 21 ]
rate: 0 = 250 kbps, 1 = 1 Mbps, 2 = 2 Mbps · flags bit 0: confirmed · check = ~(sum of bytes 4..9)
```

Firmware < 2.7 ignores both (counted in `rx_wrong_addr`) and stays on its
build channel. Bench (node 1, 250 kbps): the node followed every announced
change at once (76→40→90→40, 40→1 Mbps), an unconfirmed change came back by
itself after 30 s with nothing stored; with the gateway moved without
announcement (beacon off), the node started hunting after 4 s and was back
1-2 s after the beacon was turned on.

### Radio survey (gateway ≥ 1.13, firmware ≥ 2.8)

Finds the best channel / data rate / PA level for the rig as it stands, by
measuring every node. The nRF24L01+ has no RSSI (only RPD: above −64 dBm or
not), so the **link margin is measured by stepping the PA down**: the four
levels are 6 dB apart, and a setting that still reaches every node two
levels lower than the one used has ~12 dB to spare (people in the hall,
phones, a moved truss).

One *point* = channel × data rate × PA level:

1. On the working channel the gateway announces a **probe** (4 copies,
   40 ms apart, each giving the time left) with the dwell the point needs.
2. Gateway and nodes move to the probed setting; the gateway sends 200
   numbered **TEST** packets (a fresh test id per point), then polls every
   node (up to 3 rounds) with a SYNC whose `rgb[6]` = `'T'`: the node
   answers with how many TEST packets of that id it received, and how many
   were above −64 dBm.
3. At the end of the dwell (≤ 3.5 s) every node goes back to the channel it
   came from **by itself**, whatever it heard meanwhile (no hunting during a
   probe): a node that cannot hear the probed setting at all is never
   stranded. A node that missed the announcement just hears nothing for one
   dwell, under the 4 s that would make it hunt.

```
PROBE   [ 0xFF | 0 | 'C' 'H' 'A' 'N' | 'P' | ch | rate | 0 | delay_ms (LE) | check | dwell_ms (LE) | ~(dwell bytes) | 0 × 18 ]
TEST    [ 0xFF | 0 | 'T' 'E' 'S' 'T' | test_id | 0 × 25 ]
reply   [ 'T' | addr | token | fw | test_id | 0 | test_rx (LE16) | test_rpd (LE16) ]   (10 bytes, like the usual reply)
```

The candidate channels are the working one plus the quietest ones of a
1.5 s scan (away from the centre of Wi-Fi channels 1 / 6 / 11, spread over
0–82 so that 2 Mbps fits), 4 in all by default: 48 points, ~25 s for a
node, about a minute for 60. Nodes that did not answer the presence polls
before are left out (listed as `absent`; they would fail every point).
The LED output stops meanwhile (nodes blank after 2 s) and resumes after.

**Ranking.** A point *passes* when every node answered and the weakest
received ≥ `target_pct` (99 %). Per channel × data rate, the longest run of
passing PA levels gives the lowest level that works (`lo`); the recommended
level is `lo` + 2 (12 dB), capped by the highest passing level (higher ones
may *overload* a node close to the antenna). The recommendation is the
fastest data rate that keeps the margin (shortest bursts: 23 / 44 / 159 ms
for a full update of 60 nodes at 2M / 1M / 250k), then the larger margin,
the quieter channel, the current channel. With no setting reaching the
margin, the one with the most headroom. Repeats are sized for < 0.1 % frame
loss from the weakest node's packet loss (at least one lost packet per run
assumed: 200 perfect packets prove little). Applying the recommendation
goes through the usual 30 s trial.

Bench (node 1 at ~1 m from the PA+LNA module, 250 kbps working channel):
`min`/`low` 100 % at 250k and 1M on every channel, `high`/`max` 0.5-50 %
(**overload**, as measured by hand before); 2 Mbps 70-76 % at every level,
with no RX FIFO overflow on the node: a limit of the 2 Mbps link on this
hardware (RF-Nano), not of the firmware. Margin provable only to "≥ 6 dB"
there: the node already hears the lowest level and overloads above `low`.

---

## frame_id logic

Without a frame counter, a node cannot distinguish a new frame from a
retransmission or a late-arriving packet (common in ISM-band environments).

```
diff = (int8_t)(received.frame_id - last_frame_id)   // signed wrap arithmetic

diff == 0       →  duplicate      (discard, count rx_duplicate)
-4 <= diff < 0  →  late / reorder (discard, count rx_late)
diff < -4       →  gateway restarted, counter reset (accept, resync)
1 < diff <= 64  →  gap detected   (accept, frames_lost += diff - 1)
diff == 1       →  normal next    (accept)
```

An RX timeout also resets the tracking: the next frame is accepted whatever
its `frame_id`.

---

## Radio statistics (logged every 10 s)

```
---- Radio stats (10 s) ----
  rx_total       : total payloads pulled from radio FIFO
  rx_wrong_addr  : payloads for other nodes
  rx_for_us      : accepted + duplicate + late
    accepted      : new frames applied to LEDs
    duplicate     : same frame_id as previous
    late          : frame_id older than previous
  frames_lost    : estimated missed frames (frame_id gaps)
  sync_rx        : SYNC packets received  (sync mode | immediate)
  sync_fallback  : pending frames shown without SYNC (timeout)
----------------------------
```

---

## DMX mapping

```
CHANNELS_PER_NODE  = 10 LEDs × 3 ch = 30
```

The gateway maps each QLC+ DMX channel block to the `rgb[30]` field of
the corresponding node's packet. Multi-universe management is handled
entirely on the gateway side; nodes are unaware of DMX universes.

---

## Timeout

If no packet passes address/frame validation within **2 seconds**,
all LEDs are turned off.

---

## Build & flash

### Prerequisites

#### 1. Install arduino-cli

```bash
curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | sh
sudo mv bin/arduino-cli /usr/local/bin/
```

#### 2. Init and install AVR core

```bash
arduino-cli config init
arduino-cli core update-index
arduino-cli core install arduino:avr   # ATmega328P / Nano support
```

#### 3. Install project libraries

```bash
cd firmware
make libs   # installs FastLED and RF24
```

### Build commands

```bash
cd firmware
make compile               # compile only
make flash PORT=/dev/ttyUSB0   # compile + upload
make monitor PORT=/dev/ttyUSB0 # open serial monitor (115200 baud)
make clean                 # remove build artefacts
```

If `arduino-cli` is not found, `make` will print the full install
instructions automatically.

---

## Libraries

### Node (Arduino)

| Library | Purpose | Install name |
|---------|---------|-------------|
| FastLED | WS2812B control | `FastLED` |
| RF24    | NRF24L01+ driver | `RF24` |

### Gateway (Linux / C)

| Library | Purpose | Install |
|---------|---------|---------|
| RF24    | NRF24L01+ Linux driver (C++) | build from source — see `gateway/docs/INSTALL.md` |
| cJSON   | JSON config parsing | `sudo apt-get install libcjson-dev` |

---

## Gateway — orchgateway

### Configuration file (`/etc/orchgateway.json`)

JSON file with three sections:

```jsonc
{
  "radio": {
    "spi_device":   "/dev/spidev0.0",   // SPI bus device
    "spi_speed_hz": 10000000,            // SPI clock speed (max 10 MHz)
    "ce_pin":       25,                  // GPIO BCM pin for NRF24 CE
    "channel":      76,                  // RF channel (0-83: ISM band; 0-82 at 2mbps)
    "data_rate":    "1mbps",             // "250kbps" | "1mbps" | "2mbps"
    "pa_level":     "max",               // "min" | "low" | "high" | "max"
    "repeat_count": 1,                   // extra TX repetitions per packet
    "sync_count":   3,                   // SYNC copies after each burst (0 = no display sync)
    "poll_interval_ms": 0,               // uplink: poll one node at most this often (0 = off)
    "poll_idle_ms":     300,             // uplink: only after this long without DMX change (0 = any time)
    "poll_window_us":   2500,            // uplink: how long to wait for the reply
    "poll_only":        0,               // uplink: poll only this address (bench tests; 0 = all)
    "home_channel":     76,              // channel / data rate the node firmware is built with:
    "home_data_rate":   "1mbps",         //   lost nodes look for the beacon there
    "beacon_interval_ms": 1000           // channel beacon (0 = off: channel changes not followed)
  },
  "network": {
    "sacn_timeout_ms":     2000,         // silence → blackout threshold
    "refresh_interval_ms": 1000,         // periodic re-send interval
    "coalesce_ms":         2             // wait for the rest of a controller frame (0 = off)
  },
  "universes": [
    { "name": "universe_1", "id": 1, "multicast": "239.255.0.1", "port": 5568 }
  ],
  "nodes": [
    {
      "name":        "musician_01",
      "address":     1,                  // 1-63
      "num_leds":    10,
      "universe_id": 1,                  // which sACN universe carries this node
      "dmx_start":   1,                  // 1-indexed DMX channel in the universe
      "poll":        true                // optional: false = no presence poll for this address
    }
  ]
}
```

### DMX channel mapping

Each node occupies `num_leds × 3` consecutive DMX channels starting at
`dmx_start` within `universe_id`.

```
Node address 1: universe 1, channels 1-30   (10 LEDs)
Node address 2: universe 1, channels 31-60
...
Node address 17: universe 1, channels 481-510
Node address 18: universe 2, channels 1-30   (new universe)
```

Use QLC+ to map fixtures to the appropriate universe/start-channel.

### Sending strategy

1. **Differential**: when a sACN packet arrives and changes a node's RGB
   state, that node is transmitted via radio. The gateway waits
   `coalesce_ms` (default 2 ms) after the first change so that all universes
   of the same controller frame (QLC+ sends its 4 universes within ~0.5 ms)
   leave in a single burst: a global flash reaches every node in one pass.
2. **Refresh**: every `refresh_interval_ms` (default 1 s), all nodes that
   have been initialised but have no pending update are re-sent to
   compensate for any missed radio frames.
3. **Blackout**: if no sACN packet arrives within `sacn_timeout_ms`
   (default 2 s), all-zero packets are sent to every node.

### Radio parameters (gateway TX)

| Parameter | Value |
|-----------|-------|
| Pipe address | `0xE8E8F0F0E1` (matches node RX pipe) |
| Auto-ACK | Disabled (broadcast) |
| PA level | `pa_level` (default `max`) |
| Payload | 32 bytes fixed |
| Repeats | 1 + `repeat_count` sends per packet, interleaved |
| Display sync | `sync_count` SYNC packets after each burst |

### Data rate and output power

| `data_rate` | Air time / packet | 60-node burst (repeat 1 + 3 SYNC) |
|---|---|---|
| `1mbps` (default) | ~325 µs (362 µs average with PLL re-locks) | ~44 ms |
| `250kbps` | ~1.29 ms | ~175 ms |

250 kbps improves sensitivity (range) at the cost of 4x longer bursts: a
global change reaches the nodes ~177 ms after the DMX frame instead of
~46 ms, and the radio saturates at ~5.7 full updates per second.

**4 ms TX limit.** The nRF24L01+ PLL runs open-loop in TX mode and the
datasheet forbids staying in TX mode for more than 4 ms. Bursts are
streamed through the TX FIFO, so the gateway drains the FIFO and pulses CE
low every 3 packets at 250 kbps (12 at 1 Mbps, 24 at 2 Mbps) to re-lock the
PLL (130 µs). Measured at 250 kbps on a node ~1 m away: 90-94 % of packets
received when a whole 158 ms burst was sent in one TX stretch, 98.4 % with
the limit (the remaining difference is within the measurement error). The node
firmware must be built with the same rate (`make RADIO_RATE_KBPS=250`).

With a PA+LNA module, `pa_level` `high`/`max` overloads the receiver of a
node close to the antenna. Measured at ~1 m, 250 kbps (before the 4 ms TX
limit): `min`/`low` no overload, `high` 40 % of packets received, `max` 12 %. Keep the antenna a few metres
above/away from the nearest node, and pick the lowest level that still
covers the farthest one (range test with `tools/sacn-bench.py` and the node
`frames_lost` / `duplicate` counters).

### Statistics (logged every 30 s)

- `sacn_rx` — sACN packets received
- `sacn_skipped` — packets with no matching node / superseded
- `net_timeout_count` — number of sACN timeout events
- `radio_tx_total` — total radio packets transmitted
- `radio_tx_failed` — transmission failures
- `radio_refresh_total` — refresh packets sent
