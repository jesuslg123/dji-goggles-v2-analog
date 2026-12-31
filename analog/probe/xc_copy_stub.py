#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import struct
import sys
from pathlib import Path

XCS_MAILBOX = 0x11FB7000
XCS_HEARTBEAT = 0x11FB7008


def u16(v):
    return struct.pack(">H", v & 0xFFFF)


def abs_prefix(addr):
    assert addr % 8 == 0
    imm = addr >> 3
    return [0xF800 | ((imm >> 16) & 0xFF), imm & 0xFFFF]


def ld_abs(addr, op_hi):
    return abs_prefix(addr) + [op_hi & 0xFFFF, 0x0083]


def st_abs(addr, src):
    return abs_prefix(addr) + [0x8739, src & 0xFFFF]


def stub_units():
    # All five instructions individually verified in the TRACE32 simulator
    # (2026-12-27 session; see docs/xc4500-hook-surface.md):
    #   SC.mov #0x11FB7000,r3     F801 1FB7 B3B4 0003
    #   LS1.ld{w} [#0xA968],a0h   F800 02A5 A731 0143
    #       (4th unit = reg<<11 | offset6<<3 | mode; A968 = base A940 + 0x28)
    #   LS0.st{dw} a0,(r3)+s0     48D8  (post-update store; s0 bump undone
    #       by re-issuing the movi)
    #   SC.mov #0x11FB7000,r3     F801 1FB7 B3B4 0003  (re-arm pointer)
    #   SQ.ret                    3C1F
    return [
        0xF801, 0x1FB7, 0xB3B4, 0x0003,
        0xF800, 0x02A5, 0xA731, 0x0143,
        0x48D8,
        0xF801, 0x1FB7, 0xB3B4, 0x0003,
        0x3C1F,
    ]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, default=Path("/tmp/xc_copy_stub.bin"))
    args = parser.parse_args()
    units = stub_units()
    # Program memory stores each 16-byte group byte-reversed (same layout
    # the image loader uses; verified in TRACE32: logical u16 F800 02A5 ...
    # appears on the wire as 00 0F A5 02 ...).
    logical = b"".join(u16(x) for x in units)
    pad = logical + bytes(-len(logical) % 16)
    raw = b"".join(pad[i:i + 16][::-1] for i in range(0, len(pad), 16))
    args.bin.write_bytes(raw)
    print(len(units), "units", len(raw), "bytes ->", args.bin)
    print("units:", " ".join("%04X" % x for x in units))
    return 0


if __name__ == "__main__":
    sys.exit(main())
