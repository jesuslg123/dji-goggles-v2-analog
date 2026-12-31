# SPDX-License-Identifier: GPL-2.0-only
"""Build the XC4500 #0 hook stubs that measure where kernel time goes.

config: copy a few read-only core registers (program cache mode, memory
        sizes, data regions) to shared DDR, then run the stock handler.
bench:  raise a busy flag, call the kernel M times, clear it, count the tick.
        xc_duty.c samples the flag from Linux to get the time per chunk.

Only writes files. Program memory addresses are refused.
"""
import argparse
from pathlib import Path
import struct

from xc_packets import NOP

STOCK = 0x39D4          # handler that entry 0x11AB1480 holds in V01.07
MAILBOX = 0x0BBDF140    # busy flag, tick counter, then the config words
CONFIG = (0x00, 0x04, 0x18, 0x30, 0x530, 0x540, 0x550, 0x560)
CODE = (0x11E50000, 0x11F00000)     # DDR window used by the earlier probes
DTCM = 0x80000
# r0..r7: IQ, table, work+96, work, packed, state in, state out, q14
LAYOUT = (0x000, 0x400, 0xB60, 0xB00, 0xE80, 0xF20, 0xFE0, 0x10A0)
LAYOUT_SIZE = 0x1140    # each output is followed by 32 bytes of store spill
# Two-unit kernel (xc_native_dual.py): r0 to r7 without the table in r1. The
# input state is separate from the output, so repeated calls give one result.
DUAL = (0x000, None, 0x440, 0x440, 0xEC0, 0xF40, 0x1180, 0x13C0)
DUAL_SIZE = 0x1480
# Shorter kernel (xc_native_short.py): scratch lives in its own area, None here.
# The state is updated in place, so the output settles after a few calls.
SHORT = (0xCE0, 0x000, None, None, 0x1320, 0x1100, 0x1100, 0x1380)
SHORT_SIZE = 0x1420
SHORT_WORK_SIZE = 0xA60
MAX_CALLS = 8           # 16 calls per tick rebooted the goggles

# Interrupted state: r0-r7, return, modes, accumulators, vector registers.
SAVE = """5C80 5C81 5C82 5C83 5C84 5C85 5C86 5C87 5C90 873705E6 873719E6
87EE41E0 87EE21E0 87EE01E0 5CE0 5CDB 5CDA 5CD9 5CD8 5CD7 5CD6 5CD5 5CD4 5CD3
5CD2 5CD1 5CD0 5CC3 5CF3 5CC2 5CF2 5CC1 5CF1 5CC0 5CF0"""
RESTORE = """5C70 5C60 5C71 5C61 5C72 5C62 5C73 5C63 5C50 5C51 5C52 5C53 5C54
5C55 5C56 5C57 5C58 5C59 5C5A 5C5B 5C68 87EF0418 87EF2418 87EF4418 8737981E
8737841E 5C10 5C07 5C06 5C05 5C04 5C03 5C02 5C01 5C00"""
# vux, stride0, stride1, vsatmod, vrndx, vrndv, vps0, vmsn0
MODES = "B3E0001C B3E000C8 B3E0000A BFF5C20F BFF5CA00 BFF59E00 BFF5C600 BFF5AC03"


def cells(text):
    return [bytes.fromhex(word) for word in text.split()]


def mov(value, reg):
    """SC.mov #value,rN"""
    return struct.pack(">4H", 0xF800 | value >> 28, (value >> 12) & 0xFFFF,
                       0xB3B4 | (value >> 11) & 1, (value & 0x7FF) << 5 | reg)


def jump(target, call=False):
    """SQ.br{t} / SQ.call{t} target"""
    return struct.pack(">4H", 0xF800, target >> 15,
                       (0x9B60 if call else 0x9B20) | (target >> 10) & 31,
                       (target & 0x3FF) << 6 | 31)


def store(src, base):
    """LS0.st{dw} rS,(rP)"""
    return struct.pack(">H", 0x5E00 | base << 3 | src)


def count(address):
    """Save r3 and a0, increment the word at address, restore them."""
    return (cells("5C83 5CB0") + [mov(address, 3)]
            + cells("4218 89E90010 4818 8735001E 5C03"))


def image(packets):
    """One instruction at the end of each 16-byte line, in fetch byte order."""
    lines = [(NOP*8 + raw)[-16:] for raw in packets]
    return b"".join(line[::-1] for line in lines)


def check_code(address):
    if address % 16 or not CODE[0] <= address < CODE[1]:
        raise ValueError(f"0x{address:X} is outside the DDR code window")


