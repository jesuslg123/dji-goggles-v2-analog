#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack all that both XC4500 need for live video into one file, for view/analog_dsp.c.

    xc_image.py OUTPUT [--both]

--both: core #0 adds the radio's two receive rings (xc_native_sum.py).
Only code and tables of this project. The file: "XCI1", number of pieces, then for each piece its kind, address,
size in memory, size in the file, and entry address (code only) or 0; then the data of all pieces; then the sum of all
words before. All are 32-bit little-endian words. What the file does not give of a piece is zero.
"""
import argparse
from pathlib import Path
import struct

import xc_bench_stub as stub
import xc_draw_loop as draw_loop
import xc_line_draw as draw
import xc_live_stub as live
import xc_native_sum
from xc_idle_stub import hook
from xc_native_image import hw_image
from xc_native_short import build

KERNEL, LOOP, HOOK = 0x11E60000, 0x11EF2000, 0x11EFA000     # core #0
HOOK_2, LOOP_2 = 0x11E98000, 0x11E9C000                     # core #1
DTCM_1, DTCM_2 = 0xF8800000, 0xF9000000
CODE, ZEROED, KEPT = 1, 2, 3    # ZEROED must be all zero before, and is afterwards. KEPT is put back.


def pieces(both=False):
    """[(kind, address, bytes of the file, size in memory, entry address)]"""
    kernel, table, _ = xc_native_sum.build() if both else build(True)
    kernel = hw_image(kernel)
    first = bytearray(stub.SHORT_SIZE)
    first[stub.SHORT[1]:stub.SHORT[1] + len(table)] = table
    loop = live.loop(LOOP, KERNEL, None, "video", True, both)
    second = bytearray(draw_loop.place() - draw_loop.DATA)
    rows = draw_loop.assemble()[1]
    second[draw.SIZE:draw.SIZE + len(rows)] = rows
    second[draw.STATE:draw.STATE + 768] = b"\x80"*768       # colour of the line before the first: none
    return [(CODE, KERNEL, kernel, len(kernel), 0),
            (CODE, LOOP, loop, len(loop), 0),
            (CODE, HOOK, hook(HOOK, LOOP), len(hook(HOOK, LOOP)), 0x11AB1480),
            (CODE, LOOP_2, raw := draw_loop.loop(LOOP_2, draw_loop.SECOND.wait_loop[0]), len(raw), 0),
            (CODE, HOOK_2, raw := hook(HOOK_2, LOOP_2, draw_loop.SECOND), len(raw), 0x11FB1990),
            (ZEROED, DTCM_1 + live.WORK, b"", 2784, 0),
            (ZEROED, DTCM_1 + live.DATA, bytes(first), 0x1480, 0),
            (ZEROED, DTCM_1 + live.SAVED, b"", 4*live.CHUNKS + 4*both, 0),
            *([(ZEROED, DTCM_1 + live.ROWS_2, b"", 1056, 0),
               (ZEROED, DTCM_1 + live.RING_2, b"", live.BOTH_END - live.RING_2, 0)] if both else []),
            (KEPT, DTCM_2 + draw_loop.DATA, bytes(second), len(second), 0)]


def image(both=False):
    every = pieces(both)
    for _, address, data, size, _ in every:
        if address % 4 or len(data) % 4 or size % 4 or len(data) > size:
            raise ValueError("whole words only")
    raw = b"XCI1" + struct.pack("<I", len(every))
    raw += b"".join(struct.pack("<5I", kind, address, size, len(data), entry) for kind, address, data, size, entry in every)
    raw += b"".join(data for _, _, data, _, _ in every)
    return raw + struct.pack("<I", sum(struct.unpack(f"<{len(raw)//4}I", raw)) & 0xFFFFFFFF)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output", type=Path)
    parser.add_argument("--both", action="store_true")
    args = parser.parse_args()
    raw = image(args.both)
    args.output.write_bytes(raw)
    print(args.output, len(raw), "bytes")
