#!/usr/bin/env python3
"""benchsum.py DIR [--ref FILE] [--head KB]

Summarise a directory written by iqloop.sh into one line per dump:

  t100  up 514.6  cp 02 seq d8 m2 | 5695MHz bw4 g-36 x8 | rms 1262 | spectrum profile

Classifying the IQ head by the profile: edge bands (0, 1, 14, 15) at ~0 dB over a noise reference
mean front-end samples (the channel filter's skirts are present); edge bands 70 dB over mean
processed data with a flat spectrum (measured on 45 loop dumps, no overlap).

  cp / seq / m   CP state byte (0x111D), its counter (0x111E) and mode (0x1130) from the stock
                 status words (FFFC0000). 0 not working, 1 pairing, 2 normal, 3 lost, 4 ARM error,
                 5 DSP error, 6 AMT, 7 search, 8 random access. "--" if the dump has no FFFC0000.
  RF records     the (MHz, bandwidth index, gain index) configurations found in F8000000, most
                 frequent first, with how many records carry each. The records are a ring of
                 per-hop configurations: which one is active when the IQ was captured is not
                 known, so in hopping states read this column as the set, not as the current value.
  rms            RMS per component of the first --head KB (default 16) of the IQ buffer.
  profile        average power in 16 sub-bands across -fs/2..+fs/2 (fs = 30.72 MHz, 1.92 MHz per
                 band, band 0 = most negative offset), in dB. With --ref FILE (a FAD40000 region
                 dump taken with only noise, same gain) it is the excess over that noise, in dB,
                 and rms is also given in dB over the reference.

Read-only analysis of files already on the PC. Pure Python, no dependencies.
Caveat: the head of the IQ buffer only holds real front-end samples in some radio states
(see analog/probe/README.md); in others it holds processed data with a flat spectrum.
"""
import argparse
import glob
import math
import os
import re
import struct
from collections import Counter

IQ_OFF = 0x36780  # 0xFAD76780 inside the 0xFAD40000 region dump
FS_MHZ = 30.72
BANDS = 16
SIGS = [struct.pack('<4H', r, 0, 0, 0xF000) for r in (0x7800, 0x3C00, 0x1E00, 0x0F00, 0x0780)]
STATES = {0: 'not working', 1: 'pairing', 2: 'normal', 3: 'lost', 4: 'ARM error', 5: 'DSP error',
          6: 'AMT', 7: 'search', 8: 'random access'}


def fft(a):
    n = len(a)
    if n == 1:
        return a
    e, o = fft(a[0::2]), fft(a[1::2])
    t = [complex(math.cos(-2 * math.pi * k / n), math.sin(-2 * math.pi * k / n)) * o[k]
         for k in range(n // 2)]
    return [e[k] + t[k] for k in range(n // 2)] + [e[k] - t[k] for k in range(n // 2)]


def head_iq(path, kb):
    raw = open(path, 'rb').read()[IQ_OFF:IQ_OFF + kb * 1024]
    n = len(raw) // 4
    v = struct.unpack('<%dh' % (2 * n), raw[:4 * n])
    return [complex(v[2 * k], v[2 * k + 1]) for k in range(n)]


def rms(z):
    return math.sqrt(sum(abs(x) ** 2 for x in z) / len(z) / 2) if z else 0.0


def profile(z, n=256):
    w = [0.5 - 0.5 * math.cos(2 * math.pi * k / n) for k in range(n)]
    acc, c = [0.0] * n, 0
    for o in range(0, len(z) - n + 1, n):
        x = fft([z[o + k] * w[k] for k in range(n)])
        for k in range(n):
            acc[k] += abs(x[k]) ** 2
        c += 1
    if not c:
        return None
    sh = [acc[(k + n // 2) % n] / c for k in range(n)]  # fftshift
    per = n // BANDS
    return [10 * math.log10(sum(sh[b * per:(b + 1) * per]) / per + 1e-9) for b in range(BANDS)]


def rf_records(b):
    rows = []
    for sig in SIGS:
        i = b.find(sig)
        while i != -1 and i + 0x1C <= len(b):
            rate = struct.unpack_from('<H', b, i)[0]
            nf, bw = struct.unpack_from('<2H', b, i + 0x0A)
            g = struct.unpack_from('<h', b, i + 0x1A)[0]
            if nf != 0xFFFF:
                rows.append((nf + 3186, rate, bw, g))
            i = b.find(sig, i + 1)
    return rows


def read(path):
    try:
        return open(path, 'rb').read()
    except FileNotFoundError:
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument('dir')
    ap.add_argument('--ref', help='FAD40000 region dump with only noise (same gain)')
    ap.add_argument('--head', type=int, default=16, help='KB of the IQ buffer to analyse')
    a = ap.parse_args()

    ref_prof = ref_rms = None
    if a.ref:
        zr = head_iq(a.ref, a.head)
        ref_prof, ref_rms = profile(zr), rms(zr)
        print('reference %s: rms %.1f' % (os.path.basename(a.ref), ref_rms))

    ids = sorted({int(m.group(1)) for f in glob.glob(os.path.join(a.dir, 't*_*.bin'))
                  for m in [re.match(r't(\d+)_', os.path.basename(f))] if m})
    if not ids:
        raise SystemExit('no tNNN_*.bin files in %s' % a.dir)
    print('profile: %d bands of %.2f MHz, band 0 = %.1f MHz offset%s'
          % (BANDS, FS_MHZ / BANDS, (-0.5 + 0.5 / BANDS) * FS_MHZ, ', dB over reference' if ref_prof else ', dB'))
    for t in ids:
        p = lambda s: os.path.join(a.dir, 't%d_%s' % (t, s))
        up = read(p('uptime.txt'))
        up = up.split()[0].decode() if up else '?'
        st = read(p('FFFC0000.bin'))
        cp = ('%02x seq %02x m%d' % (st[0x111D], st[0x111E], st[0x1130])) if st and len(st) > 0x1130 else '-- --- --'
        rf = read(p('F8000000.bin'))
        recs = rf_records(rf) if rf else []
        if recs:
            lo = ', '.join('%dMHz bw%d g%d x%d' % (m, bw, g, c)
                           for (m, rate, bw, g), c in Counter(recs).most_common(3))
        else:
            lo = 'no RF records'
        iq = read(p('FAD40000.bin'))
        if iq and len(iq) > IQ_OFF + a.head * 1024:
            z = head_iq(p('FAD40000.bin'), a.head)
            r = rms(z)
            prof = profile(z)
            rr = 'rms %6.0f' % r
            if ref_rms:
                rr += ' (%+5.1f dB)' % (20 * math.log10(max(r, 1e-9) / ref_rms))
            vals = ''
            if prof:
                vals = ' '.join('%3.0f' % (x - (ref_prof[i] if ref_prof else 0)) for i, x in enumerate(prof))
        else:
            rr, vals = 'no IQ dump', ''
        print('t%-4d up %7s  cp %s | %-46s | %s | %s' % (t, up, cp, lo, rr, vals))


if __name__ == '__main__':
    main()
