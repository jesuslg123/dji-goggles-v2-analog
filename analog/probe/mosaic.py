#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mosaic.py DIR OUT.pgm [--max N]

The same thing the goggles' snapshot mode does, on the PC: decode every IQ dump in DIR (iqloop.sh captures,
tNNN_FAD40000.bin, IQ at +0x36780) with build/run_capture as NTSC, keep those where the receiver locks
(>= 10 lines) and stack their lines into one picture, one strip after another. Each strip is ~34 lines from a
different instant, so this is a collage, not a frame. Pure Python 3 + the compiled build/run_capture.
"""
import glob
import os
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
rc = os.path.join(here, '..', 'build', 'run_capture')
if not os.path.exists(rc):
    sys.exit('build it first: make -C analog build/run_capture')
src, out = sys.argv[1], sys.argv[2]
mx = int(sys.argv[sys.argv.index('--max') + 1]) if '--max' in sys.argv else 40
rows, used = [], 0
for f in sorted(glob.glob(os.path.join(src, 't*_FAD40000.bin'))):
    with tempfile.NamedTemporaryFile(suffix='.pgm') as t:
        r = subprocess.run([rc, f, '0x36780', '0', 'ntsc', t.name], capture_output=True, text=True).stdout
        lines = 0
        for ln in r.splitlines():
            if ln.startswith('locked 1'):
                lines = int(ln.split('lines rendered ')[1].split(',')[0])
        if lines < 10:
            continue
        b = open(t.name, 'rb').read()
    head = b.split(b'\n', 3)
    w, h = map(int, head[1].split())
    for y in range(0, h, 2):  # run_capture writes each decoded line twice
        r_ = head[3][y * w:(y + 1) * w]
        rows += [r_, r_]
    rows += [bytes([255]) * w]
    used += 1
    if used >= mx:
        break
open(out, 'wb').write(b'P5\n720 %d\n255\n' % len(rows) + b''.join(rows))
print('%d strips, %d rows -> %s' % (used, len(rows), out))
