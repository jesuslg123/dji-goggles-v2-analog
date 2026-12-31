# SPDX-License-Identifier: GPL-2.0-only
"""Build a test that draws one picture line on the second XC4500 and times it.

It stands in for the handler of event 0x21, like xc_core1_stub.py. It runs the six routines of
xc_line_draw.py twice, writes the radio timer after each, counts, and jumps to the stock handler.
The first pass also fetches the code from DDR; the second shows the time with it in the cache.
Linux puts the inputs in the core's data memory before, and reads the results. Only builds bytes.
"""
import xc_line_draw as draw
from xc_bench_stub import MODES, RESTORE, SAVE, cells, check_code, count, image, jump, mov, store
from xc_core1_stub import COUNTER, STOCK
from xc_idle_stub import LOAD_WORD
from xc_native_image import hw_image

FREE = (0x32000, 0x40000)       # data memory of core #1 that held power-on noise on 2026-12-27
DATA = 0x33000                  # leaves noise on both sides, to see a stray store
TIMER = 0xFA807004              # radio timer, counts down at 3.25 MHz; stock code of this core reads it
PASSES = 2
CACHE = 32768


def layout(data, table):
    """Address of the table and of the timer words, and where the area ends."""
    stamps = data + draw.SIZE + table + 64
    end = stamps + 4*(1 + PASSES*len(draw.routines()))
    if data % 64 or not FREE[0] <= data < end <= FREE[1]:
        raise ValueError(f"0x{data:X} is not in the free data memory")
    return data + draw.SIZE, stamps, end


def stamp(address):
    return [mov(TIMER, 3)] + cells(LOAD_WORD) + [mov(address, 3), store(2, 3)]


def hook(address, data=DATA):
    """Return the hook with the routines after it, in one piece."""
    check_code(address)
    code, table = draw.assemble()
    table_at, stamps, _ = layout(data, len(table))
    kernels = [(hw_image(raw), first) for raw, first in code.values()]

    def stub(at):
        out = cells(SAVE) + cells(MODES) + stamp(stamps)
        for k in range(PASSES*len(kernels)):
            raw, first = kernels[k % len(kernels)]
            out += [mov((table_at if r == 1 else data) + first[r], r) for r in range(8)]
            out += [jump(at[k % len(kernels)], call=True)] + stamp(stamps + 4*(k+1))
        return image(out + cells(RESTORE) + count(COUNTER) + [jump(STOCK)])

    start = address + len(stub([address]*len(kernels)))
    at = []
    for raw, _ in kernels:
        at.append(start)
        start += len(raw)
    if start - address > CACHE:
        raise ValueError("does not fit the program cache")
    check_code(start)
    return stub(at) + b"".join(raw for raw, _ in kernels)
