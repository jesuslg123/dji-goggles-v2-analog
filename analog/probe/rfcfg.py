#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""rfcfg.py DUMP_F8000000_64.bin...: decode the RF configuration records found in the
0xF8000000 DSP region (see README "Registros de configuración RF").

A record is located by the signature <rate>,0,0,0xF000 (rate = 30720 kHz in 20 MHz mode, 1920 in 1.4 MHz mode). Relative to it:
  +0x0A  nf          tuned frequency, MHz = nf + 3186          [C] matches DlFreq when linked
  +0x0C  bw index    4 = 20 MHz (30.72 Msps), from the table below   [C] value / [I] meaning
  +0x1A  g[4]        4 x s16, 60 with only noise, 20-21 with a strong link, -10 in 1.4 MHz mode  [I] gain index
  -0x06  seq         counter that advances record to record    [I]
The region also holds the LTE-style table 1920,3840,7680,15360,30720,61440 (kHz) followed by
7..12 (FFT size exponents 128..4096) just before the records.
"""
import struct
import sys

# The record's first rate field follows the bandwidth: 0x7800 (30720 kHz, 20 MHz) or 0x0780 (1920 kHz, 1.4 MHz).
SIGS = [struct.pack('<4H', r, 0, 0, 0xF000) for r in (0x7800, 0x3C00, 0x1E00, 0x0F00, 0x0780)]

for path in sys.argv[1:]:
    b = open(path, 'rb').read()
    rows = []
    for sig in SIGS:
        i = b.find(sig)
        while i != -1:
            rate = struct.unpack_from('<H', b, i)[0]
            nf, bw = struct.unpack_from('<2H', b, i + 0x0A)
            g = struct.unpack_from('<4h', b, i + 0x1A)
            seq = struct.unpack_from('<H', b, i - 0x06)[0]
            mhz = nf + 3186 if nf != 0xFFFF else None
            rows.append((seq, nf, mhz, bw, g, rate))
            i = b.find(sig, i + 1)
    print(path)
    for seq, nf, mhz, bw, g, rate in sorted(rows):
        print('  seq %3d  rate %5d kHz  nf %5d  %s  bw %d  g %s' % (seq, rate, nf, '%d MHz' % mhz if mhz else '(unset) ',
                                                                bw, ','.join(map(str, g))))
