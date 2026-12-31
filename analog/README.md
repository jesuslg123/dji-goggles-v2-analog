# analog_rx: analog video receiver for the Pigeon's CEVA DSPs

Experimental firmware to receive analog FPV video (FM, 5.8 GHz) with the Goggles V2's internal radio instead of DJI's digital link. It uses the same certainty notation as [docs/radio-rx-chain.md](../docs/radio-rx-chain.md): **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

> **Important update (2026‑12‑08 session):** see [../docs/session-2026-12-08-findings-and-architecture.md](../docs/session-2026-12-08-findings-and-architecture.md). Several `[?]` unknowns were resolved and critical corrections were found before taking this code to hardware:
> 1. **`ANALOG_MAILBOX_BASE = 0x11F00000` must NOT be used:** `cp_X451a.bin` has its `.data` section at `0x11F84E40..0x11FC4340` **[C]**; a `0xCD000`-byte mailbox at `0x11F00000` corrupts it. Move it to `0x0B6DA000`.
> 2. **1:1 mapping and IQ ring size:** confirmed **[C]** that the DSPs see `0xFAD76780` and DDR at the same physical addresses as Linux (`cp_X164a.bin` loads at `0xFAC62000`), and that the SRAM spans `0xFAB00000..0xFAF00000` (4 MB). Check whether the real ring is `307 200` B (`76 800` samples = exactly 2.5 ms) instead of the `sdrs_log` cut at `0xFADC0000` (`301 184` B).
> 3. **RX-only tuning without AMT, and hot execution in RAM:** Broadcast mode (`SILENT_IND=1` + `nf` via `/dev/dmi_msg_local_cmd`) fixes any channel between 5270 and 5924 MHz with TX off **[C]**, and `DATA_WRITE_REQ` (`cmd_set=3, cmd_id=7`) writes anywhere in the Cortex‑R7 RAM (`0x10039300`) and the DSPs **[C]**. This allows a **Thin‑DSP / R7 + Linux ARM NEON** architecture in volatile RAM, with no CEVA compiler and without touching `cp.img`.
> 4. **Pending changes in `analog_rx` for real FPV flight (low latency):** (a) tune the LO to `f_VTX − 2 MHz` + complex translation and an IQ low-pass ÷2 *before* `fast_atan2` (avoids the DC notch and *FM clicks* at the ±9.6 MHz edges, and saves 50 % of the `atan2` CPU); (b) in `cvbs_decoder`, emit per field/line (<5 ms) and accept **non-interlaced 240p/288p** FPV CMOS cameras (the current `good_fields == 3` requirement discards 100 % of their frames and triggers `auto_polarity` every 150 ms).

## Status

| Part | Status |
|---|---|
| Signal processing (`src/`) | Written and **tested on the Mac** with a synthetic signal (see "Tests"). |
| Hardware layer (`hal/pigeon_hal.h`) | Interface defined. Each function notes what is known and what is missing. |
| Image output (`view/`) | **Tested on hardware**: a mod inside the UI shows on the goggles a frame decoded by `analog_rx`. |
| Chip implementation (`hal/pigeon_hal.c`) | **Deliberately not written**: it stops with `#error`. Addresses and formats we don't know ([?]) are missing; filling them in blindly would poke random registers. |
| CEVA build | Not done. Needs CEVA's toolchain, which is not public. |
| Hardware test | None. |

The project owner handles the hardware side (image loading and signing). This code does not cover that.

## Processing chain

```
IQ Q15 (30.72 Msps)  ->  FM discriminator (CORDIC)  ->  5 MHz low-pass FIR + ÷2 decimation
                     ->  CVBS decoder (15.36 Msps)  ->  720×576 8-bit luma frame
```

| Block | File | What it does |
|---|---|---|
| FM discriminator | `src/fm_demod.c` | `arg(z[n]·conj(z[n−1]))` with a 15-iteration integer CORDIC. The output is proportional to the instantaneous frequency. A carrier offset only adds a DC level, which the decoder absorbs. |
| Low-pass + decimation | `src/fir_decim.c`, `src/fir_taps_default.h` | 47-coefficient Q15 FIR (Hamming, 5 MHz cutoff), exact DC gain = 1. Removes out-of-band noise and the 6.5 MHz audio subcarrier. Coefficients are regenerated with `tools/gen_taps.py`. |
| CVBS decoder | `src/cvbs_decoder.c` | Sync detector with adaptive levels (sync tip and black level measured on every line), windowed horizontal flywheel (ignores equalising pulses and noise, coasts through dropouts), vertical sync from broad pulses, field parity from the phase of the first broad pulse, and validation of each field's length before delivering a frame. |
| Integration | `src/analog_rx.c`, `include/analog_rx.h` | Chains the three blocks; processes blocks of up to 4096 samples. |
| DSP loop | `hal/dsp_main.c` | Tunes and processes IQ blocks forever. Target only. |

