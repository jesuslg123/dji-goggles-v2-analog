# SPDX-License-Identifier: GPL-2.0-only
"""Offline single-return Watch /4 arithmetic and postprocessing candidate."""
import argparse
from pathlib import Path
import struct

from xc_native_call import code, leaf, replay, EXIT
from xc_native_phase import verify
from xc_native_post import assemble, host_header, packet
from xc_packets import NOP, PHASE_SETUP_STRIDE, instr_size, transfer
from xc_pipeline import Step


def join(plain=True):
    front, selectors = leaf(plain)
    post, literals = assemble(cache=True)
    # The loop returns r1 to selector zero. Skip the selectors with one
    # expendable load, before any postprocessing registers become live.
    bridge = packet(Step("literal", (), (8,)), len(selectors))
    packets = front[:-1] + [bridge]
    for raw, text in post:
        if text.startswith("LS0.vlddw") and "(r0)" in text:
            # r3 consumed the entry vectors and now points to the exact
            # region written by r2. Scratch immediately follows that region.
            raw = raw[:3] + bytes([raw[3] | 24]) + raw[4:]
            text = text.replace("(r0)", "(r3)")
        packets.append((raw, text))
    table = selectors + literals
    if len(table) < PHASE_SETUP_STRIDE:
        table += bytes(PHASE_SETUP_STRIDE - len(table))
    # phase_setup reads this row at offset 1632 from the table base [C].
    table += struct.pack("<8I", 0xeca86420, 0, 0, 0, 0, 0, 0, 0)
    return packets, table


def audit(data, pool):
    """Expand the assumed loop and check byte ranges before normalizing for C."""
    cursors = [0, 0, 96, 0, 0, 0, 0, 0]
    # phase_setup loads the 32-byte config row just past the joined table.
    limits = [1024, len(pool) + 32, 864, 864, 128, 160, 160, 128]
    # r2 and r3 share entry (96), intermediate (512), scratch (256).
    written = 96
    pc = 0
    end = None
    trips = 0
    count = 0
    start = None
    while pc < len(data):
        count += 1
        if data[pc:pc+2] == b"\x3c\x1f":
            if pc != len(data)-2 or trips or end is None:
                raise ValueError("premature return")
            break
        if data[pc] == 0xd8:
            if end is not None:
                raise ValueError("nested repeat")
            word = int.from_bytes(data[pc:pc+4], "big")
            trips = (word & 127) + 1
            if trips != 8:
                raise ValueError("wrong chunk length")
            start = pc+6
            end = pc+2*((word >> 7) & 8191)
            if end <= start or end > len(data):
                raise ValueError("bad loop endpoint")
            pc += 6
            continue
        if data[pc:pc+2] == NOP:
            if pc == end and trips:
                trips -= 1
                pc = start if trips else pc+2
            else:
                pc += 2
            continue
        if data[pc] == 0xc7:
            write, base, width, delta = transfer(data[pc:pc+6])
            offset = cursors[base]
            if write != (base in (2, 4, 6, 7)) or not width or not 0 <= offset <= limits[base]-width:
                raise ValueError(f"invalid transfer at {pc}")
            if base == 2:
                if offset != written:
                    raise ValueError("non-contiguous scratch")
                written += width
            if base == 3 and offset+width > written:
                raise ValueError("read before write")
            cursors[base] += delta
            pc += 6
            continue
        pc += instr_size(data, pc)
    else:
        raise ValueError("missing return")
    _, literals = assemble(cache=True)
    literal_offset = pool.find(literals)
    if literal_offset < 0:
        raise ValueError("literal table not found")
    if cursors != [1024, literal_offset, 864, 864, 128, 160, 160, 128]:
        raise ValueError(f"cursor mismatch {cursors}")
    return count


def split_replay(data, pool, plain=True):
    packets, expected = join(plain)
    if data != code(packets) or pool != expected:
        raise ValueError("joined packet or table mismatch")
    count = audit(data, pool)
    front, selectors = leaf(plain)
    boundary = len(code(front[:-1]))
    host = replay(data[:boundary]+EXIT[-1][0], pool[:len(selectors)], plain)
    bridge = packets[len(front)-1][0]
    if transfer(bridge) != (False, 1, 32, len(selectors)):
        raise ValueError("incorrect literal base")
    _, literal_table = assemble(cache=True)
    # Recover the two logical input streams from actual r3 offsets.
    post = bytearray(data[boundary+len(bridge):])
    pos = 0
    offset = 96
    while pos < len(post)-2:
        size = instr_size(post, pos)
        if post[pos] == 0xc7:
            _, base, _, delta = transfer(post[pos:pos+6])
            if base == 3:
                if offset < 608:
                    post[pos+3] &= ~24
                offset += delta
        pos += size
    header = host_header(bytes(post), pool[len(selectors):len(selectors)+len(literal_table)], cache=True)
    return host, header, count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--packed", action="store_true", help="use packed selectors")
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    flags = (not args.packed,)
    packets, table = join(*flags)
    data = code(packets)
    host, header, count = split_replay(data, table, *flags)
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "joined.packets").write_bytes(data)
    (args.directory / "joined.le32").write_bytes(table)
    (args.directory / "xc_post_replay.h").write_text(header)
    (args.directory / "joined.c").write_text(host)
    print(f"{len(data)} code bytes, {len(table)} table bytes, {count} modeled packets")
