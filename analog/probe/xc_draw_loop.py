# SPDX-License-Identifier: GPL-2.0-only
"""Build the loop that draws the picture on the second XC4500, line after line.

It runs in the stock idle task, like the loop of the first core (xc_live_stub.py). include/xc_draw.h has
Linux's side: a ring of slots, one per line, and the number of slots written. For each slot the loop
  1. copies it by DMA into the front of the buffer of xc_line_draw.py;
  2. checks its number and its sum;
  3. runs `expand` (numbers to whole rows), `split`, `luma` and `joined`, and starts the DMA of the finished luma;
  4. runs the four colour routines and `joined` while the luma is copied;
  5. copies the finished colour, waits, and writes how many slots are done.

Interrupts are off only during one routine or while a copy is set up. Between routines all that matters is in
the core's data memory, and the modes are set again, so a stock task may come in between.

The loop ends when Linux says so, or when it finds nothing to do for MAX_IDLE looks in a row and Linux has
not cleared IDLE meanwhile. Only builds bytes.
"""
import argparse
from functools import lru_cache
from pathlib import Path

import xc_bench_stub as stub
import xc_line_draw as draw
from xc_bench_stub import cells, mov
from xc_idle_stub import INTERRUPTS_OFF, INTERRUPTS_ON, Core, check_cache, hook
from xc_line_code import Code, Part, Table, build, finish, lanes
from xc_line_stub import DATA, FREE, TIMER
from xc_live_stub import Code as Text, add, get, load, put, store
from xc_native_image import hw_image
from xc_packets import NOP

# The routines of the stock driver on this core: the same instructions as on core #0.
START, WAIT = 0x11E0369A, 0x11E036FC
FRAMES, FRAME_BYTES, STRIDE = 0x0B9E0000, 768*576*3//2, 768
SLOTS, SLOT, RING = 0x0BBC6000, 768, 64
TIMES = 0x0BBD2000
WORDS = 0x0BBDF180
EVENTS, ARM, WRITTEN, DONE, STOP, IDLE, BAD, ENDED, REFUSED = (WORDS + 4*k for k in range(9))
MAGIC = 0x11A106
LINE, COPY = 1, 2
MAX_IDLE = 2_000_000        # looks. One takes about 1 us, so a few seconds
REST = 48                   # NOP packets, times four, between looks: leave the bus alone

# A slot covers the buffer from the row before the last three parameters to the last sample.
HEAD = draw.INPUT + 64*draw.INPUT_ROWS - SLOT
NUMBERS = HEAD + 64
OUT_BYTES = 832             # 768 in order; the last store also writes past them

# Kept in a8 to a15 over the stock routines and ours.
COUNT, PLACE, LUMA, OTHER, UV, MARK = range(8, 14)


