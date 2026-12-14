# The radio for the test bench (receive only)

What can be observed of the Goggles V2 radio with what is already in the repo and in the stock firmware, and what a test bench would have to establish. Architecture details in [radio-rx-chain.md](radio-rx-chain.md); overall status in [analog-status.md](analog-status.md).

Tags: **[C]** confirmed (binary, stock script or hardware), **[I]** inferred, **[S]** assumed, **[?]** unknown.

**Scope:** observe. No AMT, no transmit functions (`forse_tx`), no touching the RF configuration. Only the memory regions DJI's own tool (`sdrs_log`) already uses are read; reading physical address `0x10420000` reboots the goggles.

## 1. Identity of the radio

| Item | Value | Certainty |
|---|---|---|
| Loaded firmware | `cp.img` V01.07, identical in the `cp` and `cp_2` partitions ([firmware-reference](firmware-reference.md)) | [C] |
| DIY-mode code | R7 (RTA7) `Jul 3 2020 17:23:21`, DSP `Jul 3 2020 16:57:48` | [C] dump of `0xFFFC1000` |
| Versions | `modemarm 01.00.01.134`, `modemdsp 01.00.01.125` | [C] |
| Chain | LTE-style PHY: R7 (control), X1643 (RF), 2 × XC4500 (sync, FFT, demodulation) | [C] strings / [I] split of work |
| IQ after the digital front end | int16 I/Q, 30.72 Msps, ~19 MHz channel filter, notch at DC, spectrum not mirrored | [C] format and filter / [I] fs |
| Reported mode | `0x1130 = 2` ("cp gnd mode" according to `modem_info.sh`), also on the goggles | [C] |

## 2. What can be read (all read-only)

| Observable | How | What it gives | Certainty |
|---|---|---|---|
| **CP status words**, `0xFFFC1000`–`0xFFFC11FF` (inside the safe region `FFFC0000:16`) | `modem_info.sh cps` (stock script, see note) or `iq_probe.sh` with `REGIONS="FFFC0000:16"` | State at `0x111D`: 0 not working, 1 pairing, 2 normal, 3 lost, 4 ARM error, 5 DSP error, 6 AMT, 7 search, 8 random access. Counter `0x111E`. Mode `0x1130`. Ready `0x1117` (= 0x55). Versions and build dates | [C] script and dumps |
| **RF registers**, `0xF8000000` | `analog/probe/rfcfg.py` on a dump of `F8000000:64` | `nf` (MHz = nf + 3186), bandwidth index, sample rate, 4 gain indices, live | [C] |
| **Link statistics** | `adb logcat -d \| grep "V5 fSINR"` (emitted by `dji_hdvt_gnd` / `dji_hg_wm150`) | `fSINR`, `DlMCS`, `DlTpt`, `DlFreq`, `DlBw`, `dschNum`, `dschErr`, `Noise0/1`, `RSSI0/1`, `RSRP0/1`, `sync`, `errRemain`, `dist`, `h`, `ssfn` | [C] |
| **Per-channel strength report** | Requested by the UI with `subscribe_signal_strength` (strings in `dji_hdvt_gnd` and `libapp_util.so`: "push sdr signal strength report to EW, num %d: %d, %d, %d, %d, %d, %d, %d, %d") | 8 values per sweep, one per channel, while the channel menu is active | [C] strings; [?] works without a link; [?] units |
| **IQ buffer**, `0xFAD76780` | `iq_probe.sh`, `iqan.py`, `finepsd.py` | time-domain IQ, only in some states (no link and no strong signal) | [C] |

Notes:

- The log's `DlFreq` **stays frozen** after the link is lost (it kept saying 5735 MHz with the radio at 5839 MHz). For the real frequency use the RF registers **[C]**.
- `modem_info.sh cps` also reads `0x0B52A018` (run time), which is not among the regions we have dumped ourselves. It is normal use of the stock script, but we have not run it on this unit. To stay within what is already verified, prefer the `FFFC0000:16` dump or `devmem` of `0xFFFC111C`–`0xFFFC111E`.
- `modem_info.sh` subcommands that **act** on the modem and must not be used on the bench: `pair`, `auto`, `reboot`, `reverse`. `get`/`set`/`bridge` read sysfs nodes whose content we have not looked at **[?]**.

## 3. What the radio does in each scenario (measured)

