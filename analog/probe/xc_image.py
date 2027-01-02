#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack all that both XC4500 need for live video into one file, for view/analog_dsp.c.

    xc_image.py OUTPUT [--big]

XCI1 was the same with 32,768 records in the ring of core #0: its loop would write over the DVR's memory.

Only code and tables of this project. The file: "XCI2", number of pieces, then for each piece its kind, address,
size in memory, size in the file, and entry address (code only) or 0; then the data of all pieces; then the sum of all
words before. All are 32-bit little-endian words. What the file does not give of a piece is zero.
"""
import argparse
from pathlib import Path
import struct

import xc_bench_stub as stub
import xc_big_loop as big_loop
import xc_draw_loop as draw_loop
import xc_line_draw as draw
import xc_live_stub as live
from xc_idle_stub import hook
from xc_native_image import hw_image
from xc_native_short import build

KERNEL, LOOP, HOOK = 0x11E60000, 0x11EF2000, 0x11EFA000     # core #0
HOOK_2, LOOP_2 = 0x11E98000, 0x11E9C000                     # core #1
DTCM_1, DTCM_2 = 0xF8800000, 0xF9000000
HOOK_BIG = 0x11EE0000                                       # core #1 for the bigger picture
CODE, ZEROED, KEPT = 1, 2, 3    # ZEROED must be all zero before, and is afterwards. KEPT is put back.


def second_core(big):
    """The pieces of core #1. No address has other code in the two files, or the loader would refuse one of them until
    the goggles are switched off."""
    back = draw_loop.SECOND.wait_loop[0]
    if big:
        size = big_loop.place() - draw_loop.DATA
        start = hook(HOOK_BIG, big_loop.LOOPS[big_loop.FIRST], draw_loop.SECOND)
        numbers = big_loop.tables()[1]
        return ([(CODE, at, raw, len(raw), 0) for at, raw in zip(big_loop.LOOPS, big_loop.loops(back))]
                + [(CODE, big_loop.TABLES, numbers, len(numbers), 0), (CODE, HOOK_BIG, start, len(start), 0x11FB1990),
                   (KEPT, DTCM_2 + draw_loop.DATA, b"", size, 0)])
    second = bytearray(draw_loop.place() - draw_loop.DATA)
    rows = draw_loop.assemble()[1]
    second[draw.SIZE:draw.SIZE + len(rows)] = rows
    second[draw.STATE:draw.STATE + 768] = b"\x80"*768       # colour of the line before the first: none
    raw, start = draw_loop.loop(LOOP_2, back), hook(HOOK_2, LOOP_2, draw_loop.SECOND)
    return [(CODE, LOOP_2, raw, len(raw), 0), (CODE, HOOK_2, start, len(start), 0x11FB1990),
            (KEPT, DTCM_2 + draw_loop.DATA, bytes(second), len(second), 0)]


def pieces(big=False):
    """[(kind, address, bytes of the file, size in memory, entry address)]"""
    kernel, table, _ = build(True)
    kernel = hw_image(kernel)
    first = bytearray(stub.SHORT_SIZE)
    first[stub.SHORT[1]:stub.SHORT[1] + len(table)] = table
    loop = live.loop(LOOP, KERNEL, None, "video", True)
    *second, memory = second_core(big)
    return [(CODE, KERNEL, kernel, len(kernel), 0),
            (CODE, LOOP, loop, len(loop), 0),
            (CODE, HOOK, hook(HOOK, LOOP), len(hook(HOOK, LOOP)), 0x11AB1480),
            *second,
            (ZEROED, DTCM_1 + live.WORK, b"", 2784, 0),
            (ZEROED, DTCM_1 + live.DATA, bytes(first), 0x1480, 0),
            (ZEROED, DTCM_1 + live.SAVED, b"", 4*live.CHUNKS, 0),
            memory]


def image(big=False):
    every = pieces(big)
    for _, address, data, size, _ in every:
        if address % 4 or len(data) % 4 or size % 4 or len(data) > size:
            raise ValueError("whole words only")
    raw = b"XCI2" + struct.pack("<I", len(every))
    raw += b"".join(struct.pack("<5I", kind, address, size, len(data), entry) for kind, address, data, size, entry in every)
    raw += b"".join(data for _, _, data, _, _ in every)
    return raw + struct.pack("<I", sum(struct.unpack(f"<{len(raw)//4}I", raw)) & 0xFFFFFFFF)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output", type=Path)
    parser.add_argument("--big", action="store_true", help="for the bigger picture (docs/big-picture.md)")
    args = parser.parse_args()
    raw = image(args.big)
    args.output.write_bytes(raw)
    print(args.output, len(raw), "bytes")
