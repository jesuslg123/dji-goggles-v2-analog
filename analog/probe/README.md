# IQ probe: finding where the IQ samples live

Goal: locate in memory the buffer where the digital front end (Rx DFE) leaves the IQ samples. It is unknown **[?]** number 1 in `hal/pigeon_hal.h`.

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## Result (2026‑11‑29, on hardware)

**IQ buffer located at `0xFAD76780`.**

Conditions: Goggles V2, firmware 10.05.20.64, DIY mode (Vista), **no link** (the radio was searching for the Vista: `sync 0`, `DlFreq 0`). Three dumps of the DSP memories with `iq_probe.sh`. The goggles kept working normally: the `ssfn` frame counter kept advancing, no reboots or dropouts.

| Fact | Certainty | Evidence |
|---|---|---|
| Reading the DSP memories with the radio running works and does not disturb it | [C] | 3 dumps of 1.7 MB + 2 of DDR; `ssfn` advancing and continuous uptime |
| There is a live buffer with IQ statistics from `0xFAD76780` to at least `0xFADC0000` (end of the dumped region): 301 184 bytes, 75 296 complex samples | [C] | 100 % changes between dumps; static data just before |
| Format: interleaved I,Q, int16 little-endian, full 16-bit resolution | [C] | all 16 low-nibble values appear equally; I/Q correlation 0.02 |
| It is Gaussian noise (no link): \|z\|⁴/(\|z\|²)² = 2.02, RMS ~137 (−47 dBFS), peak ±614 | [C] | `iq_find`, `iqan.py` |
| It is digitally filtered: flat passband over 62 % of fs, steep skirts, −56 dB rejection | [C] | mean spectrum (256-point FFT) |
| There is a notch at DC (−9 dB at the centre) | [C] | same |
| It is the **Rx DFE output** (after the channel filter), not the raw ADC | [I] | digital filtering + DC notch |
| Direct-conversion (zero-IF) receiver with DC removal | [I] | DC notch |
| A single continuous stream, not two antennas interleaved sample by sample | [I] | lag‑1 correlation = 0.47 (oversampling); equal power on even and odd samples |
| Region 0xFAD40000 is data memory of a DSP (probably an XC4500) | [S] | it is the only region with IQ; which core it belongs to is unknown |
| fs = 30.72 Msps (20 MHz) | [S] | 62 % passband ≈ 19 MHz if fs = 30.72 MHz, consistent with a 20 MHz channel. But 61.44 Msps and 40 MHz would give the same ratio. **Not measured.** |
| The buffer ends at `0xFADC0000` | [?] | that is only the end of the region `sdrs_log` dumps |
| Two antennas in separate blocks | [?] | |
| No IQ in the `sdrs_log` DDR regions | [C] | 2 DDR dumps with no live candidates |

Other small (2–4 KB) live `gauss`-type areas at `0xF8800000`: **[S]** intermediate results of some DSP (FFT, channel estimation). Not studied.

The capture is in [`captures/`](captures/README.md).

### Linked to the Vista (2026‑11‑29 16:40)

Conditions: `sync 1`, `DlFreq 2549` (5735 MHz), `DlBw 4`, MCS 22, SINR 11. Same 3 dumps.