| Scenario | CP state (`0x111D`) | RF registers | Log |
|---|---|---|---|
| **No link** (searching) | `0x00` "not working" in the 300 dumps of P0 (943 s) and in P1; counter `0x111E` **+2.00/s**; never `7` | **fixed 3.07 s cycle** (P0b): 5 hops of 0.33 s between **5745 and 5839 MHz** (20 MHz, gain 60; the AGC drops to 37–59 at times) + **1.40 s at 5766 MHz in 1.4 MHz** | `sync 0`, `DlFreq 0`, `dschNum 0` |
| **With link** (5735 MHz, MCS 22) | `0x02` "normal"; counter `0xd8`, `0xd8`, `0xd9` | 5735 MHz, 20 MHz, gain 20–21 | `sync 1`, SINR 11, `RSSI0 − Noise0 = 12` |
| **Link lost** | not dumped | leaves the channel within ≤ 3 s and goes back to hopping 5839 / 5745 | `DlFreq` frozen |
| **Strong analog VTX nearby** (R3, F6; tests of 29‑11) | not dumped | **frozen buffer tail** with the VTX's video inside. The head at rms ~2 and the 1.4 MHz mode (5766 MHz, gain −10) **also appear without a VTX** (P0), so they are not its effect | `dschNum 1`, `dschErr 1` (never in P0: 0 of 3000 lines), SINR −6 |

The "with link" and "link lost" states come from the dumps of 29‑11 (RF registers and log; `FFFC0000` only in the "with link" one); "no link" comes from P0/P1 (2026‑12‑02). Search frequencies fixed in the R7 code: 5839 and 5745 MHz **[C]** ([radio-rx-chain.md](radio-rx-chain.md) §6.5). The 1.4 MHz phase at 5766 MHz is **not** in that code as a fixed frequency we know of **[?]**.

## 4. What the stock "RF test" is

- `test_rf.sh` **does not measure RF**: it reads the `seq` counter of `modem_info.sh cps` twice, 1 s apart, and reports "pass" if it changed **[C]**. `aging_test.sh` runs it as the "cp state" case every ~10 s for 2 h **[C]**.
- **[C] (P1, 2026‑12‑02)** Counter `0x111E` is a **heartbeat**: without a link it rises 2.01 times per second, regularly (86 intervals between 0.41 and 0.63 s, no jumps, 300 reads in 43 s), while `cp_report` stays at `0x00`. So the stock test (two reads 1 s apart) **passes** without a link. This corrects an earlier inference that said the opposite: the "fixed" `0x8e` of three consecutive dumps was only because they were taken within half a second.
- `modem_info.sh boot` expects `0xBBEE3388` / `0x00003344` at `0x1120` / `0x1124`, which are **0** in our dumps, so it would say "ignormal boot" even when the radio works **[C]**. Do not use it as a criterion.

## 5. What the bench has to establish

1. **Units and calibration of `RSSI`/`Noise`/`RSRP`.** With a link, `RSSI0 − Noise0 = 12` versus `fSINR 11`, which suggests ~1 dB per unit **[I]**. But the absolute values (−1835, −1847) and the jump to −8689 at gain 60 have no interpretation **[?]**. It needs a known absolute power source: **with a single VTX it cannot be done**.
2. **Gain ↔ input power.** Index 20–21 with a link, 60 with noise only, −10 in narrow mode **[C]**. The curve in absolute dB needs a calibrated source; the **relative** one can be obtained from the VTX's power steps (test P2).
3. **Passband and real offset.** ~19 MHz filter without a link **[C]**. Where a signal falls relative to the nominal frequency **[?]**: measured by moving the VTX across its channels (test P3).
4. **5745/5839 hopping:** solved (P0b): 5 hops of 0.334 s per 3.069 s cycle, alternating, with 1.40 s at 5766 MHz in narrow mode between every 5 hops **[C]**. Still unknown what decides it and whether it changes with state **[?]**.
5. **CP state during the search:** solved, it is `0x00` all the time and never `7` **[C]** (P0). `cp_report` is no use for detecting the search.
6. **Counter `0x111E`:** solved without a link, it is a ~2 Hz heartbeat **[C]** (P1). Still to see whether it behaves the same with a link.
7. **Per-channel strength report:** whether it works without a link and what scale it uses **[?]**.
8. **Which RF configuration is active in each capture.** The `F8000000` registers are a ring of up to 10 configurations per hop. In P0 the ring was uniform (a single configuration repeated) in 257 of 300 dumps, and there it identifies the frequency **[C]**; the other 43 are AGC steps at 20 MHz. But 8 of the 203 uniform dumps at 20 MHz and gain 60 have the buffer head more than 20 dB below its reference, i.e. registers and buffer are not always in sync **[C]**. With a non-uniform ring, or with signals nearby, deduce the frequency from the signal's position.