Design constraints meant for the DSP: integers only (no FPU, no `libm`), no dynamic memory, 32-bit counters with wrap-tolerant arithmetic.

## Tests

```bash
make test
```

The test bench (`test/`) generates a test card, turns it into **PAL (BT.470) or NTSC (SMPTE 170M)** composite video with sync and interlacing, FM-modulates it with noise, carrier offset and an audio subcarrier, and runs it through the whole pipeline. Frames are written to `build/*.pgm`. The card includes a band of one-line-high stripes: if the fields were swapped, the stripes would invert.

### Testing the kernel module without goggles

`make test` also runs `test_kmod_sim`. It sends a synthetic VTX through a model of the radio (three 1 ms slots, with the measured 3 ms pauses and the three AGC levels) and into **the module's own code**: `kmod/fm_slot.h` and `kmod/analog_neon.c`. The result goes through the CVBS decoder, and the test checks timing, gaps, lock and picture quality. Run it alone with `make kmod-sim-test`.

| Build | Picture PSNR, strong signal | Weakest AGC level |
|---|---|---|
| `FM_DECIM=3` (10.24 Msps) | 25.5 dB | 21.3 dB |
| `FM_DECIM=4` (7.68 Msps) | 34.2 dB | 29.1 dB |

**[C, host]** These compare builds of this model only. Why `/3` scores lower has not been investigated **[?]**.

To look at the picture a build would produce:

```bash
make build/test_kmod_sim_w4 build/fm_offline
```

```bash
./build/test_kmod_sim_w4 --dump build/sim.raw ntsc 2
```

```bash
./build/fm_offline build/sim.raw 7680000 ntsc build/sim
```

What it does **not** cover: CPU time, the ARM SIMD instructions (the host runs the portable C path), the thread that follows the ring, colour quality, and the scalar module of `build.sh --scalar-5m12`, which has its own demodulator.

Results on the Mac (Apple M4):

| Test | Result |
|---|---|
| CORDIC vs `atan2` | max error 4 LSB (0.022°) |
| Table `atan2` (the one the pipeline uses) | max error 9 LSB (0.05°) |
| 2.5 MHz tone | measured 2500.3 kHz |
| FIR, DC gain | exact |
| Clean PAL (C/N 40 dB) | PSNR 38.0 dB |
| Noisy PAL (C/N 15 dB) | PSNR 28.3 dB |
| PAL, 1 MHz carrier offset | PSNR 35.8 dB |
| PAL, inverted polarity (TX and RX configured alike) | PSNR 35.7 dB |
| PAL, wrong polarity without auto-detection | 0 frames: rejected |
| PAL, wrong polarity **with auto-detection** | 1 polarity switch after ~150 ms, PSNR 35.7 dB |
| Clean NTSC | PSNR 38.0 dB |
| Noisy NTSC (C/N 15 dB) | PSNR 29.0 dB |
| **Field order** (PAL and NTSC) | correct: with swapped fields PSNR drops to ~14 dB |

Notes:

- In every good case the first field after lock is discarded (incomplete field). That is expected.
- The last PAL row (line 623) is a half line by standard and is not counted in the PSNR.
- **Auto polarity:** if no frame validates within 150 ms, the receiver tries the other polarity with a reset decoder. If the signal disappears, it alternates every 150 ms until it comes back.

What these tests do **not** show:

- That a real VTX signal looks like the synthetic one. **[S]** 6 MHz per volt deviation, no pre-emphasis. Real VTXs may use pre-emphasis and a different deviation.
- The real field order: generator and decoder both follow BT.470/SMPTE 170M, but both were written by the same author **[I]**.
- Performance on the DSP (see below).

