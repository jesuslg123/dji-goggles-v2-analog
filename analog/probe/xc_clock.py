# SPDX-License-Identifier: GPL-2.0-only
"""Loops that separate the XC4500 clock, code fetch and load cost.

Each image is a kernel for xc_bench_stub.py. It reads at most the first row of
the r0 buffer and writes no memory. Compare time per packet between loops:
nop runs 8 packets per 16-byte line, wide 2.7, and load adds a 32-byte read.
"""
import argparse
from pathlib import Path
import struct

from xc_filter_ops import packet
from xc_native_image import hw_image
from xc_packets import NOP, load_raw

RET = bytes.fromhex("3c1f")
WIDE = packet("vand", 1, 8, 4)[0]       # 6 bytes, registers only
LOAD = load_raw(0, 4, 0)                # r0 stays on its first row
# name: (instruction, copies per pass, passes)
LOOPS = {"nop": (NOP, 256, 128), "nop_short": (NOP, 256, 32),
         "wide": (WIDE, 64, 128), "load": (LOAD, 64, 128)}


def loop(name):
    """Return (code, packets issued by the loop)."""
    raw, copies, passes = LOOPS[name]
    body = raw*copies
    end = 6 + len(body) + len(NOP)      # the endpoint is the second NOP
    header = 0xd8000000 | (end >> 1) << 7 | (passes - 1)
    code = struct.pack(">I", header) + b"\x38\x00" + body + NOP*2 + NOP*6 + RET
    return code, (copies + 2)*passes


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    for name in LOOPS:
        code, count = loop(name)
        (args.directory / f"{name}.bin").write_bytes(hw_image(code))
        print(f"{name}: {len(code)} bytes, {count} packets")
