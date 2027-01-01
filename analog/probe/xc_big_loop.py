# SPDX-License-Identifier: GPL-2.0-only
"""Build the loops that draw the bigger picture on the second XC4500: one for each size of xc_big_draw.py.

Same ring, words and slots as xc_draw_loop.py, but a slot of kind BIG + size lists the rows that its line completes:
where each goes, and how many quarters of it are this line (as a place in POINTERS). The rest is the line before, which stays in the core's
memory. A loop that gets a slot of another size jumps to the loop for it, and that one first loads its table and
forgets the line before. So Linux changes the size just by writing other slots.

The loops start at the same place of the program cache, one at a time. Only builds bytes; nothing here has run on
the goggles.
"""
import argparse
from functools import lru_cache
from pathlib import Path
import struct

import xc_big_draw as big
import xc_bench_stub as stub
import xc_draw_loop as loop
import xc_line_draw as draw
from xc_bench_stub import cells, mov
from xc_draw_loop import (COUNT, HEAD, NUMBERS, PLACE, START, WAIT, begin, copy, end, fetch, look, routine,
                          start)
from xc_idle_stub import INTERRUPTS_OFF, INTERRUPTS_ON, check_cache
from xc_line_code import Code, Part, build, finish
from xc_line_stub import DATA, FREE
from xc_live_stub import Code as Text, add, get, load, put
from xc_native_image import hw_image
from xc_packets import NOP

BIG = 3                                     # kind of a slot for 50 %; the next size is one more
LOOPS = tuple(0x11EAC000 + 0x8000*k for k in range(6))
FIRST = 5                                   # the loop that the hook starts
TABLES, CHUNK = 0x11EE1000, 768             # the numbers of all sizes
AT = 14                                     # register: how far a copy of tables is
STRIDE = big.WIDE
# Rows of a line: five of luma, three of colour. The word of the slot with a row's address, and with its quarters.
ROW, PART, LUMA_ROWS = (2, 3, 4, 6, 7, 8, 9, 10), (11, 12, 13, 14, 15, 34, 35, 36), 5
KEPT = big.END                              # the slot's words, out of the way of `expand`
POINTERS = KEPT + 128                       # for each mix, luma and then colour: the three addresses it needs
TABLE = big.STATE + 12*CHUNK


def expand(part):
    """Keep the rows of the slot, then write the numbers to whole rows."""
    for k, row in enumerate((HEAD, NUMBERS + 64)):
        row = part.load(2, row)
        part.store_row(4, KEPT + 64*k, part.band(row, row))
    loop.expand(part)


def kept(word):
    return KEPT + 4*word if word < 16 else KEPT + 64 + 4*(word - 32)


