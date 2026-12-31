# SPDX-License-Identifier: GPL-2.0-only
"""Offline NTSC line and burst check for little-endian scan /4 FM dumps."""
import argparse
import cmath
import statistics
import sys
from array import array
from pathlib import Path

BLOCK = 7680
GAP = -32768
TONES = {k: [cmath.exp(-2j * cmath.pi * 3579545 * i / (BLOCK * 1000 * k))
             for i in range(40)] for k in (1, 2)}


def burst_power(samples, rate):
    mean = sum(samples) / len(samples)
    ac = [x - mean for x in samples]
    energy = sum(x*x for x in ac)
    if not energy:
        return 0
    z = sum(x*w for x, w in zip(ac, TONES[rate]))
    return 2 * abs(z)**2 / (len(samples) * energy)


def measure(block):
    """Return successive HSYNC spacings and burst projections per candidate."""
    hits = {1: [], 2: []}
    levels = sorted(x for x in block if x != GAP)
    n = len(levels)
    if n < BLOCK // 2:
        return hits
    threshold = (levels[3*n//100] + levels[12*n//100]) / 2
    previous = {}
    start = None
    for i, x in enumerate(block):
        if x == GAP:
            previous.clear()
            start = None
        elif x < threshold:
            if start is None:
                start = i
        elif start is not None:
            for k in (1, 2):
                if not 29*k <= i-start <= 43*k:
                    continue
                last = previous.get(k)
                previous[k] = start
                if last is None or abs(start-last - 488*k) > 5*k:
                    continue
                burst = block[start+41*k:start+60*k]
                if len(burst) == 19*k and GAP not in burst:
                    hits[k].append((start-last, burst_power(burst, k),
                                   burst_power(burst, 3-k)))
            start = None
    return hits


def classify(hits):
    # Diagnostic thresholds only. Abstain on ambiguous or colourless blocks.
    candidates = []
    for k, rows in hits.items():
        valid = [p for _, p, rival in rows if p >= .35 and p > 3*rival]
        if len(valid) >= 3 and 2*len(valid) >= len(rows):
            candidates.append(k)
    return candidates[0] if len(candidates) == 1 else 0


def masked(samples, labels):
    """Preserve sample count. Hold across unknown blocks after a doubled burst."""
    out = samples[:]
    hold = False
    for i, label in enumerate(labels):
        if label:
            hold = label == 2
        if hold:
            out[i*BLOCK:(i+1)*BLOCK] = array("h", [GAP]) * BLOCK
    if hold:
        end = len(labels) * BLOCK
        out[end:] = array("h", [GAP]) * (len(samples) - end)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--mask-out", type=Path,
                        help="write a new experimental gap-masked dump (one input only)")
    args = parser.parse_args()
    if args.mask_out and len(args.files) != 1:
        parser.error("--mask-out requires exactly one input")
    for path in args.files:
        samples = array("h")
        samples.frombytes(path.read_bytes())
        if sys.byteorder != "little":
            samples.byteswap()
        totals = {1: [], 2: []}
        labels = []
        for off in range(0, len(samples)-BLOCK+1, BLOCK):
            hits = measure(samples[off:off+BLOCK])
            labels.append(classify(hits))
            for k in totals:
                totals[k].extend(hits[k])
        if args.mask_out:
            out = masked(samples, labels)
            if sys.byteorder != "little":
                out.byteswap()
            with args.mask_out.open("xb") as stream:
                out.tofile(stream)
        print(path, ' '.join(f'{k}={labels.count(k)}' for k in (1, 2, 0)))
        print(''.join('.ND'[k] for k in labels))
        for k, rows in totals.items():
            if rows:
                lag, power, rival = map(statistics.median, zip(*rows))
                print(f'{k}x pairs={len(rows)} lag={lag:g} tone={power:.3f} other={rival:.3f}')


if __name__ == '__main__':
    main()