`make iq-ring-test` is not part of `make test`: its writer thread runs at the real 30.72 Msps into a 2.45 ms ring, so it fails whenever the reader thread is descheduled for longer than that. Run it alone on an idle machine.

## Real capture

`make build/run_capture` builds a tool that runs a real IQ capture (`probe/captures/`) through the pipeline and reports horizontal lock. With the only VTX capture available it **does not lock**: the FM excursion fell almost entirely outside the radio's passband **[I]** (see `probe/README.md`). The receiver is still not validated with a real signal.

## Channel position inside the radio's window (model, 2026‑12‑02)

Measured on the bench ([docs/radio-bench.md](../docs/radio-bench.md) §7b): the radio delivers 20 MHz around the LO (5745 or 5839 MHz) and a VTX at 5740 MHz shows up at −5…−6 MHz from centre **[C]**.

On the Mac, the current pipeline (no prefilter) decodes a synthetic signal with the carrier shifted from −10 to +6 MHz; it only fails at ±8 MHz or more because of aliasing in the discriminator (fs/2 = 15.36 MHz) **[C, synthetic]**. A −5 MHz offset is part of `make test` (`offset_m5mhz`, PSNR 35.7 dB).

If a band-pass mimicking the radio's window is applied first (symmetric 9.6 MHz low-pass on I and Q, see `BANDSWEEP=1 build/test_analog_rx`), decoding starts depending on the offset irregularly, unrelated to noise (C/N 25, 40 or 60 dB give the same result): at 40 dB it decodes with the carrier at −8, −6, +2 and +4 MHz and fails at −10, −4, −2, 0, +6, +8 and +10 MHz **[C, model]**. It is deterministic, so it looks like an effect of sideband clipping on the discriminator (clicks from envelope zeros) **[I]**, not noise. The filter model is the author's, not the radio's real response (which was measured: −6 dB at ±9.6 MHz) **[S]**, so **no conclusion should be drawn yet about which channel is best** or that the receiver fails with a real signal; the real signal of a linked VTX is still missing.

**First lock on a real signal [C]:** the two F1 captures with the signal in the buffer (`probe/captures/p2_s4/t116` and `t107`, from offset 0x36780, about 2.4 ms) go through `run_capture` as PAL with normal polarity: `locked 1`, 29 and 34 lines drawn, 0 lock losses, tip/black levels −17000/−12700, and tracked line length 1955.8 and 1962.9 samples (PAL expected 1966.1; difference ≤ 0.5 %). With inverted polarity it does not lock. This is only horizontal lock in a buffer of a few dozen lines (no vertical sync, no full frame), and the F1 case is not cross-checked against another source **[?]**; still, it is the first time the receiver locks on a real VTX signal.

**Images [C, confirmed by the person looking at the goggles and the montage]:** drawing the lines of 8 locked dumps ([docs/img/analog_first_lines.png](../docs/img/analog_first_lines.png), strips of ~17 lines, odd field only), "you can see areas of real video, you can glimpse them". That is, the decoded content is camera video, not noise. But with horizontal tearing (each line shifted a little from the previous one) and black stretches; it is not yet known whether this is this decoder's line sync on a real signal or the signal itself **[?]**. Each dump is 2.4 ms, so no full frame is possible from dumps.

**Correction and improvement on 2026‑12‑02 [C]:** measured the sync pulses of the demodulated F1 video (t107): width 75 samples at 15.36 MHz (4.9 µs), line spacing **976.0 samples = 63.54 µs, i.e. NTSC** (not PAL: it had been decoded as PAL with the claim that the line length matched PAL, which was wrong: 1966 vs 1952 input samples, the difference was only 0.5 %). Also, every ~10 lines there is a phase jump: an interval of 778 instead of 976 samples, ≈ 12.9 µs of signal missing from the buffer **[C]**; the cause is unknown **[?]**. Changes made: (1) decode as NTSC; (2) a colour subcarrier notch (3.58 MHz NTSC; 4.43 PAL) before the decoder, since the striped pattern seen was chrominance; `analog_rx_config_t.chroma_notch`; (3) in `cvbs_decoder`, a line sync outside the flywheel window that repeats one line later **re-locks** to the new phase (`relocks`), to survive those jumps. Montage: [docs/img/analog_lines_ntsc.png](../docs/img/analog_lines_ntsc.png): ~10 straight lines with recognisable content between jumps; after each jump shifted lines and garbage appear again **[C]**. Still no full frame.

