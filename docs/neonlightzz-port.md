<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Watch and scan ring measurements

Measurements on the Goggles V2 at equal 7.68 Msps FM output. The scan geometry
was compared with the findings from `neonlightzz/goggles-v2-analog-sdr`.

| Per 30 s window | Watch | Scan |
|---|---:|---:|
| SRAM touch time, mean per slot | 201 µs | 103 µs |
| Gap-filled slots | 4,385 | 6,691–7,288 |
| Missed slots | 8 | 1,019–1,514 |
| Edges more than 5 ms apart | 0–1 | 171–192 |

**[C]** These figures came from the kernel module's slot and edge counters.
Scan halves the bytes read from SRAM. Its timing was less regular in these
runs. In separate refresh experiments, a single firmware command took
0.7–1.2 s, and the 200 ms policy ended up issuing commands back to back.
The idle trigger fired zero times over 95 s because slot headers were still
changing even as the ring timing degraded.

**[C, firmware analysis]** Scan entry can clear the watch flag.
**[?]** RF silence during scan has not been verified. This public tree
supports scan geometry in the module build, synthetic follower tests and
offline replay. Normal radio tuning remains silent watch.

```sh
make -C analog timing-test cadence-test
```