| Fact | Certainty | Evidence |
|---|---|---|
| The `0xFAD76780` buffer is still live, but its content changes nature: spectrum **flat across the whole band** (no filter skirts), nearly constant envelope (env 1.27–1.35), uniform phase, arcsine-shaped I histogram (no QAM clouds) | [C] | `seg.py`/`iqan.py` on `captures/link_s0_fad76780.bin` |
| Periodic structure: strong burst (RMS ~1750, ~1300 samples) every **~4796 samples**, rest RMS ~600 | [C] | envelope autocorrelation |
| **No live window in the dumped regions** has the signature of filtered time-domain IQ (flat band + skirts > 25 dB). Without a link, the same search finds the whole buffer (≈ 55 dB) | [C] | `skirt.py` on the dumps with and without link |
| The buffer is a DSP's working memory reused per phase: time-domain IQ while searching, other data when linked | [I] | the above |
| Without a link it is the capture buffer for the initial link search (ICS, XC4500 #0, section 2.5 of the radio document) | [S] | fits "sync: wrong ics mode" and IQ appearing only without a link |
| When linked, the content is frequency-domain data or sync/pilot sequences | [S] | white spectrum + nearly constant envelope |
| When linked, time-domain IQ goes straight to a hardware accelerator (FFT) or to memory that is not dumped | [S] | |

**Consequence for analog [I]:** when receiving analog, the goggles will have no DJI link, so the radio will be in search mode and, from what was seen, that buffer will hold time-domain IQ. What remains to be known is which frequency it is tuned to during the search **[?]**: it may be hopping channels.

### Vista off, analog VTX on (2026‑11‑29 ~16:58)

Conditions: the VTX frequency was not noted. After switching the Vista off, the radio kept reporting `sync 1` and `DlFreq 2549` (5735 MHz), with SINR −6, MCS 0 and frozen values for over a minute. Four dumps of `0xFAD40000` and `0xF8800000`.

| Fact | Certainty | Evidence |
|---|---|---|
| On losing the Vista, the radio stays on the last frequency (5735 MHz) and the log keeps `sync 1` with frozen values | [C] | logcat for more than 60 s |
| The buffer again holds filtered time-domain IQ (62 % band, 45–64 dB skirts) | [C] | `iqan.py` on the 4 dumps |
| In 2 of the 4 dumps there are wideband signal bursts (~7000 and ~4000 samples, RMS 450–900, env 3.7–3.9) filling almost the whole passband, stronger towards positive frequencies (+13 dB above noise) | [C] | `fmline.py`, burst vs noise spectrum |
| After FM demodulation there is no video line periodicity (autocorrelation ≤ 0.025 between 1500 and 2600 samples) | [C] | `fmline.py` |
| The signal seen is not the VTX (a VTX is continuous with constant envelope) | [I] | the above |
| It is packet traffic, e.g. 5 GHz WiFi (channel 149 = 5745 MHz) | [S] | bursts, irregular envelope, more power above 5735 |
| The VTX was outside the radio's window (≈ 5735 ± 9.5 MHz if fs = 30.72 Msps) | [S] | VTX frequency unknown |

### VTX on R3 (2026‑11‑29 ~17:05)

The first test could not work: the VTX was on **Raceband R7 = 5880 MHz**, 145 MHz above the radio. Second test with the VTX on **R3 = 5732 MHz nominal**, 3 MHz below 5735. Six dumps of `0xFAD40000`.

| Fact | Certainty | Evidence |
|---|---|---|
| The radio was still on `DlFreq 2549` (5735 MHz), `sync 1` frozen | [C] | logcat |
| The 6 dumps are practically noise: RMS 130–145, same as without link and without VTX; spectrum shaped by the filter | [C] | `iqan.py` |
| There is a narrow, weak line at **−0.1543 fs** (+3.3 dB in s1 and +5.6 dB in s4 over s0), absent from the other 4 dumps | [C] | `finepsd.py` (1024-point FFT) |
| A VTX 3 MHz away at normal power should be visible with many dB of margin and in every dump (it transmits continuously) | [I] | |
| The line is the VTX | [S] | If it were: with fs = 30.72 Msps it would be at 5735 − 4.74 = 5730.3 MHz, 1.7 MHz from its nominal frequency (plausible). With a VTX exactly at 5732 MHz, fs would come out at 19.4 Msps, which fits no LTE-like configuration. |
| Possible causes of such a weak signal: VTX in pit mode (minimum power), far away or without antenna; or the line is a spur and the VTX is not visible | [S] | |

Pending (done further below): repeat with the VTX off and then on at normal power.

> **Correction (2026‑12‑02, P0 baseline without VTX or Vista, 300 dumps):** the 1.4 MHz mode at 5766 MHz with gain −10…+10 and the buffer head at rms ~2 appear **on their own** during the search: they take 1.40 s of each 3.07 s cycle (P0b). The rows in this section and the next two that attribute them to the VTX are struck out or corrected. What is specific to the VTX: the buffer **tail** frozen with its video, and `dschNum 1 / dschErr 1` in the log. Details in [`docs/radio-bench.md`](../../docs/radio-bench.md) §6.

### VTX on R3 at normal power (2026‑11‑29 16:54)

| Fact | Certainty | Evidence |
|---|---|---|
| The radio was still on 5735 MHz; the log switches to `dschNum 1, dschErr 1` (it tries to decode something and fails) | [C] | logcat |
| Only the first ~22 KB of the buffer stay live, with filtered noise at RMS ~2 LSB: about **36 dB less** than before (137) | [C] | profile in 2 KB blocks, value histogram |
| The rest of the buffer became **static** (0 % changes in 6 dumps) and very impulsive (env 92): neither FM nor time-domain IQ | [C] | |
| ~~The radio "sees" the VTX: it reacts by lowering the gain a lot and changes state~~ **Corrected 2026‑12‑02:** the buffer head at rms ~2, the 1.4 MHz mode and the low gain also happen without a VTX (P0). What is VTX-specific is the frozen tail and `dschNum 1` | [C] | `docs/radio-bench.md` §6 |
| The VTX's FM is not stored in this buffer in this state | [C] | it appears nowhere in the buffer |
| With a strong signal in the channel, the stock processing changes phase and stops using this buffer as an IQ capture | [S] | |

**Probe conclusion [I]:** the `0xFAD76780` buffer holds time-domain antenna IQ only in some states of the stock firmware. With the VTX present the buffer tail froze instead of refreshing (never in the baseline without VTX), so **it cannot be used to receive analog in real time with the stock firmware**. But, as the next section shows, it did manage to keep a frozen capture with the FM video. Receiving analog will need custom DSP code that controls the capture (the plan in `analog/`). The sample rate is still **[?]**.

### Control with the VTX off and back on (2026‑11‑29 ~16:57–16:59)

The drone with the VTX ran out of battery after the previous test, which allowed a control.

| Fact | Certainty | Evidence |
|---|---|---|
| **VTX off:** the whole buffer live, filtered noise at RMS ~31 (yet another gain level, different from the 137 of the first test) | [C] | 3 dumps |
| **VTX on again (R3, normal power):** the test-3 pattern repeats: first ~20 KB live at RMS ~2 and the rest frozen, `dschNum 1` | [C] | 3 dumps identical in the frozen part |
| The **tail freezing** is tied to the VTX (never in P0); the head at rms ~2 is **not** (it happens without VTX) | [C] | appears twice with the VTX and disappears without it; P0 without VTX: 0 of 299 pairs |
| The frozen part (from `0xFAD76780` + 24 KB, 69 152 samples) contains a strong signal (RMS ~280) whose FM output repeats every **1951.2 samples** on average over 34 lines; autocorrelation 0.42 at that lag. Each period: a slow ramp and a sharp pulse | [C] | `lines.py`, `fmline`-style autocorrelation; image `captures/vtx_r3_frozen_lines.png` |
| It is **the VTX's FM analog video**: line structure with sync pulse | [I] | line period + profile shape + appears only with the VTX |
| **fs ≈ 30.70 MHz** if the video is NTSC (63.556 µs/line); 30.49 MHz if it were PAL. The average over 34 lines has an error of ±0.15 % (±3 samples at the ends) | [C] calculation / [I] NTSC | |
| **fs = 30.72 Msps** (20 MHz, LTE numerology) and the VTX transmits NTSC | [I] | NTSC gives 30.70 MHz (0.07 % difference, within error); PAL is 0.75 % off, outside the error |
| The sync pulse comes out as a **high** frequency (positive peak) after the discriminator: inverted polarity relative to what `analog_rx` assumes, or I/Q swapped (mirrored spectrum) | [S] | discriminator profile; needs confirming with more lines |
| The radio captured that signal when it appeared and then stopped writing that area | [S] | |

### Real capture through the `analog_rx` receiver (2026‑11‑29)

`analog/build/run_capture probe/captures/vtx_r3_frozen_s0_fad76780.iq 24576 {0|1} ntsc`

| Fact | Certainty | Evidence |
|---|---|---|
| The decoder **does not lock** with either polarity (0 lines, no valid levels) | [C] | `run_capture` |
| On each line, only ~9.4 µs have a strong signal (amplitude ~1200) at a fixed frequency **−0.319 fs** (≈ −9.8 MHz if fs = 30.72 Msps), right at the passband edge (±0.31 fs) | [C] | instantaneous frequency and amplitude in 32-sample blocks |
| The rest of the line arrives 30–50 dB weaker: ~40 during active video and ~3 for about 5 µs after the plateau | [C] | same |
| The VTX's FM excursion falls almost entirely **outside the passband** of the radio's channel filter; only blanking gets in, through the edge. That is why syncs and video cannot be recovered from this capture | [I] | FM has constant amplitude; the drop matches the filter skirts |
| The measured line period (1951.2 samples) is still valid: it is set by the plateau, which is in band | [I] | |
| The VTX carrier was about 10 MHz off the radio's centre frequency | [S] | If the radio is at 5735 MHz and the spectrum is not mirrored, blanking would be at ~5725 MHz, 7 MHz below nominal R3. With I/Q swapped it would be at ~5745 MHz. Neither fits cleanly; the radio's real frequency in that state is not verified |

**Lesson [I]:** to receive analog, the radio must be tuned to the centre of the VTX's FM excursion. With the 20 MHz filter (~19 MHz passband), a few MHz of offset already push the syncs out of band.

### Cross-check with analog goggles and the VTX on A8 (2026‑11‑29)

| Fact | Certainty | Evidence |
|---|---|---|
| During the R3 tests, separate analog goggles received the VTX on `CH-R-3 5732M` with a clean colour picture. Drone: BetaFPV Air65 (OSD `AIR65 R`), a few metres away | [C] | user's photo: `captures/vtx_r3_analog_goggles_photo.jpg` |
| With the VTX switched to **A8 (5725 MHz)**, the radio (still on 5735) made a new frozen capture: DC only (peak at DC, the rest −20 dB) and noise, RMS ~18; **no plateau or line periodicity** (autocorrelation 0.06) | [C] | `iqprobe_a8` dumps, `iqan.py` |
| Moving the VTX 7 MHz down took the signal completely out of band | [I] | comparison with R3 |
| The spectrum is **not mirrored** (I/Q not swapped): on R3 blanking was at the lower edge (−9.8 MHz) and moving the VTX down pushed it out on that side | [I] | a single test; needs confirming with A7 |
| The VTX blanking level falls ~6.8 MHz below its nominal frequency (5732 → ~5725.2 MHz) | [S] | if the radio really is at 5735 MHz |
| The analog goggles still show a picture on R3 with the VTX on A8 because there are only 7 MHz between them and FM video occupies 15–20 MHz | [I] | |

### VTX on A7 (5745 MHz)

| Fact | Certainty | Evidence |
|---|---|---|
| The radio returns to normal gain and fills the whole buffer (RMS ~140, as without VTX); no frozen capture | [C] | 3 dumps |
| A narrow line appears at **+0.252 fs** (+15 dB over the no-link reference) and a peak at DC; the rest is noise (env 2.14) | [C] | `finepsd.py`, `iqan.py` |
| No line periodicity after demodulation (≤ 0.05); `run_capture` does not lock with either polarity | [C] | |
| The signal moves to the positive side when the VTX moves up (R3 → A7): **the spectrum is not mirrored** | [I] | R3: feature at −0.319 fs; A8: out at the bottom; A7: feature at +0.252 fs |
| Most of the VTX power is still outside the passband; only a tail gets in | [I] | weak signal against noise despite being a few metres away |
| The features don't fit a fixed offset: −9.8 MHz on R3 and +7.7 MHz on A7 are 17.5 MHz apart, versus 13 MHz between channels. Either they are different levels of the FM signal, or the radio is not exactly at 5735 MHz in this state | [S] | |

**Conclusion of the VTX tests [I]:** with the stock firmware neither the radio's tuning nor its gain can be controlled, and the buffer only keeps captures in some states. No capture has had the VTX's FM inside the passband, so `analog_rx` is still **not validated with a real signal**. What these tests do give:

- **[I]** fs = 30.72 Msps (NTSC line period).
- **[I]** The spectrum is not mirrored.
- **[C]** The buffer is int16 IQ with a ~19 MHz filter.

Moving forward requires controlling the RF synthesiser (tuning exactly to the VTX) and the gain, i.e. the [?] points in `hal/pigeon_hal.h`.

### RF configuration registers at `0xF8000000` (2026‑11‑29)

Searching the dumps for the frequency value (`nf`) turns up, in the `0xF8000000` region, fixed-format records (every 0xD0 bytes) with the RF configuration. Decoder: `rfcfg.py`.

| Fact | Certainty | Evidence |
|---|---|---|
| Just before the records there is a table `1920, 3840, 7680, 15360, 30720, 61440` followed by `7…12`: LTE sample rates per bandwidth (1.4 to 40 MHz) and FFT size exponents (128 to 4096) | [C] values / [I] meaning | dumps with and without link |
| Each record carries `30720`, `61440`, `nf` and a bandwidth index = 4 (matches `DlBw 4`) | [C] | |
| **fs = 30.72 Msps** | [I] high confidence | Two independent proofs: the table (index 4 → 30720 kHz) and the VTX line period (30.70 MHz for NTSC) |
| When linked, `nf = 2549` (5735 MHz) = `DlFreq` from the log | [C] | |
| **While searching, the radio hops frequency**: in the same dump there are records with 5745 MHz (2559) and 5839 MHz (2653) | [C] | no-link dump `s0` |
| After switching the Vista off, the log still showed `DlFreq 2549 sync 1`, but the records said **5839 MHz**: the log was frozen and not the real frequency | [C] | `iqprobe_now` dump, minutes after the VTX tests |
| The R3/A8/A7 tests were done **without knowing the radio's real frequency**; their offsets cannot be interpreted | [I] | the above |
| The `g` field (4 equal values) is the gain index: 60 with noise only, 20–21 linked to the Vista, 58 in a recent record | [I] | |
| The PLL values are not in the dumped regions (search for N/frac for references from 19.2 to 245.76 MHz found nothing but coincidences) | [C] search / [S] interpretation | |

**Consequence:** captures should dump `F8000000` and `FAD40000` together (`REGIONS="F8000000:64 FAD40000:512"`) to know at which frequency and gain each IQ was taken. With the radio spending most of its time on 5839 MHz, a VTX on **Fatshark F6 (5840 MHz)** would fall almost centred.

### VTX on F6 (5840 MHz) with RF registers (2026‑11‑29)

| Fact | Certainty | Evidence |
|---|---|---|
| With the VTX on F6, the RF records change to **1920 kHz, bandwidth index 0 (1.4 MHz), 5766 MHz (nf 2580) and gain −10** on all four paths | [C] | `rfcfg.py` on `vtx_f6_s0_rfcfg_f8000000.bin` |
| The log still showed `DlFreq 2549, sync 1` | [C] | logcat |
| The IQ buffer repeats the "strong signal" pattern: a live stretch at RMS ~3 and the rest frozen; the frozen part is Gaussian noise (env 2.12) with no line structure, neither at 1.92 nor at 30.72 Msps | [C] | `iqan.py`, FM autocorrelation |
| The VTX does not appear in the capture | [C] | |
| ~~With a strong VTX nearby, the radio switches to a 1.4 MHz narrowband mode on another frequency and lowers the gain to minimum~~ **Corrected 2026‑12‑02:** that mode (1920 kHz, 5766 MHz, gain −10…+10) also occurs without a VTX during the search (P0) | [C] | `docs/radio-bench.md` §6 |
| It is a channel-scan or interference-measurement mode | [S] | fits `SCAN_RACING_CHN` and LBT/MGAP in the firmware, unverified |

**Correction (2026‑12‑02):** the mode change is no longer attributed to the VTX; see the box in the previous section.

**Balance [I]:** every time the VTX is strong, the stock firmware changes state (another frequency, another bandwidth, minimum gain) and stops filling the buffer. Blind tests with the VTX are not going to produce a useful capture. The sensible next step is to understand how the R7 sends the frequency, bandwidth and gain configuration to the X1643 (the R7 is ARM and can be disassembled), instead of waiting for the stock firmware to capture by chance.

### Dump loop while losing the link (2026‑11‑29, `iqloop.sh`)

The Vista was on the goggles' "CH3", which turned out to be **5695 MHz** (`DlFreq 2509`), and the VTX on **R2 (5695 MHz)**, the same channel. RF records and IQ buffer dumped every ~3 s for ~3 minutes. The Vista **stayed on**: the link was lost through the VTX's interference. Note: `printf "%02d"` does not work in the goggles' shell; the script numbers the dumps `t100…`.

| Fact | Certainty | Evidence |
|---|---|---|
| With the VTX on the same channel, the DJI link's SINR fell from 11 to −6 | [C] | logcat |
| t100 (linked): 5695 MHz, 20 MHz, gain −36; the buffer holds processed data (flat spectrum, 4800-sample period), no FM | [C] | `rfcfg`-style decode, `iqan.py`, autocorrelation |
| Within ≤ 3 s the radio is no longer on 5695: it goes through the 1.4 MHz mode at 5766 and then hops 5839/5745 for the rest of the loop | [C] | RF records per dump |
| On 5839 MHz a strong signal appears repeatedly (gain ~31, buffer RMS ~1100–1400) with the same processed-data signature (flat spectrum, 4800 period); at gain 60 the buffer is noise (RMS ~116) | [C] | |
| **The Vista was not switched off**: it stayed on for the whole loop. The link loss was caused by the VTX's co-channel interference | [C] | confirmed by the user |
| The strong 5839 MHz signal is the Vista searching for the goggles on the fixed search frequency after losing the link | [I] | Vista on + same signature as the link + 5839 is one of the two fixed frequencies in the code (section 6.5 of the radio document) |
| Both sides (goggles and Vista) find each other again on 5839/5745 after losing the link | [I] | |
| The window after losing the link (≤ 3 s on the previous frequency) is too short and produced no capture of the VTX | [C] | |
| The case with the Vista really off (no other DJI signal on 5839) is still untested | — | |

**Balance [I]:** with the stock firmware, without a link the radio only listens on 5745/5839; with a link or a DJI-like signal it uses the buffer for processed data; and on losing the link it leaves the channel in under 3 s. No stock firmware state continuously leaves time-domain IQ of an arbitrary channel.

### Next experiments

1. ~~Linked to the Vista~~: done (above). It does not confirm the antenna input: when linked, the buffer holds something else.
2. **Vista off and analog VTX on at 5732 MHz (R3) or as close as possible to 5735 MHz**, where the radio stays. Note the exact frequency at a known frequency inside the tuned channel: the position of the peak in the spectrum gives the **real sample rate** and the sign of the frequency (I/Q swapped or not).
3. Read 4 KB past `0xFADC0000` to see where the buffer ends. **Risk [S]:** if the address does not exist, a bus error could reboot the goggles.
4. Denser dumps (buffer only, ~300 KB) to see how it is written: a ring? per subframe blocks?

## Why this method

- A static search for register addresses in the images gives no clean results: on the R7 addresses are built by instructions, and on the DSPs it would mean disassembling CEVA code, for which there are no public tools.
- **[C]** The goggles' kernel has the `fmem` driver, and the stock scripts read physical memory with it (`bin/dump_p1_bw.sh`: `busybox dd if=/dev/fmem … skip=`).
- **[C]** `bin/sdrs_log` already carries a table of DSP memory regions that it dumps with `busybox dd if=/dev/fmem bs=1K skip=<addr/1024> count=<KB>` when a DSP dies ("FATAL: DSP DIED, START MEMORY DUMP!", directory `/blackbox/sdrs_log/dsp_crash`).

So the strategy is empirical: dump those regions while the radio receives, and search on the Mac for the areas that behave like IQ.

## Regions (from `bin/sdrs_log`)

| Address | Size | What it is |
|---|---|---|
| `0xF8000000` | 64 KB | **[S]** internal memory of a DSP (the 0xF8–0xFA range is not in the Linux device tree) |
| `0xF8800000` | 512 KB | **[S]** same |
| `0xF9000000` | 512 KB | **[S]** same |
| `0xFAC52000` | 88 KB | **[S]** same |
| `0xFAD40000` | 512 KB | **[S]** same |
| `0xFFFC0000` | 16 KB | **[C]** shared SRAM: the device tree declares `modem,top_share = <0xfffc1000 0x1000>` |
| `0x0B6DA000` | 5120 KB | **[C]** DDR inside `modem_rsv_region@0` (0x08000000–0x13F00000) |
| `0x118FF000` | 4 KB | **[C]** same |
| `0x11A00000` | 4100 KB | **[C]** same |
| `0x11F00000` | 4096 KB | **[C]** same |

**[S]** The 0xF8–0xFA regions seem to pair with the DDR ones (one per DSP), from the order of the table. Not verified.

## Usage

On the goggles (adb shell, root with wtfos):

```bash
adb push analog/probe/iq_probe.sh /blackbox/iq_probe.sh
```

First test, a single small region, to check that reading a running DSP's memory causes no trouble:

```bash
adb shell 'REGIONS="F8000000:64" sh /blackbox/iq_probe.sh 1'
```

If that goes well: two dumps of the DSP memories (~1.7 MB each), **with the radio receiving**:

```bash
adb shell 'sh /blackbox/iq_probe.sh 2'
```

```bash
adb pull /blackbox/iqprobe
```

On the Mac:

```bash
make -C analog build/iq_find
```

```bash
analog/build/iq_find -s 30720000 iqprobe/s*_dsp_mem_*.bin
```

To include the DDR regions (~15 MB per dump) use `SET=all`.

**Warning [C]:** reading physical address `0x10420000` through `/dev/fmem` rebooted the goggles (2026‑11‑29). Use only the regions in the `sdrs_log` table.

**Caution [S]:** the stock tool only reads the 0xF8–0xFA regions *after* a DSP has died. Reading them with the DSPs running had not been tested: it could cut the link or, at worst, hang the bus until a reboot. The script only reads, never writes.

## Suggested experiments

1. **Goggles linked to the Vista** (OFDM signal): look for live `gauss` areas. That is the normal DJI link IQ.
2. **Goggles without a link** (receiver noise only): also live `gauss`, but with lower RMS. If the RMS changes between 1 and 2, that confirms the buffer is the antenna input.
3. **Analog VTX on nearby, on a frequency the goggles are tuned to** (for example, with the low-band mod): look for live `const-env`, which is analog FM. The `freq` column gives the mean carrier offset.
4. Repeat with the VTX on another frequency within the channel and see whether `freq` moves accordingly. That also confirms the sample rate.

## What `iq_find` detects

It reads each window (2048 bytes by default) as 16-bit I,Q pairs (`-f s8` for 8 bits) and requires it to be plausible as IQ:

- Mean close to zero.
- Balanced I/Q power.
- Low I/Q correlation.
- Few zeros.
- RMS level from 8 to 12 000.

If it passes, it is classified:

| Class | Criterion | What it usually is |
|---|---|---|
| `gauss` | \|z\|⁴/(\|z\|²)² ≈ 2 | DJI link OFDM or receiver noise |
| `const-env` | ≈ 1 | analog FM, tone |
| `tone-table` | constant envelope with perfectly regular phase step | FFT twiddles, oscillator tables (static). If it shows up live, it is a real tone. |

With two or more dumps, only areas that change between dumps ("live") are listed. `-a` also lists static ones.

## Validation

- **[C] (measured)** `make probe-test` uses a synthetic region with random code, zeros, an integer table, FFT twiddles and a static Gaussian block as decoys, plus two live buffers (OFDM and FM). It finds both live ones, marks the decoys as static and gives no false positives.
- **[C] (measured)** Run over the real images `cp_X164a/X450a/X451a/RFNVa.bin` (real code and tables, no IQ): 0 candidates. In `cp_RTOSa.bin` and `cp_RTOS.bin` (ARM) there are 2 to 10 isolated windows of high-entropy code classified as `gauss`. They are static, so with two dumps they are not listed.
- **[C]** Tested on real dumps: see "Result".
