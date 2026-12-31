#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""hopsum.py DIR [--min-dwell S]

Summarise a hoploop.sh capture (times.txt + slices.bin.gz): how long the radio stays on each
RF configuration during the search, and in which order.

Each 8 KB sample holds the RF config ring (up to 10 records). The state of a sample is the
most frequent (MHz, bandwidth index) among its records; the sample is "uniform" when all
records agree. Consecutive samples with the same state form a run. A run's dwell is measured
from its first sample to the first sample of the next run, so it is accurate to about one
sampling period (printed).

Read-only analysis of files already on the PC. Pure Python, no dependencies.
"""
import argparse
import gzip
import os
import struct
import sys
from collections import Counter

SIGS = [struct.pack('<4H', r, 0, 0, 0xF000) for r in (0x7800, 0x3C00, 0x1E00, 0x0F00, 0x0780)]
SLICE = 8192


def rf_records(b):
    rows = []
    for sig in SIGS:
        i = b.find(sig)
        while i != -1 and i + 0x1C <= len(b):
            nf, bw = struct.unpack_from('<2H', b, i + 0x0A)
            g = struct.unpack_from('<h', b, i + 0x1A)[0]
            if nf != 0xFFFF:
                rows.append((nf + 3186, bw, g))
            i = b.find(sig, i + 1)
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument('dir')
    ap.add_argument('--min-dwell', type=float, default=0.0, help='only list runs at least this long (s)')
    a = ap.parse_args()

    times = [float(x) for x in open(os.path.join(a.dir, 'times.txt')).read().split()]
    raw = gzip.open(os.path.join(a.dir, 'slices.bin.gz')).read()
    n = min(len(times), len(raw) // SLICE)
    if n < 2:
        sys.exit('fewer than 2 samples')
    dts = sorted(b - a_ for a_, b in zip(times[:n], times[1:n]))
    period = dts[len(dts) // 2]
    print('%d samples over %.1f s (%.1f Hz, median period %.0f ms, max %.0f ms)'
          % (n, times[n - 1] - times[0], (n - 1) / (times[n - 1] - times[0]), period * 1000, dts[-1] * 1000))

    states, uniform = [], 0
    for k in range(n):
        recs = rf_records(raw[k * SLICE:(k + 1) * SLICE])
        if not recs:
            states.append(None)
            continue
        c = Counter((m, bw) for m, bw, g in recs)
        states.append(c.most_common(1)[0][0])
        uniform += len(c) == 1
    print('samples with no RF records: %d; with a uniform ring: %d' % (states.count(None), uniform))

    runs = []  # (state, t_start, t_end, samples)
    for k, s in enumerate(states):
        if runs and runs[-1][0] == s:
            runs[-1][2] = times[k]
            runs[-1][3] += 1
        else:
            runs.append([s, times[k], times[k], 1])
    # dwell = until the next run starts (last run: until its last sample + one period)
    dw = []
    for i, r in enumerate(runs):
        end = runs[i + 1][1] if i + 1 < len(runs) else r[2] + period
        dw.append(end - r[1])
    print('runs: %d (one run = consecutive samples with the same state)' % len(runs))

    by = {}
    for r, d in zip(runs[1:-1], dw[1:-1]):  # drop the two truncated ends
        by.setdefault(r[0], []).append(d)
    print('\ndwell per state, complete runs only (+/- %.0f ms):' % (period * 1000))
    for s in sorted(by, key=lambda x: (x is None, x)):
        v = sorted(by[s])
        lab = 'no records' if s is None else '%d MHz bw%d' % s
        print('  %-18s n=%3d  min %.2f  median %.2f  mean %.2f  max %.2f s' %
              (lab, len(v), v[0], v[len(v) // 2], sum(v) / len(v), v[-1]))

    print('\ntransitions (state -> next, count):')
    tr = Counter()
    for i in range(len(runs) - 1):
        tr[(runs[i][0], runs[i + 1][0])] += 1
    for (x, y), c in tr.most_common(8):
        f = lambda s: 'none' if s is None else '%d/bw%d' % s
        print('  %s -> %s : %d' % (f(x), f(y), c))

    print('\nruns (t from start, dwell, state, samples)%s:' % (' >= %.1f s' % a.min_dwell if a.min_dwell else ''))
    shown = 0
    for r, d in zip(runs, dw):
        if d < a.min_dwell:
            continue
        lab = 'no records' if r[0] is None else '%d MHz bw%d' % r[0]
        print('  t+%6.2f  %6.2f s  %-14s %3d samples' % (r[1] - times[0], d, lab, r[3]))
        shown += 1
        if shown >= 60:
            print('  ...')
            break


if __name__ == '__main__':
    main()
