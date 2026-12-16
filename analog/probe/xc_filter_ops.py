# SPDX-License-Identifier: GPL-2.0-only
"""Logical XC4500 arithmetic for Watch /4. Register packing is external."""
import argparse
from itertools import product
from pathlib import Path

from xc_products import verify_packets


BINARY = {"vadd32": 0xfee40000, "vadd16": 0xfee44000,
          "vand": 0xfee58000, "vxor": 0xfee64000}
SHIFT = {"vshiftw": (0xfeda0000, "vc0"), "vshift": (0xfecc0000, "vc0l")}

# Inputs vi1 and vi2 contain even and odd IQ pairs. vc0 = -1.
# floor((a+b)/2) = (a & b) + ((a ^ b) >> 1), including negative odd sums.
AVERAGE = (("vand", 1, 2, 3), ("vxor", 1, 2, 4),
           ("vshiftw", 4, None, 5), ("vadd16", 3, 5, 6))

# Each input is eight signed words (four complex pairs). vc0l = -3.
# vi1 holds carry,p1,p3,p5, vi2 holds p0,p2,p4,p6, vi3 holds p1,p3,p5,p7.
FIR = (("vshift", 1, None, 4), ("vshift", 2, None, 5),
       ("vshift", 3, None, 6), ("vadd32", 4, 6, 7),
       ("vadd32", 5, 5, 8), ("vadd32", 7, 8, 9))


def packet(op, a, b, d):
    regs = (a, d) if b is None else (a, b, d)
    if any(type(r) is not int or not 0 <= r < 12 for r in regs):
        raise ValueError("expected vi0..vi11")
    if op in BINARY and b is not None:
        base = BINARY[op]
        operand = f"vi{b}[0]"
        flags = "8op"
    elif op in SHIFT and b is None:
        base, operand = SHIFT[op]
        flags = "8op,ar"
    else:
        raise ValueError("unsupported operation or operand count")
    word = base | (d << 9) | (a << 5) | (7 << 2)
    raw = word.to_bytes(4, "big") + bytes((0x38, 0xe0 | (b or 0)))
    return raw, f"VB.{op}{{{flags}}} vi{a}[0],{operand},vi{d}[0]"


def cases():
    for op, a, b, d in product(BINARY, range(12), range(12), range(12)):
        yield packet(op, a, b, d)
    for op, a, d in product(SHIFT, range(12), range(12)):
        yield packet(op, a, None, d)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path, help="TRACE32 files directory on macOS")
    args = parser.parse_args()
    if args.verify:
        tests = list(cases())
        verify_packets(args.verify.resolve(strict=True), tests)
        print(f"{len(tests)} arithmetic forms matched (decode only)")
    for title, graph in (("IQ average, vc0=-1", AVERAGE), ("FIR, vc0l=-3", FIR)):
        print(title)
        for args_op in graph:
            print(packet(*args_op)[1])
