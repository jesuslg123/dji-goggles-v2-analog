#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""ring_end.py ring_1.bin ring_2.bin ...: locate the exact start and end of the live IQ ring
inside dumps starting at 0xFAD70000 (352 KB -> 0xFAD70000..0xFADC8000).
"""
import math
import struct
import sys

BASE = 0xFAD70000
IQ_START = 0xFAD76780
STEP = 256  # bytes (64 complex int16 samples)

if len(sys.argv) < 3:
    sys.exit("Usage: ring_end.py ring_1.bin ring_2.bin [ring_3.bin ...]")

blobs = [open(p, "rb").read() for p in sys.argv[1:]]
n = min(len(b) for b in blobs)

def chunk_stats(offset):
    diffs = 0
    for a, b in zip(blobs, blobs[1:]):
        if a[offset:offset + STEP] != b[offset:offset + STEP]:
            diffs += 1
    vals = struct.unpack_from("<%dh" % (STEP // 2), blobs[0], offset)
    rms = math.sqrt(sum(v * v for v in vals) / len(vals))
    return diffs, rms

print(f"Analyzing {len(blobs)} dumps ({n} bytes each, base 0x{BASE:08X}..0x{BASE+n:08X})")
prev_live = None
live_runs = []
run_start = None

for off in range(0, n - STEP + 1, STEP):
    diffs, rms = chunk_stats(off)
    live = diffs > 0
    if live != prev_live:
        addr = BASE + off
        if live:
            run_start = addr
        elif run_start is not None:
            live_runs.append((run_start, addr))
            run_start = None
        prev_live = live

if run_start is not None:
    live_runs.append((run_start, BASE + n))

print("Live (changing) regions:")
for s, e in live_runs:
    size = e - s
    print(f"  0x{s:08X} .. 0x{e:08X}  ({size} bytes = {size // 4} IQ samples = {size / 4 / 30720:.4f} ms)")

print("\nBoundary detail around 0xFADBF800..0xFADC2800:")
for addr in range(0xFADBF800, min(BASE + n, 0xFADC2800), STEP):
    off = addr - BASE
    diffs, rms = chunk_stats(off)
    mark = ""
    if addr == 0xFADC0000:
        mark = " <-- 0xFADC0000 (old 301184 B cut)"
    elif addr == 0xFADC1780:
        mark = " <-- 0xFADC1780 (307200 B = 2.500 ms exact)"
    print(f"  0x{addr:08X} (+{addr - IQ_START:6d} B): diffs={diffs}/{len(blobs)-1} rms={rms:7.1f}{mark}")