@lru_cache(None)
def assemble(size):
    """Return ({name: (code, first offset of r0 to r7)}, table), the table in whole chunks."""
    table = big.Table()
    code = Code()
    expand(code)
    finish(code)
    every = {"expand": build([Part("expand", code, 0)], table)}
    every |= {n: build(parts, table) for n, parts in big.routines(size).items()}
    raw = table.bytes()
    return every, raw.ljust(-(-len(raw)//CHUNK)*CHUNK, b"\0")


def common(data=DATA):
    """What each loop starts with, from STATE to TABLE."""
    raw = big.blank() + bytes(128)
    assert big.STATE + len(raw) == POINTERS
    for shift in (0, big.ROOM):
        for mix in big.MIXES:
            raw += struct.pack("<4I", *(data + x + shift for x in mix), 0)
    assert big.STATE + len(raw) <= TABLE
    return raw.ljust(TABLE - big.STATE, b"\0")


def tables():
    """[address of a size's table], and all bytes from TABLES on."""
    raw, where = common(), []
    for size in range(len(big.SIZES)):
        where.append(TABLES + len(raw))
        raw += assemble(size)[1]
    return where, raw


def write(c, at, data, size, enters):
    """enters: where each loop takes over a slot."""
    every, table = assemble(size)

    def pointers(name):
        return [data + x + (TABLE if r == 1 else 0) for r, x in enumerate(every[name][1])]

    def call(name):
        routine(c, at[name], pointers(name))

    def fill(target, source, count, name):
        """Copy a table in chunks."""
        c.add(mov(0, 2), put(2, AT))
        c.label(name)
        copy(c, [get(AT, 2), mov(target, 3), add(2, 3, 0)], [mov(source, 3), add(2, 3, 1)], CHUNK)
        c.add(get(AT, 2), mov(CHUNK, 5), add(2, 5, 2), put(2, AT), mov(count, 4))
        c.branch(2, 4, False, name)

    def row(k):
        """Mix and send row k of the slot's list, if there is one."""
        out = big.OUT if k % 2 == 0 else big.OUT_2     # the one before may still be on its way
        c.add(mov(data + kept(ROW[k]), 3), load(3, 2), mov(0, 4))
        c.branch(2, 4, True, f"sent {k}")
        c.add(*cells(INTERRUPTS_OFF), *cells(stub.MODES))
        c.add(mov(pointers("between")[1], 1), mov(data + out, 4))
        c.add(mov(data + kept(PART[k]), 3), load(3, 5), mov(data + POINTERS, 7), add(5, 7, 5), mov(4, 7), load(5, 2),
              add(5, 7, 5), load(5, 3), add(5, 7, 5), load(5, 6))
        c.call(at["between"])
        c.call(WAIT)
        start(c, [mov(data + kept(ROW[k]), 3), load(3, 0)], [mov(data + out, 1)], STRIDE)
        c.add(*cells(INTERRUPTS_ON))
        c.label(f"sent {k}")

    c.label("start")
    begin(c)
    c.go("tables")
    c.label("enter")        # with another loop's slot: take it again
    c.add(get(COUNT, 2), mov(0xffffffff, 5), add(2, 5, 2), put(2, COUNT))
    c.label("tables")
    fill(data + big.STATE, TABLES, TABLE - big.STATE, "blank")
    fill(data + TABLE, tables()[0][size], len(table), "table")
    look(c)
    fetch(c, data)
    words = (*ROW, *PART)
    for k in range(0, len(words), 4):           # four loads at once: each takes six packets
        for r, word in zip((2, 1, 4, 5), words[k:k+4]):
            c.add(mov(data + HEAD + 4*word, 3), load(3, r))
        c.add(*(add(6, r, 6) for r in (2, 1, 4, 5)))
    c.add(mov(data + HEAD + 20, 3), load(3, 2))
    c.branch(2, 6, False, "bad")
    for other in range(len(big.SIZES)):
        if other != size:
            c.add(mov(BIG + other, 4))
            c.branch(7, 4, True, enters[other])
    c.add(mov(BIG + size, 4))
    c.branch(7, 4, False, "bad")

    for name in ("expand", "split", "level", "scale", "luma rows"):
        call(name)
    row(0)
    row(1)
    for k, name in enumerate(("mix", "box", "tint")):
        call(name)
        row(2 + k)
    call("color")
    call("colour rows")
    c.call(WAIT)            # the list may be shorter than the two places of the finished rows allow for
    for k in range(LUMA_ROWS, len(ROW)):
        row(k)
    c.call(WAIT)
    call("keep")
    c.go("done")
    end(c)


def one(size, back, enters, data=DATA):
    """Return a loop with its routines, and the address where it takes over slots."""
    address = LOOPS[size]
    stub.check_code(address)
    images = {}
    for name, (raw, _) in assemble(size)[0].items():
        images.setdefault(hw_image(raw), []).append(name)
    at, labels = {name: address for names in images.values() for name in names}, {}
    for _ in range(3):
        c = Text(address, {**labels, "stock": back, **{x: x for x in enters}})
        write(c, at, data, size, enters)
        labels = c.labels
        if len(c.raw) % 16:
            c.raw += NOP*4
        last = address + len(c.raw)
        for raw, names in images.items():
            at.update(dict.fromkeys(names, last))
            last += len(raw)
    stub.check_code(last)
    check_cache((address, last - address), (START & ~15, 144))
    return b"".join(c.raw[i:i+16][::-1] for i in range(0, len(c.raw), 16)) + b"".join(images), labels["enter"]


@lru_cache(None)
def loops(back):
    """[loop of each size]. back: the stock idle loop, where they end."""
    enters = list(LOOPS)
    for _ in range(2):
        every = [one(size, back, enters) for size in range(len(LOOPS))]
        enters = [x for _, x in every]
    return [raw for raw, _ in every]


def place(data=DATA):
    """End of the data memory in use."""
    last = data + TABLE + max(len(assemble(k)[1]) for k in range(len(big.SIZES)))
    if data % 64 or not FREE[0] <= data < last <= FREE[1]:
        raise ValueError(f"0x{data:X} is not in the free data memory")
    return last


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directory", type=Path, nargs="?")
    args = parser.parse_args()
    for size, raw in enumerate(loops(loop.SECOND.wait_loop[0])):
        print(f"{big.SIZES[size][0]}: {len(raw)} bytes at 0x{LOOPS[size]:X}")
        if args.directory:
            args.directory.mkdir(parents=True, exist_ok=True)
            (args.directory / f"loop{size}.bin").write_bytes(raw)
    print(f"tables: {len(tables()[1])} bytes at 0x{TABLES:X}; data memory to 0x{place():X}")
