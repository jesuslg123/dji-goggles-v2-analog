# SPDX-License-Identifier: GPL-2.0-only
"""Offline single-return Watch /4 arithmetic and postprocessing candidate."""
import argparse
from pathlib import Path
import struct

from xc_native_call import code, leaf, replay, EXIT
from xc_native_phase import verify
from xc_native_post import assemble, host_header, packet
from xc_pipeline import Step


def join(plain=True, additional=False):
    front, selectors = leaf(plain, additional)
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
    return packets, selectors + literals


def transfer(raw):
    word, ext = struct.unpack(">IH", raw)
    base = (word >> 3) & 7
    if word & 0x00800000:
        width = ((word >> 13) & 48) | ((word >> 6) & 8)
        return True, base, width, width
    imm = ((ext & 1023) << 6) | ((word >> 13) & 32)
    return False, base, 32, (imm ^ 32768)-32768


def audit(data, pool, additional=False):
    """Expand the assumed loop and check byte ranges before normalizing for C."""
    cursors = [0, 0, 96, 0, 0, 0, 0, 0]
    limits = [1024, len(pool), 864, 864, 128, 160, 160, 128]
    # r2 and r3 share entry (96), intermediate (512), scratch (256).
    written = 96
    pc = 0
    end = None
    trips = 0
    count = 0
    while pc < len(data):
        count += 1
        if data[pc:pc+2] == b"\x3c\x1f":
            if pc != len(data)-2 or trips or end is None:
                raise ValueError("premature return")
            break
        if data[pc:pc+2] == b"\x3c\xa0":
            if pc != end or not trips:
                raise ValueError("invalid repeat endpoint")
            trips -= 1
            pc = start if trips else pc+2
            continue
        if data[pc] == 0xd8:
            if end is not None:
                raise ValueError("nested repeat")
            word = int.from_bytes(data[pc:pc+4], "big")
            trips = (word & 127) + int(additional)
            if trips != 8:
                raise ValueError("wrong chunk length")
            start = pc+6
            end = pc+2*((word >> 7) & 8191)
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
        pc += 4 if data[pc:pc+2] == b"\xbf\xf4" else 6
    else:
        raise ValueError("missing return")
    _, literals = assemble(cache=True)
    if cursors != [1024, len(pool)-len(literals), 864, 864, 128, 160, 160, 128]:
        raise ValueError(f"cursor mismatch {cursors}")
    return count


def split_replay(data, pool, plain=True, additional=False):
    packets, expected = join(plain, additional)
    if data != code(packets) or pool != expected:
        raise ValueError("joined packet or table mismatch")
    count = audit(data, pool, additional)
    front, selectors = leaf(plain, additional)
    boundary = len(code(front[:-1]))
    host = replay(data[:boundary]+EXIT[-1][0], pool[:len(selectors)], plain, additional)
    if transfer(data[boundary:boundary+6]) != (False, 1, 32, len(selectors)):
        raise ValueError("incorrect literal base")
    # Recover the two logical input streams from actual r3 offsets.
    post = bytearray(data[boundary+6:])
    pos = 0
    offset = 96
    while pos < len(post)-2:
        if post[pos] == 0xc7:
            _, base, _, delta = transfer(post[pos:pos+6])
            if base == 3:
                if offset < 608:
                    post[pos+3] &= ~24
                offset += delta
        pos += 4 if post[pos:pos+2] == b"\xbf\xf4" else 6
    header = host_header(bytes(post), pool[len(selectors):], cache=True)
    return host, header, count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--packed", action="store_true", help="use packed selectors")
    parser.add_argument("--additional", action="store_true")
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    flags = not args.packed, args.additional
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
