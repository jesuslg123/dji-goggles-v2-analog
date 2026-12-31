#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""benchsum.py DIR [--ref FILE] [--head KB]

Summarise a directory written by iqloop.sh into one line per dump:

  t100  up 514.6  cp 02 seq d8 m2 | 5695MHz bw4 g-36 x8 | rms 1262 | frz   0% dsch 0/0 | spectrum profile

  frz            share of the buffer tail (from +24 KB) identical to the previous dump. ~0 % when the
                 buffer is being refreshed; ~100 % when it is frozen (seen only with a VTX on).
  dsch           dschNum/dschErr from the last radio stats line (0/0 in the VTX-off baseline).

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
                 and rms is also given in dB over the reference. With --ref-dir DIR (a baseline
                 loop with VTX and Vista off) the reference is built per tuned frequency and each
                 dump is compared with the reference of its own frequency (20 MHz mode only).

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


def load_dump(dirpath, t, kb):
    """Everything benchsum needs from one tNNN dump: uptime, CP words, RF records, IQ head."""
    p = lambda s: os.path.join(dirpath, 't%d_%s' % (t, s))
    up = read(p('uptime.txt'))
    st = read(p('FFFC0000.bin'))
    rf = read(p('F8000000.bin'))
    iq = read(p('FAD40000.bin'))
    lg = read(p('log.txt'))
    ds = re.findall(rb'dschNum (\d+), dschErr (\d+)', lg) if lg else []
    out = {'t': t, 'up': up.split()[0].decode() if up else '?',
           'dsch': ('%s/%s' % (ds[-1][0].decode(), ds[-1][1].decode())) if ds else '-/-',
           'tail': iq[IQ_OFF + 24 * 1024:] if iq else None,
           'cp': ('%02x seq %02x m%d' % (st[0x111D], st[0x111E], st[0x1130])) if st and len(st) > 0x1130 else '-- --- --',
           'recs': rf_records(rf) if rf else [], 'z': None}
    if iq and len(iq) > IQ_OFF + kb * 1024:
        out['z'] = head_iq(p('FAD40000.bin'), kb)
    return out


def dump_ids(dirpath):
    ids = sorted({int(m.group(1)) for f in glob.glob(os.path.join(dirpath, 't*_*.bin'))
                  for m in [re.match(r't(\d+)_', os.path.basename(f))] if m})
    if not ids:
        raise SystemExit('no tNNN_*.bin files in %s' % dirpath)
    return ids


def build_refs(dirpath, kb):
    """Per-frequency noise reference from a baseline loop (VTX and Vista off).

    Uses only dumps whose RF ring is uniform (a single configuration), 20 MHz mode and gain
    index 60, and whose spectrum looks like real front-end samples (edge bands >= 30 dB below the
    middle). Per frequency it keeps the dumps within 0.7..1.4 x the median rms (drops ambient
    bursts) and averages their band power. Returns {MHz: (median_rms, profile_dB, n_used, n_seen)}.
    """
    seen = {}
    for t in dump_ids(dirpath):
        dm = load_dump(dirpath, t, kb)
        cfgs = set(dm['recs'])
        if len(cfgs) != 1 or dm['z'] is None:
            continue
        mhz, rate, bw, g = next(iter(cfgs))
        if bw != 4 or g != 60:
            continue
        prof = profile(dm['z'])
        if prof is None or (sum(prof[3:13]) / 10 - (prof[0] + prof[1] + prof[14] + prof[15]) / 4) < 30:
            continue
        seen.setdefault(mhz, []).append((rms(dm['z']), prof))
    refs = {}
    for mhz, lst in seen.items():
        med = sorted(r for r, _ in lst)[len(lst) // 2]
        keep = [pr for r, pr in lst if 0.7 * med <= r <= 1.4 * med]
        avg = [10 * math.log10(sum(10 ** (pr[b] / 10) for pr in keep) / len(keep)) for b in range(BANDS)]
        refs[mhz] = (med, avg, len(keep), len(lst))
    return refs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument('dir')
    ap.add_argument('--ref', help='FAD40000 region dump with only noise (same gain)')
    ap.add_argument('--ref-dir', help='baseline loop (VTX and Vista off): builds a noise reference per frequency')
    ap.add_argument('--head', type=int, default=16, help='KB of the IQ buffer to analyse')
    a = ap.parse_args()

    ref_prof = ref_rms = None
    refs = {}
    if a.ref_dir:
        refs = build_refs(a.ref_dir, a.head)
        for mhz in sorted(refs):
            med, _, used, seen = refs[mhz]
            print('reference %d MHz: median rms %.1f from %d of %d usable dumps' % (mhz, med, used, seen))
    elif a.ref:
        zr = head_iq(a.ref, a.head)
        ref_prof, ref_rms = profile(zr), rms(zr)
        print('reference %s: rms %.1f' % (os.path.basename(a.ref), ref_rms))

    print('profile: %d bands of %.2f MHz, band 0 = %.1f MHz offset%s'
          % (BANDS, FS_MHZ / BANDS, (-0.5 + 0.5 / BANDS) * FS_MHZ,
             ', dB over reference' if (ref_prof or refs) else ', dB'))
    prev_tail = None
    for t in dump_ids(a.dir):
        dm = load_dump(a.dir, t, a.head)
        frz = '  --'
        if dm['tail'] and prev_tail:
            nchunk = min(len(dm['tail']), len(prev_tail)) // 1024
            if nchunk:
                same = sum(1 for k in range(nchunk)
                           if dm['tail'][k * 1024:(k + 1) * 1024] == prev_tail[k * 1024:(k + 1) * 1024])
                frz = '%3d%%' % (100 * same // nchunk)
        prev_tail = dm['tail']
        recs = dm['recs']
        if recs:
            common = Counter(recs).most_common(3)
            lo = ', '.join('%dMHz bw%d g%d x%d' % (m, bw, g, c) for (m, rate, bw, g), c in common)
        else:
            common, lo = [], 'no RF records'
        rp, rr_ = ref_prof, ref_rms
        tag = ''
        if refs:
            mhz = common[0][0][0] if common else None
            if mhz in refs and common[0][0][2] == 4:
                rr_, rp = refs[mhz][0], refs[mhz][1]
            else:
                rp = rr_ = None
                tag = ' (no ref)'
        if dm['z']:
            r = rms(dm['z'])
            prof = profile(dm['z'])
            rr = 'rms %6.0f' % r
            if rr_:
                rr += ' (%+5.1f dB)' % (20 * math.log10(max(r, 1e-9) / rr_))
            rr += tag
            vals = ''
            if prof:
                vals = ' '.join('%3.0f' % (x - (rp[i] if rp else 0)) for i, x in enumerate(prof))
        else:
            rr, vals = 'no IQ dump', ''
        print('t%-4d up %7s  cp %s | %-46s | %s | frz %s dsch %-5s | %s'
              % (t, dm['up'], dm['cp'], lo, rr, frz, dm['dsch'], vals))


if __name__ == '__main__':
    main()
