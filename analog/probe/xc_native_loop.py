# SPDX-License-Identifier: GPL-2.0-only
"""Offline XC4500 chunk loop candidates. Repeat-count semantics unconfirmed."""
import argparse
from pathlib import Path
import struct

from xc_native_io import assemble, replay
from xc_native_phase import verify

NOP = (bytes.fromhex("3ca0"), "SQ.nop")
GROUPS = 8


def chunk(plain=False, additional=False, unrolled=False):
    body, table = assemble(plain)
    if unrolled:
        return body * GROUPS, table
    # Target a NOP so either endpoint convention includes both stores.
    end = 6 + sum(len(raw) for raw, _ in body)
    if end & 1 or end >= 0x4000:
        raise ValueError("invalid repeat displacement")
    count = GROUPS - int(additional)
    header = struct.pack(">IH", 0xd8000000 | (end << 6) | count, 0x3800)
    # TRACE32 listing base used by xc_native_phase.verify.
    name = f"SQ.bkrep #0x{count:X},0x{0x100+end:X}"
    return [(header, name), *body, NOP], table


def model(data, table, plain=False, additional=False, unrolled=False):
    if unrolled:
        width, remainder = divmod(len(data), GROUPS)
        if remainder or data != data[:width]*GROUPS:
            raise ValueError("unrolled group mismatch")
        host = replay(data[:width], table, plain)
        return buffered(host, GROUPS)
    if len(data) < 8:
        raise ValueError("missing loop")
    word, extension = struct.unpack_from(">IH", data)
    if word >> 20 != 0xd80 or extension != 0x3800:
        raise ValueError("unsupported repeat form")
    end = ((word >> 7) & 0x1fff)*2
    if end != len(data)-2 or data[end:] != NOP[0]:
        raise ValueError("loop endpoint is not the final NOP")
    trips = (word & 127) + int(additional)
    if trips != GROUPS:
        raise ValueError(f"{trips} passes cannot fill exactly one chunk")
    # replay checks the complete group bytes, register order, and cursor deltas.
    host = replay(data[6:end], table, plain)
    return buffered(host, trips)


def buffered(host, trips):
    license_line, body = host.split("\n", 1)
    return f"{license_line}\n#define XC_BUFFERED_GROUPS {trips}U\n{body}"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--plain", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--unrolled", action="store_true", help="emit eight copies without SQ.bkrep")
    mode.add_argument("--additional", action="store_true",
                        help="assume the count excludes the initial pass")
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    packets, table = chunk(args.plain, args.additional, args.unrolled)
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    data = b"".join(raw for raw, _ in packets)
    host = model(data, table, args.plain, args.additional, args.unrolled)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "chunk.packets").write_bytes(data)
    (args.directory / "selectors.le32").write_bytes(table)
    (args.directory / "chunk.c").write_text(host)
    label = "unrolled" if args.unrolled else packets[0][1]
    print(f"{label}, {len(data)} bytes, host assumes {GROUPS} passes")