**The phase jumps, measured [C] / hypothesis [I]:** in 18 dumps with signal, jumps appear every ≈ 9.8 video lines (76.5 KB; 5 exact cases out of 18 spacings measured, the rest multiples), each shortens the video by 198 samples (396 IQ samples, 12.9 µs) and, in the raw IQ of the F1 t107 dump, each coincides with a single-step phase discontinuity (indices 17184, 39456, 59437 of 75296; the step falls between the two syncs that bound the jump). The positions are **not** the same in different dumps. **[I]** Hypothesis: the buffer is being written while it is copied (reading ~54 MB/s, the radio produces ~123 MB/s), so the dump mixes stretches from different instants; that would explain why the seams move. It does not explain why the jump is always about 396 samples **[?]**. Test done with the VTX on F1 right next to the goggles (`probe/seamloop.sh`, dd blocks of 1, 2 and 4 KB, 4 rounds): of 12 dumps, 4 carry live signal in 20 MHz, 2 are the same frozen buffer (identical to each other, 26 syncs at 9763-sample intervals) and 6 are narrow mode or noise. With 1 KB blocks the jumps stay 76.5 KB apart (9.8 lines) as in earlier tests; with 4 KB, in the only pair measured, 53.1 KB (6.8 lines); with 2 KB there is no pattern. **[C]** that the spacing changes with block size in this data, **[I]** that the seams come from copying a buffer that keeps being written; with 1–2 pairs per size it is **not conclusive** **[?]**. Blocks of 64 KB or more killed the loop and the goggles rebooted in that run (reboots already seen, uptime 65–149 s) **[I]**: do not repeat.

## Preparing for the DSP (2026‑12‑02)

Only the receiver code is prepared here. Loading and signing the DSP image are done separately by the project owner, and nothing here touches that.

**Checked on the Mac [C]:**
- The four `src/` modules compile with `-ffreestanding -fno-builtin` and only need symbols from the library itself (no `libm`, `memcpy`, `memset` or 64-bit divisions). The new chroma filter was redone with 32-bit arithmetic for this.
- Static memory: `analog_rx_t` = 439 888 bytes, of which 414 720 are the 720×576 frame, 8 192 the decoder ring and 16 384 the work buffers. No dynamic memory.
- Time budget: 32.55 ns per input sample at 30.72 Msps. On the M4 the pipeline spends 5.7 ns per sample; on the goggles' Cortex‑A7, 227 ns (the A7 is 7× too slow). Not re-measured with the new chroma filter **[?]**.
- `hal/dsp_main.c` already uses NTSC (the signal measured on the bench) and is still the entry loop: it reads blocks from the HAL, passes them to `analog_rx_process` and delivers frames with `hal_frame_out`.

**What the DSP has to provide, and we don't know [?]** (full list and states in `hal/pigeon_hal.h`):
1. Where the IQ buffer is as seen from the DSP, and the "block ready" event. From Linux it is at 0xFAD76780, but as a ring that is overwritten, with seams we can't explain (previous section).
2. Tuning and gain control. The radio's automatic gain moves the index on its own (from −45 to +27 on the bench); the receiver does not assume a fixed level.
3. Where to put the frame (the DSP cannot draw; a message to the R7 or shared memory is needed) and 415 KB of memory for the frame.
4. How many samples per second and how much CPU time each core (X1643, XC4500) gives, and which one is free.

**What the DSP could do better than Linux [I]:** reading the buffer at its own production clock avoids the seams of the copy from Linux, if that is where the seams come from. The decoder already re-locks after a phase jump of about 400 samples, so it tolerates some seams.

## Loading on the DSP: everything ready locally (2026‑12‑02)

Goal: real-time picture. What follows is done and tested on the Mac; what cannot be tested without the chip is marked.

