# SPDX-License-Identifier: GPL-2.0-only
"""Summarise RF records beside sparse NTSC FM snapshots from rf_trace.c."""
import argparse
import gzip
from array import array
from collections import Counter
from pathlib import Path
import struct
import sys

from fm_rate import BLOCK, classify, measure
from hopsum import SIGS, SLICE


def records(data):
    for sig in SIGS:
        pos = data.find(sig)
        while pos >= 0:
            if pos + 14 <= len(data):
                nf, bw = struct.unpack_from('<HH', data, pos + 10)
                if nf != 65535:
                    yield nf + 3186, int.from_bytes(sig[:2], 'little'), bw
            pos = data.find(sig, pos + 1)


def fast_rows(times):
    previous = -1
    for row in times.read_text().splitlines():
        time, *items = row.split()
        t = float(time)
        if t <= previous:
            raise ValueError('unordered timestamps')
        previous = t
        configs = []
        for item in items:
            _, _, high, mhz, bw = item.split(',')
            configs.append((int(mhz), int(high) * 256, int(bw)))
        yield t, configs


def public_summary(times, baseline):
    """Compare retained records, without treating snapshots as RF dwell."""
    with gzip.open(baseline, 'rb') as stream:
        reference = []
        for data in iter(lambda: stream.read(SLICE), b''):
            if len(data) != SLICE:
                raise ValueError('short baseline slice')
            reference.append(list(records(data)))
    rows = list(fast_rows(times))
    for name, snapshots in [('search', reference), ('scan', [r for _, r in rows])]:
        if not snapshots or any(len(r) != 10 for r in snapshots):
            raise ValueError(f'{name} requires ten records per snapshot')
        for freq in (5745, 5839):
            counts = Counter(sum(mhz == freq for mhz, _, _ in r) for r in snapshots)
            print(name, freq, 'total', len(snapshots), 'all_ten', counts[10],
                  'one_only', counts[1], 'any', len(snapshots)-counts[0])
    previous = None
    hits = [t for t, r in rows if any(mhz == 5745 for mhz, _, _ in r)]
    print('scan_entry_ms previous_three_samples_ms_before_entry 5745_ms_before_entry')
    for i, (t, configs) in enumerate(rows):
        n = sum(rate == 15360 for _, rate, _ in configs)
        if n == 5:
            continue
        if n > 5 and previous is False:
            prior = [round(t-u, 2) for u, _ in rows[max(0, i-3):i]]
            offsets = [round(t-u, 2) for u in hits if 0 < t-u <= 20]
            print(t, prior, offsets)
        previous = n > 5


def fast_summary(times, loaded):
    """Report steady runs by strict majority, excluding the truncated ends."""
    exits = []
    for row in loaded.read_text().splitlines():
        start, wall, _, _, status = map(float, row.split())
        if status == 0:
            exits.append(start + wall)
    runs = []
    counts = Counter()
    for t, configs in fast_rows(times):
        counts.update(configs)
        rates = Counter(rate for _, rate, _ in configs)
        if len(configs) != 10 or max(rates.values()) <= 5:
            continue
        rate = rates.most_common(1)[0][0]
        if not runs or runs[-1][1] != rate:
            runs.append((t, rate))
    print('records', counts)
    print('start_ms rate_kHz duration_ms helper_exits_ms_after_first_100ms')
    for (t, rate), (end, _) in zip(runs[1:], runs[2:]):
        offsets = [round(e-t, 1) for e in exits if t+100 < e < end]
        print(f'{t:.3f} {rate} {end-t:.3f} {offsets}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--compare-search', type=Path, metavar='SLICES_GZ',
                       help='compare fasttimes.log to a hoploop search capture')
    modes.add_argument('--fast', action='store_true',
                        help='read fasttimes.log and fastloaded.log from compact capture')
    args = parser.parse_args()
    folder = args.directory
    if args.compare_search:
        public_summary(folder / 'fasttimes.log', args.compare_search)
        return
    if args.fast:
        fast_summary(folder / 'fasttimes.log', folder / 'fastloaded.log')
        return
    counts, matches = Counter(), Counter()
    previous = None
    with (folder / 'trace.bin').open('rb') as raw:
        for index, row in enumerate((folder / 'times.log').read_text().splitlines()):
            i, t, end = map(float, row.split())
            rf = raw.read(SLICE)
            fm = array('h')
            fm.frombytes(raw.read(2*BLOCK))
            if i != index or len(fm) != BLOCK or end < t:
                raise ValueError(f'bad frame {index}')
            if sys.byteorder != 'little':
                fm.byteswap()
            configs = Counter(records(rf))
            counts.update(configs)
            state = next(iter(configs)) if len(configs) == 1 else 'mixed' if configs else 'empty'
            label = '.ND'[classify(measure(fm))]
            matches[state, label] += 1
            if state != previous:
                print(f'{t:.3f} ms  {index}  {configs}')
                previous = state
        if raw.read(1) or not matches:
            raise ValueError('incomplete timing data')
    print('records', counts)
    print('snapshots', matches)


if __name__ == '__main__':
    main()
