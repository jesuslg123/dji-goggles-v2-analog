# Real IQ captures

| File | Source | Conditions |
|---|---|---|
| `link_s0_fad76780.bin` | Same dump and range, 2026‑11‑29 16:40, **linked** to the Vista (`sync 1`, `DlFreq 2549` = 5735 MHz, `DlBw 4`, MCS 22, SINR 11). | **Not time-domain IQ** (see `../README.md`): flat spectrum, nearly constant envelope, bursts every ~4796 samples. Kept as a reference. |
| `vtx1_s2_fad76780.iq` | Same range, dump `s2` of 4, 2026‑11‑29 ~16:58. Vista off, analog VTX on (frequency not noted). The radio stayed on 5735 MHz with `sync 1` frozen (SINR −6, MCS 0). | Filtered time-domain IQ again. Wideband signal bursts (RMS ~450, env 3.85) over noise; **no video periodicity** after FM demodulation. Does not look like the VTX. |
| `vtx_r3_s4_fad76780.iq` | Same range, dump `s4` of 6, 2026‑11‑29 ~17:05. Vista off, VTX on Raceband R3 (5732 MHz nominal). Radio fixed on 5735 MHz (`sync 1` frozen). | Almost only noise (RMS ~137). Narrow, weak line at −0.1543 fs (+5.6 dB over the reference), present in 2 of 6 dumps. Not confirmed as the VTX. |
| `vtx_r3_highpower_s0_fad76780.bin` | Same range, dump `s0` of 6, 2026‑11‑29 16:54. VTX on R3 at normal power, radio fixed on 5735 MHz (`sync 1`, `dschNum 1`, `dschErr 1`). | First 22 KB live but nearly zero (RMS ~2 LSB, filtered noise); the rest **static** and impulsive (env 92). Does not contain the FM. |
| `vtx_off_control_s0_fad76780.iq` | Same range, 2026‑11‑29 ~16:57. Control: the drone (VTX) had run out of battery. Radio on 5735 MHz, `sync 1` frozen. | Whole buffer live, filtered noise at RMS ~31. |
| `vtx_r3_frozen_s0_fad76780.iq` | Same range, 2026‑11‑29 ~16:59. Drone on again, VTX on R3 at normal power. | First ~20 KB live at RMS ~2; from +24 KB, **frozen capture with FM video**: line period 1951.2 samples. Image of the lines: `vtx_r3_frozen_lines.png`. |
| `vtx_a7_s0_fad76780.iq` | Same range, 2026‑11‑29. VTX on **A7 (5745 MHz)**, radio on 5735 MHz (`sync 1` frozen). | Whole buffer live, normal gain (RMS ~140). Narrow line at **+0.252 fs** (+15 dB) and a peak at DC; noise envelope (2.14); no line periodicity; `analog_rx` does not lock. |
| `vtx_f6_s0_fad76780.iq` + `vtx_f6_s0_rfcfg_f8000000.bin` | 2026‑11‑29, VTX on **Fatshark F6 (5840 MHz)**. IQ and RF register dumps together. | Registers: **1920 kHz, bw 0 (1.4 MHz), 5766 MHz, gain −10**. IQ: live stretch at RMS ~3 and the rest frozen Gaussian (env 2.12), no line structure. That state (1.4 MHz, 5766 MHz, gain −10) **also occurs without a VTX** in the P0 baseline. |
| `search_s0_rfcfg_f8000000.bin` | `0xF8000000` region while searching (log frozen on 5735), just before F6. | Registers: 30720 kHz, bw 4, **5839 MHz**, gain 58–60. |
| `nolink_s0_fad76780.iq` | Goggles V2, firmware 10.05.20.64, DIY mode (`dji_wm150pro.json`). Dump `s0` of the `0xFAD40000` region (512 KB), from `0xFAD76780` to the end of the region (`0xFADC0000`). | 2026‑11‑29, no link: the radio was searching for the Vista (`sync 0`, `DlFreq 0`). Receiver noise only. |

Format: interleaved I,Q pairs, int16 little-endian, 75 296 complex samples (301 184 bytes). The sample rate is not measured; see `../README.md`.

Reading it in Python:

```python
import struct
d = open('nolink_s0_fad76780.iq', 'rb').read()
v = struct.unpack('<%dh' % (len(d) // 2), d)
iq = [complex(v[2 * k], v[2 * k + 1]) for k in range(len(v) // 2)]
```


## Baselines and large loops

| Directory / file | What it is |
|---|---|
| `p0.tar.xz.part-aa`, `p0.tar.xz.part-ab` (27.0 + 23.8 MB), **in the GitHub release `v0.1.0`, not in git**; download them into this folder | P0, 2026‑12‑02: 1500 files (176 MiB) from 300 dumps of `FFFC0000`, `F8000000` and `FAD40000` every ~3.15 s with VTX and Vista off (`iqloop.sh 300 2`), xz-compressed. Extract with `cat p0.tar.xz.part-* \| tar -xJ` from this folder: it creates `p0/`, which git ignores |
| [`p0.sha256`](p0.sha256) | SHA‑256 of the 1500 extracted files (`cd p0 && shasum -a 256 -c ../p0.sha256`). The compress → split → extract cycle was checked file by file |
| [`p0_summary.txt`](p0_summary.txt) | Output of `benchsum.py p0 --ref-dir p0`: one line per dump and the noise reference per frequency |
| [`p0b/`](p0b/) | P0b, 2026‑12‑02: 4473 samples of 8 KB from `F8000000` (RF ring) over 180 s (`hoploop.sh 180`): `times.txt`, `slices.bin.gz` (1 MB) and `hopsum.txt` with the summary. `python3 hopsum.py captures/p0b` |
