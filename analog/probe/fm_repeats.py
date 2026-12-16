# SPDX-License-Identifier: GPL-2.0-only
"""Search 7.68 Msps int16 LE FM dumps for exact non-gap repeats at 1..8 ms."""
import argparse
from array import array
from pathlib import Path
import sys

MS = 7680
GAP = -32768
SEED = MS // 16


def repeats(samples, lag):
    """Expand aligned seeds in both directions. Any 2*SEED run contains a full seed."""
    end = len(samples) - lag
    skip = 0
    for i in range(0, end - SEED + 1, SEED):
        if i < skip or samples[i] == GAP:
            continue
        chunk = samples[i:i + SEED]
        if chunk != samples[i + lag:i + lag + SEED] or GAP in chunk:
            continue
        a, b = i, i + SEED
        while a and samples[a - 1] != GAP and samples[a - 1] == samples[a - 1 + lag]:
            a -= 1
        while b < end and samples[b] != GAP and samples[b] == samples[b + lag]:
            b += 1
        skip = b
        if b - a >= 2 * SEED and len(set(samples[a:b])) >= 16:
            yield a, b


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.files:
        samples = array("h")
        samples.frombytes(path.read_bytes())
        if sys.byteorder != "little":
            samples.byteswap()
        hits = 0
        for ms in range(1, 9):
            for a, b in repeats(samples, MS * ms):
                print(f"{path.name} lag={ms}ms first={a} second={a + MS * ms} "
                      f"length={b - a} ({(b-a)/MS:.4f}ms)")
                hits += 1
        print(f"{path.name} exact runs >=125us with >=16 distinct values: {hits}")


if __name__ == "__main__":
    main()
