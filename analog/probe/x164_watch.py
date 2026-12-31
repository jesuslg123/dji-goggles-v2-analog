# SPDX-License-Identifier: GPL-2.0-only
"""Offline V01.07 X164a message landmarks and retained RF state comparison.

All instruction forms are hypotheses. No device I/O, patching or code export.
"""
import argparse
from collections import Counter
import gzip
import hashlib
from pathlib import Path
import re
import struct

from ceva_img import blocks, logical, regions
from fm_rate import BLOCK
from hopsum import SLICE
from rf_trace import records

IMAGE = '48433319754cbd9aa781604897e26285022384cdf25a617899ecdc33460946ce'


def compare(word):
    """Candidate unsigned immediate, predicate and source for dispatch compares."""
    if word >> 16 not in (0x89d6, 0x89d7, 0x8bd6, 0x8bd7,
                          0xc9d6, 0xc9d7, 0xcbd6, 0xcbd7):
        return None
    return ((word >> 14 & 7) << 4 | (word >> 4 & 15), word >> 8 & 7, word & 15)


def string_refs(code, base, strings):
    for i in range(0, len(code)-7, 2):
        prefix, word = struct.unpack_from('>II', code, i)
        if prefix >> 24 != 0xf8 or (word >> 16 & 0xbffe) != 0x97b4:
            continue
        target = ((prefix & 0xffffff) << 12) | (word >> 5 & 4095)
        if target in strings:
            yield base+i, target


def inspect(image):
    if hashlib.sha256(image).hexdigest() != IMAGE:
        raise ValueError('expected cp_X164a.bin V01.07 (see firmware-reference.md)')
    parts = regions(blocks(image))
    strings = {a+m.start(): m[0][:-1] for kind, a, data in parts if kind == 2
               for m in re.finditer(rb'[ -~]{6,}\x00', data)}
    code = {a: logical(data, a) for kind, a, data in parts if kind == 1}
    refs = [(pc, v) for a, data in code.items() for pc, v in string_refs(data, a, strings)]
    print('candidate references', len(refs), 'distinct strings', len({v for _, v in refs}))
    for pc, target in refs:
        if strings[target].startswith((b'u8_chn_num', b'u16_racing_mode', b'not support config bandwidth')):
            print(f'{pc:#x} -> {target:#x}', strings[target].decode())
    base = 0x11400000
    for i in range(0xf5f2, 0xf8a0, 2):
        result = compare(struct.unpack_from('>I', code[base], i)[0])
        if result and result[2] == 0:
            print(f'{base+i:#x} candidate compare {result[0]} predicate {result[1]}')


def state(data):
    """Offsets within the existing hoploop slice. Never read a live address."""
    if len(data) != SLICE:
        raise ValueError('incomplete RF slice')
    tag, = struct.unpack_from('<I', data, 0xb64)
    nf, bw, flag = struct.unpack_from('<HHH', data, 0xd2a)
    nf_match = all(struct.unpack_from('<H', data, pos)[0] == nf
                   for pos in (0x1a04, 0x1a5a, 0x1d68))
    bw_match = all(struct.unpack_from('<H', data, pos)[0] == bw
                   for pos in (0x1a52, 0x1aac))
    return tag, nf, bw, flag, nf_match, bw_match


def replay(stream, stride):
    counts, matches = Counter(), Counter()
    while True:
        frame = stream.read(stride)
        if not frame:
            break
        if len(frame) != stride:
            raise ValueError('truncated recording')
        data = frame[:SLICE]
        tag, nf, bw, flag, nf_ok, bw_ok = state(data)
        rows = list(records(data))
        if len(rows) != 10:
            raise ValueError('expected ten RF records')
        key = (hex(tag), nf+3186, bw, flag)
        counts[key] += 1
        matches[nf_ok, bw_ok, sum((m, w) == (nf+3186, bw) for m, _, w in rows)] += 1
    if not counts:
        raise ValueError('empty recording')
    print('tag MHz bw flag count')
    for key, n in counts.most_common():
        print(*key, n)
    print('nf_copies_agree bw_copies_agree matching_records count')
    for key, n in matches.most_common():
        print(*key, n)


def snapshot(data):
    """Report a candidate message slot separately from state in a saved dump."""
    if len(data) != 65536:
        raise ValueError('expected a saved 64 KiB X164 data dump')
    tag, nf, bw, flag, nf_ok, bw_ok = state(data[0xa000:0xc000])
    message_id, = struct.unpack_from('<I', data, 0xe5a8)
    print(f'tag={tag:#x} MHz={nf+3186} bw={bw} flag={flag} nf_ok={nf_ok} bw_ok={bw_ok}')
    if message_id == 81:
        watch, index, channel = struct.unpack_from('<BBH', data, 0xe5b0)
        print(f'candidate type 81: flag={watch} bw={index} nf={channel}')
    else:
        print('no type 81 marker at the candidate slot')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--image', type=Path)
    source.add_argument('--snapshot', type=Path, help='saved X164 data dump')
    source.add_argument('--trace', type=Path, help='rf_trace.c default trace.bin')
    source.add_argument('--search', type=Path, help='hoploop slices.bin.gz')
    args = parser.parse_args()
    if args.image:
        inspect(args.image.read_bytes())
    elif args.snapshot:
        snapshot(args.snapshot.read_bytes())
    elif args.trace:
        with args.trace.open('rb') as stream:
            replay(stream, SLICE + 2*BLOCK)
    else:
        with gzip.open(args.search, 'rb') as stream:
            replay(stream, SLICE)


if __name__ == '__main__':
    main()
