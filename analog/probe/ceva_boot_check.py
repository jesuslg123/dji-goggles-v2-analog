# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check §34 against TRACE32's offline XC4500 decoder. No target execution."""
import argparse
from pathlib import Path
import re

from ceva_img import blocks, logical
from ceva_sim import simulate


def classify(image, root):
    records = list(blocks(image.read_bytes()))
    first, = (data for kind, addr, data in records if kind == 1 and addr == 0)
    if len(first) < 32:
        raise ValueError("truncated program header")
    # Give the decoder a complete fetch group. Limiting the listing to two
    # bytes turns a valid long instruction into an unknown prefix.
    group = logical(first[:32], 0)
    command = "Data.Set P:0x0 %Byte " + " ".join(f"0x{x:02x}" for x in group)
    _, listing = simulate(root, "CEVA-XC4500", command + "\nWinPrint.Data.List P:0x0--0xE")
    match = re.search(r"^\s*P:00000000\s+.*?SQ\.brr\{t\}\s+0x([\da-fA-F]+)", listing, re.M)
    if not match:
        return "unconfirmed"
    dest = int(match[1], 16)
    if image.name == "cp_X451a.bin" and dest != 0x11E0371E:
        return "DIY mismatch"
    if 0x10000000 <= dest < 0x14000000 and any(
            t == 1 and start <= dest < start + len(data) for t, start, data in records):
        return "external program"
    return "other"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path)
    parser.add_argument("partitions", type=Path)
    args = parser.parse_args()
    root = args.system.resolve(strict=True)
    for core in ("450", "451"):
        paths = [args.partitions / f"dsp_X{core}.bin"]
        paths.extend(args.partitions / "cp_v01.07" / f"cp_X{core}{s}.bin"
                     for s in ("", "a", "b", "c", "d"))
        for path in paths:
            print(path.name, classify(path, root), flush=True)
