# SPDX-License-Identifier: GPL-2.0-only
"""Emit the joined XC4500 Watch /4 image in hardware fetch byte order."""
import argparse
from pathlib import Path

from xc_native_call import code
from xc_native_join import join
from xc_native_reorder import reorder
from xc_native_schedule import schedule
from xc_packets import NOP


def hw_image(raw):
    padded = raw + NOP * ((-len(raw) % 16) // 2)
    return b"".join(padded[i:i+16][::-1] for i in range(0, len(padded), 16))


def image(plain=True, scheduled=False, reordered=False):
    packets, table = join(plain)
    raw = code(packets)
    if reordered:
        raw = reorder(raw)
    elif scheduled:
        raw, _ = schedule(raw)
    return hw_image(raw), table


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--packed", action="store_true", help="use packed selectors")
    parser.add_argument("--scheduled", action="store_true",
                        help="minimize NOP padding with measured XC4500 latencies")
    parser.add_argument("--reordered", action="store_true",
                        help="also move instructions into the latency gaps")
    args = parser.parse_args()
    raw, table = image(not args.packed, args.scheduled, args.reordered)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "joined_hw.bin").write_bytes(raw)
    (args.directory / "joined.le32").write_bytes(table)
    print(f"{len(raw)} hardware bytes, {len(table)} table bytes")