def config(mailbox=MAILBOX):
    out = cells("5C80 5C81 5C83")
    for k, register in enumerate(CONFIG):
        # The NOP fill leaves at least five packets between instructions.
        out += [mov(register, 1), bytes.fromhex("B3B8A001"),  # SC.in (r1),r0
                mov(mailbox + 8 + 4*k, 3), store(0, 3)]
    out += cells("5C03 5C01 5C00") + count(mailbox + 4)
    return image(out + [jump(STOCK)])


def check_data(data, size):
    local = data < DTCM
    if data % 32 or not (local and data + size <= DTCM
                         or 0x0B6E0000 <= data <= 0x0BBD9000 - size):
        raise ValueError(f"0x{data:X} is not an allowed data buffer")


def dual_pointers(data, table, first):
    """r0 to r7 for the two-unit kernel. first comes from xc_native_dual."""
    from xc_native_dual import build
    size = len(build(True)[1]) + 32
    check_data(data, DUAL_SIZE)
    check_data(table, size)
    if table < data + DUAL_SIZE and data < table + size:
        raise ValueError("table overlaps the buffers")
    return [(table if offset is None else data + offset) + start
            for offset, start in zip(DUAL, first)]


def short_pointers(data, work, first):
    """r0 to r7 for the shorter kernel. first comes from xc_native_short."""
    check_data(data, SHORT_SIZE)
    check_data(work, SHORT_WORK_SIZE)
    if work < data + SHORT_SIZE and data < work + SHORT_WORK_SIZE:
        raise ValueError("scratch overlaps the buffers")
    return [(work if offset is None else data + offset) + start
            for offset, start in zip(SHORT, first)]


def bench(kernel, data, calls, mailbox=MAILBOX, pointers=None):
    """pointers: absolute r0 to r7, or None for LAYOUT at data."""
    check_code(kernel)
    if not 0 <= calls <= MAX_CALLS:
        raise ValueError(f"use 0 to {MAX_CALLS} calls per tick")
    if pointers is None:
        check_data(data, LAYOUT_SIZE)
        pointers = [data + offset for offset in LAYOUT]
    flag = lambda value: [mov(mailbox, 3), mov(value, 2), store(2, 3)]
    out = cells(SAVE) + cells(MODES) + flag(1)
    for _ in range(calls):
        out += [mov(address, reg) for reg, address in enumerate(pointers)]
        out.append(jump(kernel, call=True))
    out += flag(0) + cells(RESTORE) + count(mailbox + 4)
    return image(out + [jump(STOCK)])


def buffers(iq, table, entry, state):
    """Initial contents of the LAYOUT buffer. Unused bytes are 0xAA."""
    out = bytearray(b"\xaa"*LAYOUT_SIZE)
    for name, reg, size, raw in (("iq", 0, 1024, iq), ("table", 1, 1664, table),
                                 ("entry", 3, 96, entry), ("state", 5, 160, state)):
        if len(raw) != size:
            raise ValueError(f"{name}: {len(raw)} bytes, expected {size}")
        out[LAYOUT[reg]:LAYOUT[reg] + size] = raw
    return bytes(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--config", action="store_true", help="read core registers")
    parser.add_argument("--kernel", type=lambda s: int(s, 0), help="kernel DDR address")
    parser.add_argument("--data", type=lambda s: int(s, 0),
                        help="buffer address: DTCM offset or shared DDR")
    parser.add_argument("--calls", type=int, default=1)
    parser.add_argument("--dual-table", type=lambda s: int(s, 0),
                        help="two-unit kernel with q14 output, table at this address")
    parser.add_argument("--short-work", type=lambda s: int(s, 0),
                        help="shorter kernel with q14 output, scratch at this address")
    args = parser.parse_args()
    if args.config:
        raw = config()
    elif args.kernel is None or args.data is None:
        parser.error("bench needs --kernel and --data")
    elif args.dual_table is not None:
        from xc_native_dual import build
        pointers = dual_pointers(args.data, args.dual_table, build(True)[2])
        raw = bench(args.kernel, args.data, args.calls, pointers=pointers)
    elif args.short_work is not None:
        from xc_native_short import build
        pointers = short_pointers(args.data, args.short_work, build(True)[2])
        raw = bench(args.kernel, args.data, args.calls, pointers=pointers)
    else:
        raw = bench(args.kernel, args.data, args.calls)
    args.output.write_bytes(raw)
    print(f"{len(raw)} bytes")
