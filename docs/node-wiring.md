# Node Wiring — RF-Nano + WS2812B strip

This document describes how to wire a WS2812B LED strip to an RF-Nano node,
with the strip powered by a **bench (lab) power supply** while the RF-Nano
stays on USB for power and UART logging.

---

## LED strip reference

| Parameter | Value |
|-----------|-------|
| Chip | WS2812B (5050 RGB, integrated driver per LED) |
| Supply voltage | **5 V only** (3.5 – 5.3 V) |
| Density | 144 LEDs/m (10 LEDs ≈ 7 cm) |
| PCB | Black, IP65 |
| Color order | GRB |

> The vendor label reads "DC5V/12V": this is a generic listing title covering
> several variants. The strip itself is **DC5V** (see "Emitting Color: DC5V").
> **Never apply 12 V** — every LED would be destroyed instantly.

### Wire identification

The strip input end (arrows on the PCB point *away* from it) carries two sets
of wires:

| Set | Wire | Signal |
|-----|------|--------|
| JST SM 3-pin connector | Green | DIN (data) |
| | White | GND |
| | Red | +5 V |
| Separate pair (power injection) | Red | +5 V |
| | White | GND |

Both reds and both whites are soldered to the **same pads** on the strip.
The JST connector is intended for daisy-chaining strips (thin wires, ~3 A max);
the separate pair is meant to bring power directly to the strip.

> Colors vary between vendors: always check the `5V / DIN / GND` markings on
> the copper pads, or measure with a multimeter, before connecting.

---

## Bill of materials (per node)

| Part | Value | Role |
|------|-------|------|
| Series resistor | 330 Ω (300 – 470 Ω) | Damps ringing on DIN, limits current into an unpowered strip |
| Pull-down resistor | 10 kΩ (4.7 – 10 kΩ) | Keeps DIN low while the RF-Nano is off or booting |
| Bulk capacitor | 1000 µF (470 – 1000 µF), **≥ 10 V**, aluminium electrolytic | Absorbs power-on inrush and current spikes |

> Do not use a tantalum capacitor for the bulk capacitor: it handles inrush
> poorly and fails short-circuit. No extra 100 nF ceramic is needed — each
> WS2812B already has its own decoupling capacitor on the strip.

---

## Bench wiring — lab supply for the strip, USB for the RF-Nano

```
  ┌─────────────┐                          JST connector
  │   RF-Nano   │                          ┌──────────────────┐
  │ (USB → PC)  │       330 Ω              │                  │
  │          A0 ├───────/\/\/\──────┬──────┤ DIN   (green)    │
  │             │                   │      │                  │
  │             │                 10 kΩ    │                  │
  │             │                   │      │                  │
  │         GND ├───────────────────┴──────┤ GND   (white)    │
  │             │                          │                  │
  │          5V │ (not connected)    ✗─────┤ +5V   (red)      │ ← insulate
  └─────────────┘                          │                  │
                                           │   WS2812B strip  │
                                           │                  │
  ┌─────────────┐                          │  power injection │
  │  Lab supply │                          │  pair            │
  │   5.00 V    │                          │                  │
  │  limit 1 A  │                          │                  │
  │         (+) ├──────────────┬───────────┤ +5V   (red)      │
  │             │            + │           │                  │
  │             │           ═══╧═══ 1000 µF│                  │
  │             │           ═══╤═══        │                  │
  │         (−) ├──────────────┴───────────┤ GND   (white)    │
  └─────────────┘                          └──────────────────┘
```

### Rules

1. **Lab supply +5 V goes to the strip only.** Never connect it to the RF-Nano
   `5V` pin while USB is plugged in: two sources would end up in parallel.
2. **The JST red wire stays unconnected** — insulate it (heat-shrink or tape).
3. **Grounds must be common.** RF-Nano GND, lab supply (−) and strip GND are
   tied together. With this wiring the common point is the strip PCB itself:
   the JST white wire (to RF-Nano GND) and the injection white wire
   (to supply −) share the same pad.
4. **330 Ω and 10 kΩ go on the strip side**, as close to DIN as possible.
5. **Bulk capacitor across the strip power input**, as close as possible to
   the strip. Mind the polarity: long lead = +, the stripe marked "−" = GND.
   A reversed electrolytic heats up, swells and can burst.

### Lab supply settings

| Setting | Value |
|---------|-------|
| Voltage | **5.00 V** — set it *before* connecting the strip, never above 5.3 V |
| Current limit | **~1 A** for a 10-LED node |

The supply must stay in **CV** mode. If it drops into **CC** (current
limiting), the voltage sags: check the wiring.

### Power-up sequence

1. Switch the lab supply on (strip).
2. Plug the USB cable (RF-Nano), then open the serial monitor (`make monitor`).

Power down in reverse order. This is not critical thanks to the 330 Ω
resistor, but it is good practice.

---

## Power budget

| Load | Current |
|------|---------|
| RF-Nano + NRF24L01+ (RX) | ~30 – 40 mA |
| WS2812B quiescent (per LED, even when off) | ~0.5 – 1 mA |
| WS2812B full white (per LED), datasheet worst case | ~60 mA |
| WS2812B full white (per LED), measured on this strip | **~32 – 38 mA** |
| 10 LEDs full white (DMX 255, firmware ≥ 2.4.0: no brightness cap) | **~0.35 A** measured (0.6 A worst case) |
| Uncut 144-LED strip, idle | ~70 – 140 mA |
| Uncut 144-LED strip, full white | ~5 A extrapolated (8.6 A worst case) |

Bench measurement (firmware 2.4.0, QLC+ full white 255 on the 10 node LEDs,
uncut 144-LED strip, RF-Nano also on the lab supply): **0.481 A at 5 V**.
Minus the RF-Nano (~35 mA) and the 134 idle LEDs (~70 – 130 mA), the 10 lit
LEDs draw ~0.32 – 0.38 A. Size a node supply (battery, 5 V converter) for
**~0.5 A** with margin; full white is the worst case, a single saturated
colour draws about a third of it.

USB 2.0 delivers 500 mA at most: powering the strip from the RF-Nano `5V`
pin is only acceptable for the test chase or moderate colors. Full white on
10 LEDs browns out the board and drops the UART link — hence the lab supply.

### Logic levels

On USB, the RF-Nano runs at ~4.6 V (after its input diode) while the strip
runs at 5.0 V. The WS2812B logic-high threshold is 0.7 × VDD = 3.5 V; A0
outputs ~4.6 V (~4.45 V after the 330 Ω / 10 kΩ divider): comfortable margin,
no level shifter needed.

---

## Ghost LEDs at power-up

If the strip is powered while DIN is floating (RF-Nano off, or bootloader
still running with A0 as an input), noise can be latched as a random frame:
LEDs light up in fixed random colors. The 10 kΩ pull-down prevents most of
these glitches.

The firmware only drives `NUM_LEDS` (10) LEDs. On an **uncut** strip, LEDs
11 – 144 are never rewritten and keep any glitch state until the strip is
power-cycled — and still draw their quiescent current.
**Cut the strip after the 10th LED** (on the copper pad line between two
LEDs) for the final assembly.

---

## Bench checks

| Check | How |
|-------|-----|
| Wiring / LED order | Jumper D2 to GND → test-mode chase (color changes each lap) |
| Power path at full load | Flash a full-white test sketch, check the supply stays in CV at ~0.6 A |
| Heat | 5050 LEDs heat quickly at full white — avoid long runs without heat-sinking |