| Piece | File | Status |
|---|---|---|
| Receiver (FM, chroma, NTSC CVBS, re-lock) | `src/` | **[C]** `make test` |
| DSP program: IQ loop → receiver → frames | `hal/dsp_main.c` | **[C]** run end to end on the Mac against a fake radio (`make dsp-loop-test`: 9 frames in 0.3 s = 30 fps, PSNR 36.4 dB with the carrier at −5 MHz) |
| DSP HAL | `hal/pigeon_hal.c` | **[C]** on the Mac; follows the IQ ring with `include/iq_ring.h` |
| Configuration | `hal/target_config.h` | defaults chosen (marked [C]/[S]); can be overridden with `-DANALOG_TARGET_CONFIG=...` |
| DSP → Linux frame mailbox | `include/frame_mailbox.h` | **[C]** test with writer and reader threads, 0 torn frames in 11 runs (`make mailbox-test`). The first version had a race (2 of 3000 frames torn); the test found it and it was fixed with the `begun` counter |
| Viewer on the goggles (live mode) | `view/analog_view.c` | builds (NDK); **[?]** live mode not yet tested on the goggles |
| Fake radio to test the viewer without the DSP | `view/mailbox_feed.c` | builds for Mac and goggles; **[?]** not tested on the goggles |

**Values chosen in `hal/target_config.h` (nothing to fill in to build):**
1. Frame mailbox at **0x11F00000** (4096 KB, 820 KB used). **[S]** chosen among the three regions `sdrs_log` dumps because it has a round size; whether the DSP sees it at the same address or whether it is free for a custom image is unknown **[?]**. The viewer rejects any other address. *(Superseded: see the 2026‑12‑08 update at the top; use `0x0B6DA000`.)*
2. IQ input at **0xFAD76780**, 301184 bytes. The size is **[C]**; that the DSP uses the same address is **[S]**.
3. "Block ready": the radio's signal is unknown **[?]**, so nothing is awaited. `include/iq_ring.h` follows the buffer by what changes in it: **[C]** measured with `probe/wptr.sh` that, in a 20 MHz hop, the whole buffer is rewritten continuously (every 4 KB window changes at every read; at 123 MB/s it wraps every 2.4 ms) and that it stands still in narrow mode. **[C]** on the Mac, against a simulated writer at 30.72 Msps: 46.08 million samples read in order, no gaps (`make iq-ring-test`). **[S]** that the real hardware behaves the same (for example, that it writes the whole buffer in increasing order).
4. Tuning and gain: nothing is sent **[S]**: the stock X1643 keeps tuning (5745/5839) with its AGC.

**Everything together, on the Mac and nearly real time [C]:** `make dsp-ring-test` runs `hal/dsp_main.c` and the default HAL against a thread acting as the radio (NTSC signal with the carrier at −5 MHz written continuously into a 301184-byte ring): frames come out through the mailbox with PSNR 36.4 dB and 0 laps lost. The Mac generator only reaches about 10 Msps (a third of real time), so it comes out at 5 frames per second; real time depends on the DSP's speed **[?]**.

**Building for the DSP:** needs CEVA's toolchain (not available). The sources already build freestanding (`-ffreestanding`, integers only, no dynamic memory). The program is `hal/dsp_main.c` + `hal/pigeon_hal.c` + `src/*.c`, with `-DANALOG_TARGET_CONFIG='"target_config_local.h"' -Iinclude -Isrc -Ihal`.

**Where the 415 KB frame lives:** `static analog_rx_t rx` takes 440 KB; it has to go in DDR, not in the DSP's local RAM **[?]** (is there room?).

**Seeing the picture:** `view/build.sh` produces `dist/libanalog_view.so`. For live mode, write the mailbox address (hex) to `/blackbox/analog_view.mailbox` and start the viewer as in `view/README.md`; stop with `touch /blackbox/analog_view.stop`. The log in `/blackbox/analog_view.log` shows every 2 s the frames seen, the radio heartbeat (marked STALLED if it stops) and the decoder counters.

**Live viewer test on the goggles with the fake radio (2026‑12‑02):** the viewer found the mailbox, opened the plane and started live mode **[C]** (`push_frame` 0, 143 frames published by `mailbox_feed` in ~6 s, the viewer copied 48, i.e. about 8 per second: copying 415 KB into the ion buffer is slow, improvable **[I]**). After ~6 s **the goggles rebooted** (uptime 13 s on return; the UI log showed `RCCommon` failures after stopping the service) **[C]**. Whether the viewer caused it is unknown **[?]**: the goggles rebooted on their own several times in that session (uptimes of 65 to 149 s mid-test without touching anything) and there is no tombstone or log of the previous reboot. What had been tested before without reboots: the 45 s static mode. The test was not repeated to avoid forcing another reboot without knowing the cause; **the reboot is still unexplained** **[?]**. **[C]** (seen by the user): during those seconds the frame pattern showed **a line moving from left to right that then stopped**. So the mailbox → viewer → screen path does work live; what remains to be explained is the goggles rebooting after ~6 s.

