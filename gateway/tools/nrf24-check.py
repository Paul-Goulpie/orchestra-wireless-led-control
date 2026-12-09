#!/usr/bin/env python3
"""
nrf24-check.py — Wiring self-test for an NRF24L01(+) module on a Linux SBC.

No third-party dependency: SPI through /dev/spidevX.Y ioctls (ctypes),
CE / IRQ through the libgpiod v2 command-line tools (gpioset / gpioget).

Checks, in order:
  1. SPI read  (SCK, MISO, CSN, VCC, GND)  — register reset values
  2. SPI write (MOSI)                       — write / read back RF_CH
  3. CE + TX path                           — one 32-byte packet, TX_DS flag
  4. IRQ line                               — goes LOW on TX_DS, HIGH on clear

Usage:
  nrf24-check.py [--spi /dev/spidev0.0] [--chip gpiochip0] [--ce 25] [--irq 24]
  --irq -1 skips the IRQ check.
"""

import argparse
import ctypes
import fcntl
import os
import subprocess
import sys
import time

# --- nRF24L01 registers / commands ---------------------------------------
R_REGISTER   = 0x00
W_REGISTER   = 0x20
W_TX_PAYLOAD = 0xA0
FLUSH_TX     = 0xE1
FLUSH_RX     = 0xE2
NOP          = 0xFF

CONFIG, EN_AA, EN_RXADDR, SETUP_AW, SETUP_RETR = 0x00, 0x01, 0x02, 0x03, 0x04
RF_CH, RF_SETUP, STATUS, FIFO_STATUS = 0x05, 0x06, 0x07, 0x17

TX_DS, MAX_RT, RX_DR = 1 << 5, 1 << 4, 1 << 6

# --- spidev ioctl --------------------------------------------------------
class SpiIocTransfer(ctypes.Structure):
    _fields_ = [
        ("tx_buf", ctypes.c_uint64), ("rx_buf", ctypes.c_uint64),
        ("len", ctypes.c_uint32), ("speed_hz", ctypes.c_uint32),
        ("delay_usecs", ctypes.c_uint16), ("bits_per_word", ctypes.c_uint8),
        ("cs_change", ctypes.c_uint8), ("tx_nbits", ctypes.c_uint8),
        ("rx_nbits", ctypes.c_uint8), ("word_delay_usecs", ctypes.c_uint8),
        ("pad", ctypes.c_uint8),
    ]

SPI_IOC_MESSAGE_1 = 0x40206B00  # _IOW('k', 0, char[32])
SPI_IOC_WR_MODE   = 0x40016B01  # _IOW('k', 1, __u8)


class Spi:
    def __init__(self, dev, speed_hz=1_000_000):
        self.fd = os.open(dev, os.O_RDWR)
        self.speed = speed_hz
        fcntl.ioctl(self.fd, SPI_IOC_WR_MODE, bytes([0]))  # SPI mode 0

    def xfer(self, data):
        n = len(data)
        tx = (ctypes.c_uint8 * n)(*data)
        rx = (ctypes.c_uint8 * n)()
        t = SpiIocTransfer(tx_buf=ctypes.addressof(tx),
                           rx_buf=ctypes.addressof(rx),
                           len=n, speed_hz=self.speed, bits_per_word=8)
        fcntl.ioctl(self.fd, SPI_IOC_MESSAGE_1, t)
        return bytes(rx)


class Nrf:
    def __init__(self, spi):
        self.spi = spi

    def read(self, reg):
        return self.spi.xfer([R_REGISTER | reg, NOP])[1]

    def write(self, reg, val):
        self.spi.xfer([W_REGISTER | reg, val])

    def cmd(self, c, payload=()):
        return self.spi.xfer([c, *payload])[0]  # first byte = STATUS


# --- GPIO via libgpiod v2 tools ------------------------------------------
def gpio_get(chip, line):
    out = subprocess.run(["gpioget", "-c", chip, "--numeric", str(line)],
                         capture_output=True, text=True, check=True)
    return int(out.stdout.strip())


def gpio_pulse_high(chip, line, ms=1):
    # Drive HIGH, toggle LOW after `ms`, then exit (trailing 0 period).
    subprocess.run(["gpioset", "-c", chip, "-t", f"{ms}ms,0", f"{line}=1"],
                   check=True)


def gpio_set_low(chip, line):
    subprocess.run(["gpioset", "-c", chip, "-t", "0", f"{line}=0"], check=True)


# --- Reporting -----------------------------------------------------------
failures = 0

