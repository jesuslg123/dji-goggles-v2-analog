#!/usr/bin/env python3
"""rfcfg.py DUMP_F8000000_64.bin...: decode the RF configuration records found in the
0xF8000000 DSP region (see README "Registros de configuración RF").

A record is located by the signature 0x7800,0,0,0xF000 (30720 and 61440 kHz). Relative to it:
  +0x0A  nf          tuned frequency, MHz = nf + 3186          [C] matches DlFreq when linked
  +0x0C  bw index    4 = 20 MHz (30.72 Msps), from the table below   [C] value / [I] meaning
  +0x1A  g[4]        4 x u16, 60 with only noise, 20-21 with a strong link  [I] gain index
  -0x06  seq         counter that advances record to record    [I]
The region also holds the LTE-style table 1920,3840,7680,15360,30720,61440 (kHz) followed by
7..12 (FFT size exponents 128..4096) just before the records.
"""
import struct
import sys

SIG = struct.pack('<4H', 0x7800, 0, 0, 0xF000)

for path in sys.argv[1:]:
    b = open(path, 'rb').read()
    i = b.find(SIG)
    rows = []
    while i != -1:
        nf, bw = struct.unpack_from('<2H', b, i + 0x0A)
        g = struct.unpack_from('<4H', b, i + 0x1A)
        seq = struct.unpack_from('<H', b, i - 0x06)[0]
        mhz = nf + 3186 if nf != 0xFFFF else None
        rows.append((seq, nf, mhz, bw, g))
        i = b.find(SIG, i + 1)
    print(path)
    for seq, nf, mhz, bw, g in sorted(rows):
        print('  seq %3d  nf %5d  %s  bw %d  g %s' % (seq, nf, '%d MHz' % mhz if mhz else '(unset) ', bw,
                                                    ','.join(map(str, g))))
