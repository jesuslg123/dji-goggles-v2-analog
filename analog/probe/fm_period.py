# SPDX-License-Identifier: GPL-2.0-only
"""Compare nominal and doubled NTSC line periods in little-endian FM dumps."""
import argparse
import math
import sys
from array import array
from pathlib import Path


def correlation(samples, lag):
    n = sx = sy = xx = yy = xy = 0
    for i in range(lag, len(samples)):
        x, y = samples[i], samples[i - lag]
        if x == -32768 or y == -32768:
            continue
        sx += x
        sy += y
        xx += x * x
        yy += y * y
        xy += x * y
        n += 1
    denominator = (n * xx - sx * sx) * (n * yy - sy * sy)
    return (n * xy - sx * sy) / math.sqrt(denominator) if denominator else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.files:
        samples = array("h")
        samples.frombytes(path.read_bytes())
        if sys.byteorder != "little":
            samples.byteswap()
        values = [correlation(samples, lag) for lag in (488, 976, 978)]
        print(path, *(f"r{lag}={r:.3f}" if r is not None else f"r{lag}=NA"
                      for lag, r in zip((488, 976, 978), values)))


if __name__ == "__main__":
    main()