**IQ buffer classifier [C].** `benchsum.py` compares the spectrum of the first 16 KB of the buffer with a noise-only dump. In 45 dumps from the link-loss loop, three classes came out with no overlap:

| Class | Edge bands over noise | RMS | What it is |
|---|---|---|---|
| Front-end samples | −1 to +8 dB | 22–119 | The channel filter's skirts are visible |
| Processed data | +70 to +74 dB | 988–1484 | Flat spectrum with no skirts (the Vista searching, or a link) |
| Narrow mode (1.4 MHz) | ≈ 0 dB, centre −35 dB | 3 | 1.4 MHz mode (1920 kHz in the registers) |

Only the first class is useful for measuring the VTX.

## 6. Results of the baseline (P0) and the heartbeat (P1), 2026‑12‑02

Conditions: goggles freshly booted (uptime 240 s at the start of P0), **VTX and Vista off**, goggles still. **P0**: 300 dumps every ~3.15 s (943 s) of `FFFC0000`, `F8000000` and `FAD40000` (one unexplained 19.5 s gap between dumps 355 and 356). **P1**: 300 reads of `0xFFFC111E` at ~7 Hz for 43 s. The raw dumps (176 MiB) are published compressed as a release asset (`p0.tar.xz.part-*`, 51 MB; how to fetch and extract them in [`captures/README.md`](../analog/probe/captures/README.md)); extracted, they live in `captures/p0/`, which git ignores. The per-frequency summary is in [`captures/p0_summary.txt`](../analog/probe/captures/p0_summary.txt) (`benchsum.py captures/p0 --ref-dir captures/p0`).