def check(ok, label, detail=""):
    global failures
    print(f"  [{'OK  ' if ok else 'FAIL'}] {label}" + (f"  ({detail})" if detail else ""))
    if not ok:
        failures += 1
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--spi", default="/dev/spidev0.0")
    ap.add_argument("--chip", default="gpiochip0")
    ap.add_argument("--ce", type=int, default=25, help="CE line (BCM)")
    ap.add_argument("--irq", type=int, default=24, help="IRQ line (BCM), -1 = skip")
    ap.add_argument("--speed", type=int, default=1_000_000, help="SPI clock (Hz)")
    a = ap.parse_args()

    nrf = Nrf(Spi(a.spi, a.speed))
    gpio_set_low(a.chip, a.ce)

    # ---------------------------------------------------------------- 1
    print("1. SPI read (SCK / MISO / CSN / power)")
    regs = {n: nrf.read(r) for n, r in
            [("CONFIG", CONFIG), ("EN_AA", EN_AA), ("SETUP_AW", SETUP_AW),
             ("RF_CH", RF_CH), ("RF_SETUP", RF_SETUP), ("STATUS", STATUS)]}
    print("     " + "  ".join(f"{k}=0x{v:02X}" for k, v in regs.items()))
    if all(v == 0x00 for v in regs.values()):
        check(False, "chip answers", "all 0x00: MISO stuck low, no power or CSN/SCK not connected")
        return 1
    if all(v == 0xFF for v in regs.values()):
        check(False, "chip answers", "all 0xFF: MISO floating, no power or wrong pin")
        return 1
    check(regs["SETUP_AW"] in (1, 2, 3), "SETUP_AW valid", f"0x{regs['SETUP_AW']:02X}")
    check(regs["STATUS"] & 0x80 == 0, "STATUS bit 7 reads 0", f"0x{regs['STATUS']:02X}")

    # ---------------------------------------------------------------- 2
    print("2. SPI write (MOSI)")
    ok = True
    for v in (0x2A, 0x55, 76):
        nrf.write(RF_CH, v)
        rb = nrf.read(RF_CH)
        ok &= check(rb == v, f"RF_CH write 0x{v:02X} / read back", f"0x{rb:02X}")
    if not ok:
        print("     → MOSI not connected or SPI signal integrity issue "
              "(try --speed 250000, shorter wires)")
        return 1

    # ---------------------------------------------------------------- 3
    print("3. CE + TX path (one 32-byte packet, channel 76, no ACK)")
    nrf.write(EN_AA, 0x00)          # no auto-ack → TX_DS right after sending
    nrf.write(SETUP_RETR, 0x00)
    nrf.write(RF_SETUP, 0x06)       # 1 Mbps, 0 dBm
    nrf.write(STATUS, TX_DS | MAX_RT | RX_DR)
    nrf.cmd(FLUSH_TX)
    nrf.write(CONFIG, 0x0E)         # PWR_UP, CRC 16, PRIM_TX
    time.sleep(0.005)               # power-up (Tpd2stby)
    nrf.cmd(W_TX_PAYLOAD, b"orchestra-nrf24-check".ljust(32, b"\0"))

    st = nrf.read(STATUS)
    check(not (st & TX_DS), "TX_DS clear before CE pulse", f"STATUS=0x{st:02X}")
    if a.irq >= 0:
        lvl = gpio_get(a.chip, a.irq)
        check(lvl == 1, "IRQ HIGH at rest", f"level={lvl}")

    gpio_pulse_high(a.chip, a.ce, 1)
    time.sleep(0.002)
    st = nrf.read(STATUS)
    tx_ok = check(bool(st & TX_DS), "TX_DS set after CE pulse", f"STATUS=0x{st:02X}")
    if not tx_ok:
        print("     → CE not connected / wrong GPIO, or module brown-out "
              "(add 10–100 µF across VCC/GND)")

    # ---------------------------------------------------------------- 4
    if a.irq >= 0:
        print("4. IRQ line")
        if tx_ok:
            lvl = gpio_get(a.chip, a.irq)
            check(lvl == 0, "IRQ LOW while TX_DS pending", f"level={lvl}")
        nrf.write(STATUS, TX_DS | MAX_RT | RX_DR)
        lvl = gpio_get(a.chip, a.irq)
        check(lvl == 1, "IRQ HIGH after flags cleared", f"level={lvl}")

    # cleanup: power down
    nrf.write(CONFIG, 0x08)
    nrf.cmd(FLUSH_TX)

    print()
    print("RESULT:", "all checks passed" if failures == 0 else f"{failures} check(s) failed")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