def expand(part):
    rows = [part.load(2, NUMBERS + 64*k) for k in (0, 1)]
    for k, name in enumerate(draw.NAMES):
        w = 2*(k % 8)
        row = part.perm(rows[k // 8], [w, w if name in draw.FACTORS else w + 1]*8)
        for half in (0, 16):        # a store cannot move its pointer by 64
            part.store(3, draw.PARAM[name] + half, row, 16)


def joined(part, source, target):
    """Put the pixels in order. A store writes the other unit's half 32 bytes further on, and the next
    stores cover that. Unit 1's pixels are loaded 32 bytes on, where unit 0 gets them."""
    for r in range(draw.SPLIT//32 + 1):
        part.store(4, target + 32*r, part.load(2, source + 64*r), 32)
    for r in range((720 - draw.SPLIT + 31)//32):
        row = part.load(3, source + 64*r + 32)
        part.store(5, target + draw.SPLIT + 32*r, row, 16)
        part.store(5, target + draw.SPLIT + 32*r + 16, part.perm(row, draw.UPPER), 16)


@lru_cache(None)
def assemble():
    """Return ([(name, image, first offsets)], table, (luma, colour)): the offsets of the ordered rows."""
    table = Table()
    drawing = [(n, *build(parts, table)) for n, parts in draw.routines().items()]
    if table.bytes() != draw.assemble()[1]:
        raise ValueError("the drawing code must keep its table")

    def routine(name, seed, write, *args):
        code = Code()
        write(code, *args)
        finish(code)
        return (name, *build([Part(name, code, seed)], table))

    # The rows go after the table, so its size must be known: these routines add at most this many rows.
    after = draw.SIZE + len(table.bytes()) + 64*24
    out = after, after + OUT_BYTES
    # `expand` goes first: the drawing needs its rows. The luma is complete after `luma`, so its rows can
    # leave while the colour is drawn: nothing after `luma rows` writes to them.
    every = [routine("expand", 0, expand)] + drawing
    every.insert(1 + [n for n, *_ in drawing].index("luma") + 1, routine("luma rows", 0, joined, draw.LUMA, out[0]))
    every.append(routine("colour rows", 0, joined, draw.COLOR, out[1]))
    raw = table.bytes()
    if draw.SIZE + len(raw) > after:
        raise ValueError("the table reaches the finished rows")
    return every, raw, out


def start(c, target, source, size=STRIDE):
    """r0 and r1 may be set by `target` and `source` packets. The DMA must be at rest."""
    c.add(*target, *source, mov(size, 2), put(2, 0))
    c.call(START)


def copy(c, target, source, size=STRIDE):
    c.add(*cells(INTERRUPTS_OFF))
    c.call(WAIT)
    start(c, target, source, size)
    c.add(*cells(INTERRUPTS_ON))


def stamp(c, offset):
    """Radio timer into the slot's place in TIMES."""
    c.add(mov(TIMER, 1), load(1, 2), get(MARK, 3), mov(offset, 4), add(3, 4, 3), store(2, 3))


def routine(c, address, pointers):
    c.add(*cells(INTERRUPTS_OFF), *cells(stub.MODES))
    c.add(*(mov(pointers[r], r) for r in range(8)))
    c.call(address)
    c.add(*cells(INTERRUPTS_ON))


def begin(c):
    for value, register in ((0, COUNT), (SLOTS, PLACE), (TIMES, MARK)):
        c.add(mov(value, 0), put(0, register))


def look(c):
    """Wait for a slot, copy it into the core's memory and check its number."""
    c.label("look")
    c.add(mov(WRITTEN, 3), load(3, 2), get(COUNT, 4))
    c.branch(2, 4, False, "slot")
    c.add(mov(STOP, 3), load(3, 2), mov(0, 4))
    c.branch(2, 4, False, "leave")
    c.add(mov(IDLE, 3), mov(1, 5), load(3, 2), add(2, 5, 2), store(2, 3), mov(MAX_IDLE, 4))
    c.branch(2, 4, True, "leave")
    c.add(*[NOP*4]*REST)
    c.go("look")


def fetch(c, data):
    c.label("slot")
    stamp(c, 0)
    copy(c, [mov(data + HEAD, 0)], [get(PLACE, 1)], SLOT)
    c.call(WAIT)
    c.add(get(COUNT, 2), mov(1, 5), add(2, 5, 2), put(2, COUNT))
    c.add(mov(data + HEAD, 3), load(3, 4))
    c.branch(2, 4, False, "bad")
    c.add(mov(MAGIC, 5), add(4, 5, 6))
    c.add(mov(data + HEAD + 4, 3), load(3, 7), add(6, 7, 6))


def end(c):
    c.label("bad")
    c.add(mov(BAD, 3), mov(1, 5), load(3, 2), add(2, 5, 2), store(2, 3))
    c.label("done")
    c.call(WAIT)            # the rows are in the frame before Linux hears of it
    stamp(c, 4)
    c.add(mov(DONE, 3), get(COUNT, 2), store(2, 3))
    c.add(get(MARK, 2), mov(8, 5), add(2, 5, 2), put(2, MARK))
    c.add(get(PLACE, 2), mov(SLOT, 5), add(2, 5, 2), put(2, PLACE), mov(SLOTS + RING*SLOT, 4))
    c.branch(2, 4, False, "look")
    for value, register in ((SLOTS, PLACE), (TIMES, MARK)):
        c.add(mov(value, 0), put(0, register))
    c.go("look")

    c.label("leave")
    c.add(mov(ENDED, 3), mov(1, 2), store(2, 3))
    c.go("stock")


def write(c, at, data):
    every, _, out = assemble()
    c.label("start")
    begin(c)
    look(c)
    fetch(c, data)
    for offset, register in ((8, LUMA), (12, OTHER), (16, UV)):
        c.add(mov(data + HEAD + offset, 3), load(3, 2), add(6, 2, 6), put(2, register))
    c.add(mov(data + HEAD + 20, 3), load(3, 2))
    c.branch(2, 6, False, "bad")
    c.add(mov(LINE, 4))
    c.branch(7, 4, False, "copy")
    for name, _, first in every:
        routine(c, at[name], [data + first[r] + (draw.SIZE if r == 1 else 0) for r in range(8)])
        if name == "luma rows":
            copy(c, [get(LUMA, 0)], [mov(data + out[0], 1)])
        if name == "mix":       # long enough for the first copy, so this one does not wait
            c.add(get(OTHER, 2), mov(0, 4))
            c.branch(2, 4, True, "one row")
            copy(c, [get(OTHER, 0)], [mov(data + out[0], 1)])
            c.label("one row")
    copy(c, [get(UV, 0)], [mov(data + out[1], 1)])
    c.go("done")

    c.label("copy")
    c.add(mov(COPY, 4))
    c.branch(7, 4, False, "bad")
    copy(c, [mov(data + out[0], 0)], [get(OTHER, 1)])
    copy(c, [get(LUMA, 0)], [mov(data + out[0], 1)])
    c.go("done")

    end(c)


def place(data=DATA):
    """End of the data memory in use."""
    every, table, out = assemble()
    end = data + out[1] + OUT_BYTES
    if data % 64 or not FREE[0] <= data < end <= FREE[1]:
        raise ValueError(f"0x{data:X} is not in the free data memory")
    return end


def loop(address, back, data=DATA):
    """Return the loop with its routines, in one piece. back: the stock idle loop, where it ends."""
    stub.check_code(address)
    place(data)
    images = {}             # both `joined` routines are the same code with other pointers
    for name, raw, _ in assemble()[0]:
        images.setdefault(hw_image(raw), []).append(name)
    at, labels = {name: address for names in images.values() for name in names}, {}
    for _ in range(3):
        c = Text(address, {**labels, "stock": back})
        write(c, at, data)
        labels = c.labels
        if len(c.raw) % 16:
            c.raw += NOP*4
        end = address + len(c.raw)
        for raw, names in images.items():
            at.update(dict.fromkeys(names, end))
            end += len(raw)
    stub.check_code(end)
    # One piece of at most the cache's size shares no places with itself.
    check_cache((address, end - address), (START & ~15, 144))
    return (b"".join(c.raw[i:i+16][::-1] for i in range(0, len(c.raw), 16))
            + b"".join(images))


# Core #1 for the hook, read on the goggles: see "The idle task of core #1" in xc4500-hook-surface.md.
SECOND = Core(task=0xA968, frame=0x7BE00, resume=0x7C3CC, wait_loop=(0x240C, 0x240E), stock=0x62A8,
              ticks=EVENTS, arm=ARM, refused=REFUSED)


if __name__ == "__main__":
    number = lambda s: int(s, 0)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--hook-address", type=number, required=True)
    parser.add_argument("--loop-address", type=number, required=True)
    args = parser.parse_args()
    raw = loop(args.loop_address, SECOND.wait_loop[0])
    args.directory.mkdir(parents=True, exist_ok=True)
    for name, piece in (("hook.bin", hook(args.hook_address, args.loop_address, SECOND)), ("loop.bin", raw),
                        ("table.bin", assemble()[1])):
        (args.directory / name).write_bytes(piece)
        print(name, len(piece), "bytes")