**Display path test without the DSP [pending, see above]:** `view/mailbox_feed` (on the goggles) creates a mailbox in a file and publishes a pattern with a moving bar; with `/blackbox/analog_view.mailbox` = `file:/blackbox/fake_mailbox.bin`, the viewer should show it at ~25 frames per second. Needs the goggles' UI stopped, as in the viewer tests.

**What may not work in real time [?]:**
- With the DSP reading IQ continuously the dump seams should not appear, but we don't know.
- A full NTSC frame comes out every two fields (30 per second); if vertical sync fails nothing is published and the screen stays on the last frame. The mailbox heartbeat tells "DSP stopped" apart from "no frames".
- The decoder only publishes frames with valid fields; at low signal-to-noise ratios it may take a while.

## Final state of the viewer on the goggles and what is missing (2026‑12‑02)

**Verified on the goggles [C]:** the mod loads inside the UI and shows a static picture (test card); in live mode with the fake mailbox "a line moving from left to right over the frames" was seen (user). The steps are in `view/README.md`.

**Not verified / fails [C]:** in 4 consecutive sessions with the mod in live or snapshot mode, after a few seconds the screen froze or only showed the logo and adb disappeared, and the goggles had to be rebooted. adb was also lost without touching anything (once with the normal UI) **[C]**. The cause is **not identified [?]**. Already ruled out: the volume of disk writes (the fake mailbox in `/tmp`, in RAM, failed the same), per-frame cache sync (`/blackbox/analog_view.nosync`) and the fake radio's CPU (14 % in 4 s). Unverified suspicion **[?]**: starting `dji_gls_wm150_original` by hand after `setprop dji.glasses_wm150_service 0` leaves the system unstable; the viewer should be loaded the way msp-osd is (by wtfos's mod loader when the service starts), not by hand. *(Later confirmed: see the 2026‑12‑08 notes on `/dev/watchdog` in `view/README.md`.)*

**Snapshot mode (`echo snap > /blackbox/analog_view.mailbox`):** reading 294 KB with `pread64` from `/dev/fmem` and decoding on the ARM are written but **had not drawn anything on the goggles yet [?]**; the first version had a 32-bit bug (fixed: `pread64`), and the next session crashed before it could be checked. The same computation on the Mac does work: `probe/mosaic.py DIR OUT.pgm` stacks the decoded strips of a directory of dumps.

**What is missing, in order:**
1. Load the viewer through wtfos's mod loader instead of by hand, and repeat the test with the fake radio (rules out or confirms the suspicion above).
2. Have the DSP write the mailbox: needs a DSP image with `hal/pigeon_hal.c` and the addresses in `hal/target_config.h` ([S] marked there).
3. Check on the chip that the IQ ring behaves like the model in `include/iq_ring.h`.
4. Speed: the viewer copies 415 KB into the ion buffer per frame; with cache sync it runs at ~8 frames/s, without it at ~23 frames/s **[C]**. NTSC only fills 480 rows out of 576 (the rest of the mailbox stays at 0) **[I]**.
5. Audio, colour and OSD are missing: luma only.

## Performance

Measured on an Apple M4, scalar C `-O2`, cost per complex input sample (real time at 30.72 Msps = 32.55 ns):

| Version | FM | FIR | CVBS | Total | Margin |
|---|---|---|---|---|---|
| Initial (15-iteration CORDIC) | 11.19 ns | 1.85 ns | 1.53 ns | 14.57 ns | 2.2× |
| **Current** (table `atan2` + folded FIR) | **2.24 ns** | 1.89 ns | 1.56 ns | **5.69 ns** | **5.7×** |

- **[C] (measured)** The new discriminator (`fast_atan2_q15`: reciprocal from a 256-entry table, `atan` from a 257-entry table with interpolation, no loops or divisions) is 5 times faster. Its maximum error is 9 LSB (0.05°) and the test images come out identical (same PSNR as with CORDIC).
- **[C] (measured)** Folding the symmetric FIR (24 MACs per output instead of 47) does not help on the M4, because the compiler already vectorised the unfolded version. On a DSP with explicit MACs it does halve the operations **[I]**.

