# SPDX-License-Identifier: GPL-2.0-only
"""Copy 64 bytes from DDR to unused XC4500 #0 program memory, once.

The core's own program DMA does it, from the borrowed idle task (xc_idle_stub.py).
The copy is run only by a second loop, built with --call. Its target is limited to the space after the stock program, and
a reboot loads that memory again. The DMA registers go to shared DDR: before the copy,
in several reads after it starts, and at the end. Only writes files.
"""
import argparse
from pathlib import Path
import struct

import xc_bench_stub as stub
import xc_idle_stub as idle
from xc_bench_stub import cells, mov

SOURCE, TARGET, CONTROL = 0x08, 0x0C, 0x10      # external, internal, size and busy
BUSY = 1 << 29
FREE = (0x24000, 0x30000)       # the stock program ends at 0x231C0
USED = 64
SIZE = USED + 16                # the DMA may leave out the last 16 bytes
READ = "B3B8A001"               # SC.in{dw,cpm} (r1),r0
WRITE = "B3B9A040"              # SC.out{dw,cpm} r0,(r2)
RETURN = "3C1F"                 # SQ.ret
POLLS = 6
REPORT = stub.MAILBOX + 0x20    # 3 words before, POLLS of CONTROL, 2 words after
WORDS = 3 + POLLS + 2
PROOF, MARK = REPORT + 4*WORDS, 0x504D454D


def payload():
    """A routine that would write MARK at PROOF, and padding."""
    code = [mov(PROOF, 3), mov(MARK, 2), stub.store(2, 3)] + cells(RETURN)
    raw = stub.image(code + cells("3CA0"))
    assert len(raw) == SIZE
    return raw


def check_target(target):
    if target % 16 or not (FREE[0] <= target and target + SIZE <= FREE[1]):
        raise ValueError(f"0x{target:X} is outside the free program memory")


def call(address, target):
    """Call an earlier copy once. A wrong copy can hang the core."""
    check_target(target)
    return idle.loop(address, 1, [stub.jump(target, call=True)])


def loop(address, source, target):
    stub.check_code(source)
    check_target(target)
    out, word = [], REPORT

    def read(register):
        nonlocal word
        out.extend([mov(register, 1)] + cells(READ) + [mov(word, 3), stub.store(0, 3)])
        word += 4

    for register in (SOURCE, TARGET, CONTROL):
        read(register)
    for register, value in ((SOURCE, source), (TARGET, target), (CONTROL, SIZE)):
        out.extend([mov(value, 0), mov(register, 2)] + cells(WRITE))
    for register in (CONTROL,)*POLLS + (SOURCE, TARGET):
        read(register)
    return idle.loop(address, 1, out)


def report(raw):
    words = struct.unpack(f"<{WORDS + 1}I", raw)
    return {"before": words[:3], "polls": words[3:3 + POLLS],
            "after": words[3 + POLLS:WORDS], "proof": words[WORDS]}


if __name__ == "__main__":
    number = lambda s: int(s, 0)
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("hook", "loop", "payload"):
        parser.add_argument(name, type=Path)
        parser.add_argument(f"--{name}-address", type=number, required=True)
    parser.add_argument("--target", type=number, default=FREE[0])
    parser.add_argument("--call", action="store_true",
                        help="the loop calls an earlier copy instead of making one")
    args = parser.parse_args()
    args.loop.write_bytes(call(args.loop_address, args.target) if args.call else
                          loop(args.loop_address, args.payload_address, args.target))
    args.payload.write_bytes(payload())
    args.hook.write_bytes(idle.hook(args.hook_address, args.loop_address))
