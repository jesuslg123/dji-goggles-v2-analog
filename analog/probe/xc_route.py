# SPDX-License-Identifier: GPL-2.0-only
"""Isolated XC4500 selector candidates for offline disassembly and host replay."""
import argparse
from itertools import product
import json
from pathlib import Path
import struct

from xc_filter_ops import packet
from xc_products import verify_packets
from xc_observe import NAMES, classify


def permute(src, dst):
    """Fixed vi8 selector. Keep both data operands distinct from it."""
    if any(type(r) is not int or r not in range(12) or r == 8 for r in (src, dst)):
        raise ValueError("invalid permutation register")
    # Compact firmware form: the old EF77...38E0 extension returned zeros
    # on silicon.
    raw = struct.pack(">HH", 0xaf77, 0x0400 | (src << 11) | dst)
    return raw, f"VA.vpermutew{{8op,cfgi8}} vi{src},vi{dst}[0]"


def trans(a, b, d, offset):
    """Decode-only alternative. No lane behavior assumed."""
    if any(type(r) is not int or r not in range(12) for r in (a, b, d)):
        raise ValueError("invalid transpose register")
    if type(offset) is not int or offset not in range(8):
        raise ValueError("invalid transpose offset")
    word = 0xfeec400c | (a << 5) | (d << 9) | ((offset & 4) << 2) | (offset & 3)
    return (word.to_bytes(4, "big") + bytes((0x38, 0xe0 | b)),
            f"VB.vtransx{{2vec,2op}} vi{a},vi{b},#0x{offset:X},vi{d}[0]")


def cases():
    regs = [r for r in range(12) if r != 8]
    for src, dst in product(regs, repeat=2):
        yield permute(src, dst)
    for args in product(range(12), range(12), range(12), range(8)):
        yield trans(*args)


def routing(layout):
    if sorted(layout) != sorted(NAMES):
        raise ValueError("need a permutation of all 16 product components")
    # Simulated vmpyx outputs, indexing [re0..7, im0..7].
    dest = [NAMES.index(name)//2 + (8 if name.startswith("im") else 0)
            for name in layout]
    # FIR consumes four complex pairs per register, even and odd separately.
    even = [layout.index(name) for j in range(0, 8, 2) for name in NAMES[2*j:2*j+2]]
    odd = [layout.index(name) for j in range(1, 8, 2) for name in NAMES[2*j:2*j+2]]
    return dest[:8], dest[8:], even, odd


def plan(layout):
    """Fold FIR reordering into the two input gathers when pairs stay together."""
    a, b, even, odd = routing(layout)
    # Position of the real component determines the product lane. Sorting
    # these positions by FIR order assigns each lane its chronological time.
    times = list(range(8))
    if all(layout[j].startswith("re") and layout[j+1] == "im"+layout[j][2:]
           for j in range(0, 16, 2)):
        for lane, time in zip((a+b)[::2], (0, 2, 4, 6, 1, 3, 5, 7)):
            times[lane] = time
        even, odd = list(range(8)), list(range(8, 16))
    lag = [0 if t == 0 else 8 + times.index(t-1) for t in times]
    return times, lag, (a, b, even, odd)


def routes(layout):
    times, lag, (_, _, even, odd) = plan(layout)
    return {
        "raw_even": [2*t for t in times],
        "raw_odd": [2*t+1 for t in times],
        "previous_iq": lag,
        "product_even": even,
        "product_odd": odd,
        "fir_left": [0, 1, *range(8, 14)],
    }


def lower(indices):
    """vi1/vi2 input, vi8 configuration, vi9 masks. Return (cfg,mask,ops,result)."""
    if len(indices) != 8 or any(type(i) is not int or i not in range(16) for i in indices):
        raise ValueError("expected eight word selectors in 0..15")
    # Two four-bit halfword indices per word, low half first. Packing is
    # a hypothesis to check against a real simulator.
    cfg = sum(((i % 8)*2 + h) << (8*j + 4*h)
              for j, i in enumerate(indices) for h in range(2))
    mask = tuple(0xffffffff if i >= 8 else 0 for i in indices)
    ops = []
    a, b = 1, 2
    # Only the lanes selected from a given source need to be aligned.
    if any(i < 8 and i != j for j, i in enumerate(indices)):
        ops.append(permute(1, 3))
        a = 3
    if any(i >= 8 and i != j+8 for j, i in enumerate(indices)):
        ops.append(permute(2, 4))
        b = 4
    if not any(mask) or all(mask):
        return cfg, mask, ops, b if all(mask) else a
    ops.extend([packet("vxor", a, b, 5), packet("vand", 5, 9, 6),
                packet("vxor", a, 6, 7)])
    return cfg, mask, ops, 7


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path, help="TRACE32 system directory")
    parser.add_argument("--worksheet", type=Path, help="otherwise use synthetic pair order")
    args = parser.parse_args()
    layout = NAMES
    if args.worksheet:
        try:
            results = classify(json.loads(args.worksheet.read_text()))
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        if len(results) != 1 or results[0][:3] != ("wrap32", 1, False):
            parser.error("worksheet does not match Watch /4 arithmetic")
        layout = results[0][3]
    print("Independent selectors, synthetic layout" if not args.worksheet else
          "Independent selectors, worksheet layout")
    tests = []
    for name, indices in routes(layout).items():
        cfg, mask, ops, result = lower(indices)
        print(name, f"vi8={cfg:016x}", "vi9=" + "".join(str(int(bool(v))) for v in mask),
              f"result=vi{result}")
        for _, line in ops:
            print("  ", line)
        tests.extend(ops)
    if args.verify:
        forms = list(cases())
        verify_packets(args.verify.resolve(strict=True), forms + tests)
        print(f"{len(forms)} forms and {len(tests)} selector operations matched (decode only)")