### Estimate for a CEVA‑XC4500 [S]

Approximate scalar operations per input sample: discriminator ~30, FIR ~25 (24 MACs every 2 samples plus additions), CVBS decoder ~12. Total **~67 operations/sample ≈ 2.1 Gop/s** at 30.72 Msps.

- **[?]** The XC4500 clock appears neither in the firmware nor in the device tree.
- **[I]** Comparison: the stock firmware does 20 MHz LTE reception at 30.72 Msps with two antennas on the two XC4500s (2048-point FFT, channel estimation, MIMO equalisation, demapping). That costs as much or more per sample than this receiver, which handles only one antenna. It plausibly fits, with vectorisation, split across the two XC4500s (FM + FIR on one, CVBS on the other).
- Sensible next optimisations on the DSP: process the discriminator in vectors (all samples are independent except `z[n-1]`) and use the dual/quad MACs for the FIR.

## What is missing for it to run on the chip

All of it is detailed in `hal/pigeon_hal.h`. Summary:

1. **[?] IQ input:** address and format of the DFE buffer, block-ready signal (DMA or interrupt), real sample rate. Search in progress with [`probe/`](probe/README.md): DSP memory dumps via `/dev/fmem` and an IQ buffer classifier.
2. **[?] RF tuning:** how the stock X1643 programs the synthesiser (SPI/I2C commands timed by the TPU), or whether the stock X1643 can be left tuning and doing AGC while another core demodulates.
3. **[?] Gain:** AGC table and how to fix an index. **[S]** For a first short-range test a fixed gain may be enough.
4. **Image output.** **[C]** Linux already has an API to push frames to the R7's display service: `duss_hal_display_*` in `libduml_hal.so` (acquire plane, set source, `push_frame`, frame-cycle callbacks, ion memory), over the `dmi_display_tx/rx` channels. **[C]** `bin/test_disp` uses it to show frames read from a file (YUV420/422, ARGB). **[C] (hardware test, 2026‑12‑02)**:
   - `/dev/dmi_display_tx` is held open exclusively by the UI (`dji_gls_wm150_original`).
   - With the UI stopped (`setprop dji.glasses_wm150_service 0`; restore with `1`), `test_disp` opens the display, acquires the video plane (1440 × 1520) and registers the frame callback.
   - But `panel power on` fails and `push_frame` returns −1001 or blocks. **Nothing could be drawn**: with the UI stopped, the screen freezes on the last picture and the test colour does not appear (observed by the user). On restore, only the UI restarts; the goggles do not reboot (continuous uptime).
   - Pixel formats: 0 = NV12, 2 = YUV 4:2:2, 6 = RGBA8888, 9 = RGB8888, among others.

   **[C] Solved with a mod inside the UI** (`view/`, msp-osd's method): it hooks the UI's display and ion handles, acquires its own 1440 × 810 RGBA plane and pushes frames. **Tested on hardware: the test card decoded by `analog_rx` shows on the goggles** (2026‑12‑02). Details in [`view/README.md`](view/README.md). **[?]** Which shared memory region the radio and Linux can both see.

   **Careful:** `test_disp` traps the usual signals and does not end with `timeout`; kill it with `kill -9` and restart the UI.
5. **[?] Boot:** which core loads the DSPs, what image format it expects and which initial configuration message each XC4500 expects (`DSP[%d] recv cpu cfg msg` **[C]**).
6. **[?] Toolchain:** CEVA compiler and linker, DSP memory map.

Which core to replace is an open decision **[S]**:

- **Replace an XC4500:** the stock X1643 would keep controlling RF and AGC, but would try to sync the DJI link and might reset when it can't find it.
- **Replace the X1643:** we would have to control the RF ourselves.

## To do

- [ ] Colour (PAL/NTSC): chroma demodulation with burst reference; meanwhile, a chroma notch for the luma.
- [ ] De-emphasis (if real VTXs use pre-emphasis).
- [x] Automatic polarity detection.
- [x] NTSC test on the bench, with field-order check.
- [x] Discriminator without loops or divisions (tables) and folded FIR.
- [ ] Vectorised version (CEVA intrinsics) of the discriminator and the FIR.
- [ ] Fill in `hal/pigeon_hal.c` as the [?] get confirmed.
