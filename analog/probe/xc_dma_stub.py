# SPDX-License-Identifier: GPL-2.0-only
"""Build the XC4500 #0 hook stubs that time the core's data DMA.

registers: copy the three DMA registers to shared DDR and run the stock handler.
copy:      if the tick interrupted the idle task, raise the busy flag, copy N
           times with the stock routines, clear it and count the tick.
           xc_duty.c turns the flag into time per copy.

The idle task runs only when no stock task wants the core, so no stock copy can
be half set up then. In any other case the stub skips the copies.

Only writes files. Only DDR work buffers and the IQ ring can be read, and only
DDR work buffers and the free DTCM area can be written.
"""
import argparse
from pathlib import Path
import struct

import xc_bench_stub as stub
from xc_bench_stub import MAILBOX, cells, count, jump, mov

# Stock routines. START takes the target in r0, the source in r1 and the size in
# a0, like memcpy. A first run with r0 and r1 swapped copied the wrong way.
START, WAIT = 0x11907182, 0x119071E4
DMA_REGISTERS = (0x1C, 0x20, 0x24)      # external, internal, control
TASK, IDLE = 0x12AB0, 0x2F0             # running task, idle control block
NESTING = 0x228                         # traps in progress, 16 bits
SKIPPED = MAILBOX + 8                   # ticks that did not find idle
DTCM_AREA = (0x77000, 0x78480)          # seen unused, but in a stock task's stack
DDR_AREA = (0x0B6E0000, 0x0BBD9000)
IQ_RING = (0xFAD76780, 0xFAD76780 + 3*122880)
SIZES = (256, 512, 1024)
MAX_COPIES = 4

SAVE = "5C80 5C81 5C82 5C83 5C84 5C85 5C86 5C87 5C90"
RESTORE = "5C10 5C07 5C06 5C05 5C04 5C03 5C02 5C01 5C00"
LOAD_WORD = "401A"          # LS0.ld{dw} (r3),r2
LOAD_HALF = "8730443B"      # LS0.ld{w} (r7),r2l
DIFFERENT = "B3A85082"      # SC.cmps{neq} r2,r4,prg0
SIZE_ARG = "8DF00000"       # S.mov r0,a0


def branch_if(target):
    """SQ.br{nt} target,?prg0"""
    return struct.pack(">4H", 0xF800, target >> 15, 0x9B00 | (target >> 10) & 31,
                       (target & 0x3FF) << 6 | 0x14)


def inside(address, size, area):
    return area[0] <= address and address + size <= area[1]


def check_copy(source, target, size):
    if size not in SIZES or source % 32 or target % 32:
        raise ValueError("use 256, 512 or 1024 bytes and 32-byte alignment")
    # The unit of the size field is inferred. Leave room for four times as much.
    room = 4*size
    if inside(target, room, DTCM_AREA):
        if inside(source, room, DDR_AREA) or inside(source, room, IQ_RING):
            return
    elif inside(source, room, DTCM_AREA) and inside(target, room, DDR_AREA):
        return
    raise ValueError(f"0x{source:X} to 0x{target:X} is not an allowed copy")


def registers():
    out = cells("5C80 5C81 5C83")
    for k, register in enumerate(DMA_REGISTERS):
        out += [mov(register, 1), bytes.fromhex("B3B8A001"),    # SC.in (r1),r0
                mov(MAILBOX + 8 + 4*k, 3), stub.store(0, 3)]
    out += cells("5C03 5C01 5C00") + count(MAILBOX + 4)
    return stub.image(out + [jump(stub.STOCK)])


def copy(address, source, target, size, copies):
    """address: where the stub will be loaded, needed by its branches."""
    stub.check_code(address)
    check_copy(source, target, size)
    if not 1 <= copies <= MAX_COPIES:
        raise ValueError(f"use 1 to {MAX_COPIES} copies per tick")

    def flag(value):
        return [mov(MAILBOX, 3), mov(value, 2), stub.store(2, 3)]

    def lines(skip):
        out = cells(SAVE)
        out += [mov(TASK, 3), mov(IDLE, 4)] + cells(LOAD_WORD + " " + DIFFERENT)
        out.append(branch_if(skip))
        out += [mov(NESTING, 7), mov(1, 4)] + cells(LOAD_HALF + " " + DIFFERENT)
        out.append(branch_if(skip))
        out += [jump(WAIT, call=True)] + flag(1)
        for _ in range(copies):
            out += [mov(size, 0)] + cells(SIZE_ARG)
            out += [mov(target, 0), mov(source, 1), jump(START, call=True),
                    jump(WAIT, call=True)]
        out += flag(0) + cells(RESTORE) + count(MAILBOX + 4) + [jump(stub.STOCK)]
        return out, cells(RESTORE) + count(SKIPPED) + [jump(stub.STOCK)]

    skip = address + 16*len(lines(0)[0])
    if skip + 16*32 > stub.CODE[1]:
        raise ValueError("the stub does not fit in the code window")
    done, skipped = lines(skip)
    return stub.image(done + skipped)


if __name__ == "__main__":
    number = lambda s: int(s, 0)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--registers", action="store_true", help="only read registers")
    parser.add_argument("--address", type=number, help="stub DDR address")
    parser.add_argument("--source", type=number)
    parser.add_argument("--target", type=number)
    parser.add_argument("--size", type=number, default=256)
    parser.add_argument("--copies", type=int, default=1)
    args = parser.parse_args()
    if args.registers:
        raw = registers()
    elif None in (args.address, args.source, args.target):
        parser.error("a copy needs --address, --source and --target")
    else:
        raw = copy(args.address, args.source, args.target, args.size, args.copies)
    args.output.write_bytes(raw)
    print(f"{len(raw)} bytes")
