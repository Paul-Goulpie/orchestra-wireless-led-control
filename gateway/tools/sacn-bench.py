#!/usr/bin/env python3
"""
sacn-bench.py — minimal sACN (E1.31) sender to benchmark orchgateway.

Sends full 512-slot DMX universes to the standard multicast groups
(239.255.<hi>.<lo>, port 5568) without any dependency.

Patterns:
  static  every slot at --level, never changes (exercises the refresh path)
  change  every slot changes on every frame (worst case: all nodes dirty)
  chase   a colour chase moving one node per frame (realistic light show)
  flash   all slots toggle between 0 and --level every --flash-period seconds
          (global flash: every node changes in the same frame, radio idle
          in between)

Run it against universes the production controller does not use, e.g. with a
gateway test config remapped to universes 11-14:

  ./sacn-bench.py --universes 11-14 --pattern change --rate 44
"""

import argparse
import socket
import struct
import time
import uuid

ACN_ID = b"ASC-E1.17\x00\x00\x00"
PORT = 5568


def parse_universes(text):
    out = []
    for part in text.split(","):
        if "-" in part:
            lo, hi = part.split("-")
            out.extend(range(int(lo), int(hi) + 1))
        else:
            out.append(int(part))
    return out


def e131_packet(cid, name, universe, seq, slots, priority=100):
    """Build an E1.31 data packet carrying start code 0 + `slots` (512 bytes)."""
    dmp = struct.pack("!HBBHHH", 0x7000 | (10 + 1 + len(slots)),
                      0x02, 0xA1, 0x0000, 0x0001, 1 + len(slots))
    dmp += b"\x00" + slots
    framing_len = 77 + len(dmp)
    framing = struct.pack("!HI", 0x7000 | framing_len, 0x00000002)
    framing += name.encode()[:63].ljust(64, b"\x00")
    framing += struct.pack("!BHBBH", priority, 0, seq & 0xFF, 0, universe)
    root_len = 22 + framing_len
    root = struct.pack("!HH", 0x0010, 0x0000) + ACN_ID
    root += struct.pack("!HI", 0x7000 | root_len, 0x00000004) + cid
    return root + framing + dmp


def frame_slots(pattern, frame, universe_index, level, flash_frames=1):
    if pattern == "flash":
        return bytes([level if (frame // flash_frames) % 2 else 0]) * 512
    if pattern == "static":
        return bytes([level]) * 512
    if pattern == "change":
        # Different value on every frame, never 0 (keeps nodes "initialized")
        return bytes([1 + (frame % 254)]) * 512
    # chase: one lit node (30 slots) moving through 17 nodes per universe
    buf = bytearray(512)
    node = (frame + universe_index * 5) % 17
    hue = (frame // 17) % 3
    for led in range(10):
        buf[node * 30 + led * 3 + hue] = level
    return bytes(buf)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--universes", default="11-14", help="e.g. 1-4 or 11,12 (default 11-14)")
    ap.add_argument("--pattern", choices=("static", "change", "chase", "flash"), default="change")
    ap.add_argument("--rate", type=float, default=44.0, help="frames per second (default 44)")
    ap.add_argument("--level", type=int, default=32, help="slot level for static/chase")
    ap.add_argument("--flash-period", type=float, default=0.5,
                    help="seconds between two flash toggles (default 0.5)")
    ap.add_argument("--duration", type=float, default=0, help="seconds, 0 = forever")
    ap.add_argument("--iface", default="", help="source IPv4 address for multicast")
    args = ap.parse_args()

    universes = parse_universes(args.universes)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 1)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    if args.iface:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(args.iface))

    cid = uuid.uuid4().bytes
    period = 1.0 / args.rate
    flash_frames = max(1, round(args.flash_period * args.rate))
    start = next_t = time.monotonic()
    frame = 0
    print(f"sACN bench: universes {universes}, pattern {args.pattern}, {args.rate} fps")
    try:
        while not args.duration or time.monotonic() - start < args.duration:
            for idx, uni in enumerate(universes):
                pkt = e131_packet(cid, "sacn-bench", uni, frame,
                                  frame_slots(args.pattern, frame, idx, args.level,
                                              flash_frames))
                sock.sendto(pkt, (f"239.255.{uni >> 8}.{uni & 0xFF}", PORT))
            frame += 1
            next_t += period
            delay = next_t - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            else:
                next_t = time.monotonic()
    except KeyboardInterrupt:
        pass
    print(f"sent {frame} frames")


if __name__ == "__main__":
    main()
