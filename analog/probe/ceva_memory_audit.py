# SPDX-License-Identifier: GPL-2.0-only
"""Offline check of the two historical data-buffer assumptions in §33.
Only reads local image files. No device access or search for spare space.
"""
import argparse
import hashlib
from pathlib import Path

from ceva_img import blocks

DDR = (0x0B6DA000, 0x0BBDA000)
SAMPLE = (0x228D0, 0x25400)
WORD = 0x23E00


def audit(blob, check_sample):
    total = 0
    count = 0
    overlaps = 0
    ext_program = False
    sample = bytearray(SAMPLE[1] - SAMPLE[0])
    seen = bytearray(len(sample))
    for kind, addr, data in blocks(blob):
        if kind not in (1, 2) or not data or addr + len(data) > 2**32:
            raise ValueError("invalid load block")
        total += 32 + len(data)
        count += 1
        end = addr + len(data)
        overlaps += addr < DDR[1] and DDR[0] < end
        ext_program |= kind == 1 and 0x10000000 <= addr < 0x14000000
        if not check_sample or kind != 2:
            continue
        lo, hi = max(addr, SAMPLE[0]), min(end, SAMPLE[1])
        if lo < hi:
            part = slice(lo - SAMPLE[0], hi - SAMPLE[0])
            if any(seen[part]):
                raise ValueError("ambiguous data coverage")
            sample[part] = data[lo - addr:hi - addr]
            seen[part] = bytes([1]) * (hi - lo)
    if not count or blob[total:] != bytes(32):
        raise ValueError("missing terminator or malformed size")
    if check_sample and not all(seen):
        raise ValueError("incomplete sample, cannot infer zeros")
    pos = WORD - SAMPLE[0]
    return (count, overlaps, ext_program, len(sample) - sample.count(0),
            int.from_bytes(sample[pos:pos + 4], "little"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("partitions", type=Path)
    root = parser.parse_args().partitions
    images = blocks_seen = collisions = external = 0
    for core in ("164", "450", "451"):
        paths = [root / f"dsp_X{core}.bin"]
        paths.extend(root / "cp_v01.07" / f"cp_X{core}{s}.bin" for s in ("", "a", "b", "c", "d"))
        for path in paths:
            blob = path.read_bytes()
            count, hits, program, nonzero, value = audit(blob, core == "451")
            images += 1
            blocks_seen += count
            collisions += hits
            external += program
            if core == "451":
                print(path.name, hashlib.sha256(blob).hexdigest(),
                      f"nonzero={nonzero} historical_word={value:#010x}")
    print(f"images={images} blocks={blocks_seen} external_program_images={external} "
          f"DDR_window_overlaps={collisions}")
    print("Static overlap only. Runtime ownership and execution permissions unknown.")


if __name__ == "__main__":
    main()