| Fact | Certainty |
|---|---|
| **Heartbeat:** `0x111E` rises at **2.00/s** regularly: 1886 ticks in 943 s (P0) and 2.01/s in 43 s (P1), intervals between 0.41 and 0.63 s, no jumps | [C] |
| `cp_report` (`0x111D`) is `0x00` and the mode `2` in **all 300 dumps** and in the 300 reads of P1; **never `7`** ("search") even though the radio hops frequency | [C] |
| In the first ~225 dumps the frequency **alternates 5745 / 5839 MHz** in almost every dump (204 of 225 runs of 1 dump). **It is a sampling effect**: the radio changes frequency every 0.33 s (P0b) | [C] observation and cause |
| From dump 326 onwards there are runs of 17, 9 and 9 dumps (54, 29 and 29 s; 36 of 300 in total) at **5766 MHz in 1.4 MHz mode**, with gain index −10, −5, −4 and +10 and the buffer head at rms ~2. With no VTX or Vista. **Also aliasing:** that state is 46 % of each search cycle (P0b) and the P0 loop, with a period of ~3.05–3.07 s (almost the cycle's), sampled it at an almost fixed phase with a slow beat | [C] |
| So the 1.4 MHz mode, those gain indices and the head at rms ~2 are part of the **normal search cycle**, not a reaction to a VTX; and no "phase change" at ~935 s is needed: **a single periodic schedule explains 88.7 % of the 300 dumps** (92.9 % before dump 326 and 75.7 % after) | [C] |
| The buffer **tail** (from +24 KB) is **never frozen** in the baseline: 0 of 299 consecutive pairs with equal blocks; in the 1.4 MHz phases it has normal noise (rms 94–109) with no video line structure. In the VTX tests (R3, F6) it was frozen and held its video. **The freezing is specific to the VTX's presence** | [C] |
| `dschNum 1`, `dschErr 1` **never** appears in the baseline (0 of 3000 statistics lines: all `dschNum 0, dschErr 0, sync 0, DlFreq 0, fSINR 0`); it did appear with the VTX on | [C] |
| Uniform RF ring in 257 of 300 dumps; the 43 non-uniform ones are AGC steps at 20 MHz (22 different indices between −10 and 60) | [C] |
| **Reference noise** (20 MHz, gain 60, uniform ring): **5745 MHz → median rms 93.5** (101 of 104 usable dumps); **5839 MHz → 132.9** (90 of 93). At 5839 there is **3.0 dB more** with the same gain index | [C] |
| Cause of those 3 dB: different gain per band, ambient 5.8 GHz noise, or both | [?] |
| **Repeatability:** each central band of the profile fluctuates **±0.4–0.8 dB** (σ) around its reference; the edge ones ±1.6–4 dB. An excess ≥ 2–3 dB in the central bands is detectable | [C] |
| **Ambient events** (rms above the reference): at 5745 MHz **+5.3 dB** (dump 178); at 5839 MHz **+8.1, +14.1 and +15.6 dB** (dumps 133, 199, 209); about 3 % of the dumps. They are external 5.8 GHz emitters | [C] level / [S] origin |
| Registers and buffer are not always in sync: 8 of 203 uniform dumps at 20 MHz and gain 60 have the head at −34…−38 dB | [C] |


**P0b: the search cycle** (4473 samples in 180 s, ~25 Hz, ±40 ms resolution; `hoploop.sh` + `hopsum.py`; data in [`captures/p0b/`](../analog/probe/captures/p0b/)):

| Fact | Certainty |
|---|---|
| Each cycle lasts **3.069 s** (σ 24 ms, 59 narrow phases): **1.40 s at 5766 MHz in 1.4 MHz mode** (1.36–1.45 s) and **5 hops of 0.334 s** (σ 26 ms; 0.25–0.41 s) between 5745 and 5839 MHz | [C] |
| **Always 5 hops** between two narrow phases (58 of 58), and the alternation **continues through the narrow phase** (5839 → 5766 → 5745 and 5745 → 5766 → 5839, 29 times each). The full pattern repeats every 2 cycles = 6.14 s | [C] |
| Time share per cycle: 5766 MHz ≈ 46 %; 5745 MHz and 5839 MHz ≈ 27 % each | [I] computed |
| The period fitted in P0 (3.068 s) matches the one measured in P0b (3.069 s), taken ~35 min apart: the schedule did not change | [C] |
| Uniform RF ring in 4390 of 4473 samples (98 %) | [C] |
| What decides these frequencies and when the radio switches to link mode | [?] |

**What this corrects from earlier writing:**

- "With a strong VTX nearby the radio switches to 1.4 MHz / 5766 MHz / gain −10 mode and stops capturing" (probe README, radio-rx-chain §6.4): that mode happens on its own. What is specific to the VTX is the **frozen tail** and `dschNum 1`.
- "With the counter fixed at `0x8e`, the stock test would fail without a link": false; it is a 2/s heartbeat (§4).
- "Without a link the radio hops between 5745 and 5839": incomplete; the cycle includes 1.40 s at 5766 MHz in 1.4 MHz (§6, P0b).
- "The 5766 MHz phases start at ~935 s" (previous version of this section): it was aliasing between P0's dump loop and the 3.07 s cycle; that phase is in every cycle.


## 7. Bench with a single analog VTX (receive only)

**What a VTX gives:** **frequency** steps (its channel table, nominal; the VTX's real error is **[?]**, probably a few MHz), **relative** power steps (its levels: 25 → 200 mW is 9 dB if the real output follows the table, **[S]**) and **distance** (doubling it ≈ −6 dB in free space; indoors there is multipath, **[S]**). **What it does not give:** absolute level. Measurements will be relative.

**Common setup:** goggles in normal mode, **Vista off** (except P4), VTX on a fixed drone at 1–2 m with the same antenna orientation in every test, **never power the VTX without an antenna**. Change channel and power from the Betaflight OSD, as in normal use. **Careful:** the 1.4 MHz mode takes 46 % of each search cycle (1.40 s of 3.07 s) and leaves the buffer head at rms ~2, so ~46 % of the dumps will land in it and must be discarded (`benchsum.py` marks them). **Do not sample with a fixed period close to 3.07 s**: P0's loop did and locked in phase; `iqloop.sh` now adds a random 0–1 s to each period. Take ≥ 20 dumps per step and work with the median, also discarding the ambient events.

| Test | VTX | What is done | What it gives |
|---|---|---|---|
| **P0. Baseline** | off | `iqloop.sh 300 2` (~15 min: each step takes ~3.15 s) | **Done** (§6): noise reference per frequency, search rhythm, CP state |
| **P0b. Hop rhythm** | off | `hoploop.sh 180` (8 KB of `F8000000` at ~25 Hz, 3 min) | **Done** (§6): 3.069 s cycle |
| **P1. Heartbeat** | off (and with the Vista linked if possible) | read `0x111E` at 10 Hz for 30 s | Whether the counter is a heartbeat and whether the stock test would fail without a link. **Done without a link:** 2.01/s heartbeat, the test passes |
| **P2. Threshold and relative gain** | channel closest to a search frequency (F6 5840 for 5839, A7 5745 for 5745) | raise the power step by step from the minimum; at each step `iqloop.sh 20 2` | At which step the frozen tail appears, or `dschNum`/gain/class change (narrow mode is **not** a usable sign: it happens on its own); whether the spectral excess grows ~ like the power steps (**relative linearity**) |
| **P3. Passband** | with a power **below** the P2 threshold | sweep the channels within ±20 MHz of each search frequency; `iqloop.sh 10 2` on each | Shape of the filter (how much it drops towards ±9.5 MHz), and where the signal falls versus the nominal frequency |
| **P4. Interferer (optional)** | on the linked Vista's channel | raise the power step by step with the Vista linked and still; `iqloop.sh 10 2` | `fSINR`, `DlMCS` and `dschErr` versus the power step |

Standard channels near each search frequency (A/B/F/R tables, nominal MHz):

- Around **5745**: 5725 (A8), 5732 (R3), 5733 (B1), 5740 (F1), **5745 (A7)**, 5752 (B2), 5760 (F2), 5765 (A6), 5769 (R4), 5771 (B3).
- Around **5839**: 5820 (F5), 5825 (A3), 5828 (B6), **5840 (F6)**, 5843 (R6), 5845 (A2), 5847 (B7), 5860 (F7).

To know which search frequency a capture belongs to, use the position of the excess in `benchsum.py` (a channel at +7 MHz from 5745 falls in band 11; beyond ±11 MHz the filter rejects ≥ 55 dB and it is no longer visible, **[C]** from the noise spectrum), not the registers (§5.8).

Commands (replace `SERIAL` with the goggles' serial; there is another ADB device):

```bash
adb -s SERIAL push analog/probe/iqloop.sh /blackbox/iqloop.sh
```

```bash
adb -s SERIAL shell 'sh /blackbox/iqloop.sh 20 2 /blackbox/iq_p2_step3'
```

```bash
adb -s SERIAL pull /blackbox/iq_p2_step3 analog/probe/captures/p2_step3
```

```bash
python3 analog/probe/benchsum.py analog/probe/captures/p2_step3 --ref analog/probe/captures/p0/t100_FAD40000.bin
```

Heartbeat (P1), with the counter summary:

```bash
adb -s SERIAL shell 'i=0; while [ $i -lt 300 ]; do busybox devmem 0xFFFC111E 8; usleep 100000; i=$((i+1)); done' | tr -d '\r' | sort | uniq -c
```

Each iteration dumps ~0.6 MB and takes ~2.5 s, so a 20-iteration step is ~50 s and 12 MB. Delete the `/blackbox` directories at the end of each test.

## 7b. Results of P2 (VTX on A7 = 5745 MHz, antenna fitted, 2026‑12‑02)

One VTX, drone fixed a few centimetres/metres from the goggles (distance not measured). Each step: `iqloop.sh 20 2`, summarised with `benchsum.py --ref-dir captures/p0`. The raw captures stay local (git-ignored); only what was measured is here.

| Step | VTX | Dumps | What is seen |
|---|---|---|---|
| s0 | off (after reboot) | 20 | 10 narrow mode, 10 front end at +0.2 dB (max 0.3) from the reference; frozen tail 0 %; dsch 0/0 **[C]** |
| s1 | A7, "minimum" (mW **not measured**) | 20 | 7 narrow mode (1.4 MHz, same as without VTX), 6 at 5839 MHz, 7 at 5745 MHz **[C]** |

Step s1, at 5745 MHz (the VTX's channel), 20 MHz **[C]**:
- 5 of 7 dumps come out with gain index −40…−45 (in s0 and P0 it was always 60) and head rms 2 (−31…−36 dB versus the reference) in the 12 central bands; the 4 edge bands stay at ≈ −1 dB.
- 2 of 7 have a mixed ring: g −2/−26 (rms 138, +3.4 dB, a +6…+10 dB hump in bands 6–9, i.e. ≈ −3…+5 MHz from the centre) and g −25/+5 (rms 8). That is, the AGC moves within the 10-register ring.
- Frozen tail 0 % and `dschNum/dschErr` 0/0 in all: **the "VTX-specific" signs from P0 (frozen tail, dsch 1/1) did not appear at minimum power**.

At 5839 MHz **[C]**: 5 of 6 dumps at +0.3…+0.6 dB from the reference (normal). t103 (rms 1779, +22.5 dB, a +22…+31 dB hump in bands 6–10, a narrow peak at +0.57 MHz from the centre) is larger than any baseline burst (+16 dB max). **[?]** the VTX is 94 MHz away from that LO, so it is most likely an ambient or spurious carrier; not determined.

Reading **[I]** (not verified): with the VTX at that distance and minimum power, the signal already exceeds the front end's AGC range (the gain drops ~100 index points) and stops delivering a "flat noise" spectrum in the centre; the useful step for measuring the gain↔power relationship is not to keep raising power, but to move the VTX further away or try neighbouring channels (P3). The gain index's units are still unknown **[?]**.

Step s2 (same VTX, A7, minimum power, **further away**, distance not measured) **[C]**: 20 dumps, 8 at 5745 MHz of which 6 complete with the ring at g16–21 (one g17/g20, one g21/g18); the rest, 8 in narrow mode and 6 at 5839 MHz normal (+0.1…+0.4 dB). At 5745 MHz the gain index rises from −40…−45 (close) to +16…+21 (far) and again there is no frozen tail or dsch (0 %, 0/0). The centre is still 22–28 dB below the reference and the hump (bands 6–9, up to +16…+21 dB) is clearly visible in 5 of 6 complete dumps; head rms goes to 200–385. **[I]** The gain index grows as the signal drops (≈ 60 points between the two distances), consistent with an AGC; its unit (dB?) and the ratio of real distances are still unmeasured **[?]**.

Step s3 (further still, distance not measured) **[C]**: 20 dumps; 4 at 5745 MHz, with g21–27 (s2: 16–21; s1: −45…−40); 4 at 5839 MHz normal (+0.2…+0.3 dB); 12 in narrow mode. Hump just as clear (bands 6–9, +14…+18 dB); the centre still 18–24 dB below the reference and the edges rise to +5…+12 dB (the gain now amplifies the noise floor). No frozen tail or dsch (0 %, 0/0). Gain series at 5745 MHz with increasing distance: −45…−40 → 16…21 → 21…27 **[C]**; the gain rises but flattens, and with the distances unmeasured no gain↔power curve can be derived **[?]**. One narrow-mode dump (t118) showed +12 dB in the centre with rms 7, unlike the others; cause not determined **[?]**.

Step s4 (VTX on **F1 = 5740 MHz**, same minimum power, same far distance as s3; the goggles had **rebooted** between s3 and s4, uptime 103 s at the start, cause unknown **[?]**) **[C]**: 20 dumps; 12 in narrow mode, 5 at 5745 MHz, 3 at 5839 MHz. With the VTX on F1, the signal appears **shifted to the left of the centre**, exactly where it should: t116 (g44, rms 835, +19 dB) has a narrow peak in bands 3–4 (+16 and +29 dB) and the rest of the spectrum flat (≈ −2 dB); a 1024-point spectrum places it at −6.3 MHz from the LO (5738.7 MHz) and in t107 (g31/21) at −4.9 MHz (5740.1 MHz). The absolute frequencies match 5740 MHz to ±1.3 MHz. **Confirmed: the offset relative to the LO and the bands' frequency axis are correct** (nf = MHz − 3186 for the LO + position within the IQ). Other 5745 MHz dumps: g22–47 with the centre 18–22 dB down (t101, t118) and rms 8–53; at 5839 MHz the baseline-style bursts (−9.5…−3.5 dB in t100/t106/t115 with gain 43–60 and high bands −26 dB) are new compared with the baseline **[?]** (possibly an effect of the signal on a channel 100 MHz from the LO, or ambient noise). Frozen tail 0 %, dsch 0/0 in all 20 dumps.

## 8. Rules

- Only read the `sdrs_log` regions (`F8000000`, `F8800000`, `F9000000`, `FAC52000`, `FAD40000`, `FFFC0000`, and the DDR ones `0B6DA000`, `118FF000`, `11A00000`, `11F00000`).
- Do not read `0x10420000` (reboots the goggles).
- No AMT, no `forse_tx`, no `pair`/`reboot`/`reverse`/`auto`.
- Dumps on the goggles are deleted from `/blackbox` when finished.
