# SPDX-License-Identifier: GPL-2.0-only
"""Build the code that borrows the XC4500 #0 idle task for a counter.

hook: runs in the 1 ms event. When it finds the idle task suspended in its empty
      loop, it changes the address where that task resumes, once.
loop: runs there instead, at the lowest priority. It counts in shared DDR and
      returns to the stock idle loop when Linux asks or at its own limit. With
      --kernel it also runs the demodulator once per pass.

The idle loop keeps nothing in registers and our loop uses no stack, so there is
nothing to save. Interrupts are off while the kernel runs, and its results stay in
memory, so the stock code never has to save our vectors. Only writes files.
"""
import argparse
from dataclasses import dataclass
from pathlib import Path

import xc_bench_stub as stub
from xc_bench_stub import MAILBOX, cells, count, jump, mov
from xc_dma_stub import (DIFFERENT, IDLE, LOAD_HALF, LOAD_WORD, NESTING, RESTORE,
                         SAVE, TASK, branch_if)

# Read from the goggles: see "Reading the idle task" in xc4500-hook-surface.md.
SAVED_SP, FRAME = IDLE + 0x1C, 0x7B6E0
RESUME = 0x7BCAC                    # where the trap keeps the resume address
WAIT_LOOP = (0x2582, 0x2584)        # the stock idle loop
SAME = "B3A81082"                   # SC.cmps{eq} r2,r4,prg0
COPY_COUNT = "0F20"                 # SC.mov a0,r2
INTERRUPTS_OFF, INTERRUPTS_ON = "9C800000", "9C800001"      # SQ.dint, SQ.eint

# Linux writes ARM = 1 and STOP. The DSP writes the rest.
TICKS, ARM, LOOPS, STOP, DONE, REFUSED = (MAILBOX + 4*k for k in range(1, 7))
MAX_LOOPS = 20_000_000
CACHE = 0x8000      # 32 KB of instruction cache


@dataclass(frozen=True)
class Core:
    """What the hook needs to know of a core. The control block IDLE and the nesting count are at the same
    place in both."""
    task: int               # where the core keeps its running task
    frame: int
    resume: int
    wait_loop: tuple
    stock: int              # stock handler of the event
    ticks: int
    arm: int
    refused: int


FIRST = Core(TASK, FRAME, RESUME, WAIT_LOOP, stub.STOCK, TICKS, ARM, REFUSED)


def check(*addresses):
    for address in addresses:
        stub.check_code(address)


def assemble(build, address):
    """Run build twice: the first pass finds the labels."""
    labels = build({})[1]
    out, again = build({name: address + 16*n for name, n in labels.items()})
    if again != labels or address + 16*len(out) > stub.CODE[1]:
        raise ValueError("the stub does not fit or its labels moved")
    return stub.image(out)


def hook(address, loop, core=FIRST):
    check(address, loop)

    def build(at):
        skip, take = at.get("skip", 0), at.get("take", 0)

        def need(place, value, load=LOAD_WORD, pointer=3):
            return ([mov(place, pointer), mov(value, 4)]
                    + cells(load + " " + DIFFERENT) + [branch_if(skip)])

        out = cells(SAVE)
        out += need(core.arm, 1) + need(core.task, IDLE) + need(NESTING, 1, LOAD_HALF, 7)
        out += need(SAVED_SP, core.frame)
        out += [mov(core.resume, 3), mov(core.wait_loop[0], 4)] + cells(LOAD_WORD + " " + SAME)
        out.append(branch_if(take))
        out += [mov(core.wait_loop[1], 4)] + cells(DIFFERENT) + [branch_if(skip)]
        labels = {"take": len(out)}
        out += [mov(core.arm, 3), mov(2, 2), stub.store(2, 3)]
        out += [mov(core.resume, 3), mov(loop, 2), stub.store(2, 3)]
        out += cells(RESTORE) + count(core.ticks) + [jump(core.stock)]
        labels["skip"] = len(out)
        out += cells(RESTORE) + count(core.refused) + [jump(core.stock)]
        return out, labels

    return assemble(build, address)


def check_cache(*pieces):
    """Refuse (address, size) pieces that share places in the cache.

    A loop over the kernel's own places made each pass 4 us slower."""
    owner = {}
    for piece in pieces:
        address, size = piece
        for line in range(address // 16, (address + size + 15) // 16):
            if owner.setdefault(line % (CACHE // 16), piece) is not piece:
                raise ValueError(f"0x{address:X} shares cache places with "
                                 f"0x{owner[line % (CACHE // 16)][0]:X}")


def kernel_call(kernel, pointers):
    """One kernel call. The modes are set every time, as other code uses them."""
    check(kernel)
    if len(pointers) != 8:
        raise ValueError("the kernel needs r0 to r7")
    return (cells(INTERRUPTS_OFF) + cells(stub.MODES)
            + [mov(address, reg) for reg, address in enumerate(pointers)]
            + [jump(kernel, call=True)] + cells(INTERRUPTS_ON))


def loop(address, limit, body=()):
    """body: instructions to run on every pass before it is counted."""
    check(address)
    if not 1 <= limit <= MAX_LOOPS:
        raise ValueError(f"use 1 to {MAX_LOOPS} loops")

    def build(at):
        again, leave = at.get("again", 0), at.get("leave", 0)
        labels = {"again": 0}
        out = list(body) + [mov(LOOPS, 3)] + cells("4218 89E90010 4818 " + COPY_COUNT)
        out += [mov(limit, 4)] + cells(SAME) + [branch_if(leave)]
        out += [mov(STOP, 3), mov(0, 4)] + cells(LOAD_WORD + " " + SAME)
        out.append(branch_if(again))
        labels["leave"] = len(out)
        out += [mov(DONE, 3), mov(1, 2), stub.store(2, 3), jump(WAIT_LOOP[0])]
        return out, labels

    return assemble(build, address)


if __name__ == "__main__":
    number = lambda s: int(s, 0)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hook", type=Path)
    parser.add_argument("loop", type=Path)
    parser.add_argument("--hook-address", type=number, required=True)
    parser.add_argument("--loop-address", type=number, required=True)
    parser.add_argument("--limit", type=number, default=1000)
    parser.add_argument("--kernel", type=number,
                        help="DDR address of the xc_native_short.py kernel, q14 output")
    parser.add_argument("--data", type=number, default=0x77000)
    parser.add_argument("--work", type=number, default=0x25580)
    args = parser.parse_args()
    body = ()
    if args.kernel is not None:
        from xc_native_short import build
        body = kernel_call(args.kernel,
                           stub.short_pointers(args.data, args.work, build(True)[2]))
    raw = loop(args.loop_address, args.limit, body)
    if args.kernel is not None:
        from xc_native_image import hw_image
        check_cache((args.kernel, len(hw_image(build(True)[0]))),
                    (args.loop_address, len(raw)))
    args.hook.write_bytes(hook(args.hook_address, args.loop_address))
    args.loop.write_bytes(raw)
