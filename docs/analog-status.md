# Analog on the Goggles V2: status and next steps

Summary updated on **2026‑12‑09**. The **step-by-step implementation plan** is in [analog-implementation-plan.md](analog-implementation-plan.md), the comparative audit against Goggles 3 (`OpenDJI-Analog v8.0` and `fuck-visor`) and the forensic findings on the X1643 AGC are in [goggles3-references.md](goggles3-references.md), and the earlier analysis is in [session-2026-12-08-findings-and-architecture.md](session-2026-12-08-findings-and-architecture.md); the rest of the evidence is in [radio-rx-chain.md](radio-rx-chain.md), [radio-bench.md](radio-bench.md), [../analog/README.md](../analog/README.md) and [../analog/probe/README.md](../analog/probe/README.md).

Commit numbers in the older notes (`d753681` and others) are from before 2026-12-31, when this repository got a new history; they cannot be looked up here.

Tags: **[C]** confirmed (binary or hardware), **[I]** inferred, **[S]** assumed, **[?]** unknown.

> **Later status (2026‑12‑12):** the live module on the goggles is the 5.12 Msps scalar one, now `analog/kmod/analog_dma_scalar.c`; the NEON demodulator of §2d does not keep up live. The README's "Current limitations" is the up-to-date summary.

## 1. What we know

| Topic | Result | Certainty |
|---|---|---|
| Radio chain | LTE-style PHY: Cortex‑R7 (control), CEVA X1643 (RF/AGC), 2 × CEVA XC4500 (sync, FFT, demodulation) | [C] strings / [I] split of work |
| IQ format | interleaved int16 I/Q, ~19 MHz channel filter (62 % of fs), notch at DC | [C] hardware |
| Sample rate | 30.72 Msps | [I] high confidence (firmware table + measured NTSC line period) |
| Spectrum | not mirrored (I/Q not swapped) | [I] |
| IQ buffer | `0xFAD76780` (≥ 294 KB), holds time-domain IQ only in some states; with a link or a DJI signal it holds processed data | [C] hardware |
| RF registers | `0xF8000000`: live frequency, bandwidth, gain (`analog/probe/rfcfg.py`) | [C] |
| Search without a link | fixed 3.07 s cycle: 5 hops of 0.33 s alternating **5745 / 5839 MHz** (20 MHz) + 1.40 s at **5766 MHz** in 1.4 MHz mode | [C] hardware (P0b) |
| After losing the link | leaves the channel within ≤ 3 s | [C] hardware |
| Memory reads and TZASC | `f0480000.tzasc` protects DDR code (`0x10420000` reboots); Non‑Secure are `0x0B6DA000`, `0x11A00000`, `0x11F00000` and all of `0xF8000000..0xFAF00000` (4 MB baseband SRAM `0xFAB00000..0xFAF00000`) | [C] binary + hardware |
| CEVA DSP image format | 32 B blocks `(mem_type, size, dsp_addr)` in `cp_X164a/X450a/X451a.bin`; 1:1 mapping to `0xFAD76780` and DDR; **careful:** `0x11F00000` holds `.data` of `XC4500 #1` (`0x11F84E40`), use `0x0B6DA000` for the mailbox | [C] binary |
| Fixed RX-only tuning without AMT | `SET_VT_CONFIG_INFO` with `SILENT_IND=1` (tag 10) + `FREQ=nf` (tag 1) over `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`): turns TX off, stops the search and accepts **5270–5924 MHz** (`nf` 2084–2738, every FPV channel) | [C] disassembly |
| CP debug write/read | `SDR_AP_CMD_SDR_DEBUG_READ/WRITE` (`cmd_set=3, cmd_id=6/7`, `DATA_WRITE_REQ` at R7 `0x1005204C`): direct write per `core` (0 = R7, >0 = DSP) | [C] disassembly |
| `analog_rx` receiver | FM + PAL/NTSC composite video in integer C; works with a synthetic signal; **not validated with a real signal** | [C] |
| Real VTX capture | 34 NTSC lines in a frozen capture, but with almost the whole FM excursion out of band | [C] |
| Real-time IQ path to Linux | does not exist with stock firmware (`/dev/fmem` ~6 MB/s versus ~123 MB/s; buffer not continuous) | [C] measured |
| AMT modes | Linux frame: magic `0x4D54`, `amt_id` `0x600`–`0x64F` forwarded to the radio through `/dev/dmi_msg_amt_cmd` | [C] |
| Fixing the channel through AMT | `0x605` / `0x607` send nf + bandwidth to the physical layer on the goggles too | [C] instructions / [S] that it tunes |
| Picture output from Linux | `duss_hal_display_*` API (`push_frame` to a plane, ion buffers). Tested: the UI owns the screen exclusively; with it stopped, `test_disp` gets the video plane (1440 × 1520) but `push_frame` fails (−1001). **Solved**: a mod inside `dji_gls_wm150` (the msp-osd method) shows on the goggles a frame decoded by `analog_rx` (`analog/view/`) | [C] hardware |
| Radio → Linux exchange | The display accepts NV12 720 × 576; Linux maps the modem's DDR with `/dev/mem` and copies at ~54 MB/s (~8 ms per frame). Design: the radio writes frames into a ring in its DDR, the mod copies them to the plane | [C] measurements / [S] design |
| Risk of `0x605`/`0x607` | the X1643 ignores the fields `0x7FFF` and `1`, and its handler writes no transmit field; `0x605` also carries a gain. Not tried: [to-try-on-goggles.md](to-try-on-goggles.md#setting-the-gain-ourselves) | [C] instructions / [I] no transmission after a silent tune |

## 2. Goal decision and new architecture (2026‑12‑08)

- **External AV‑IN path ruled out (Path A):** although the V2 does have the ADV7280M wired to the 3.5 mm jack, the project's goal is **to fly an analog drone using only the internal 5.8 GHz radio, with no external hardware and minimum latency**.
- **AMT `0x605` ruled out (old Path B):** replaced by the official, safe path **`SILENT_IND=1` + `HDVT_SDR_CFG_ID_FREQ`** (`listen_brdcast` / Audience mode over `/dev/dmi_msg_local_cmd`), which turns TX off and fixes any channel between 5270 and 5924 MHz **[C]**.
- **New low-latency target architecture** (details in [session-2026-12-08-findings-and-architecture.md](session-2026-12-08-findings-and-architecture.md)):
  1. **Tuning to `f_VTX − 2 MHz` + complex translation and an IQ ÷2 filter before the FM discriminator:** avoids the DFE's DC notch, keeps both sidebands within ±9.6 MHz, improves the FM threshold by ~3 dB and halves the cost of `atan2`.
  2. **Thin‑DSP / live RAM hot-patch execution + Linux ARM NEON:** first try live injection into RAM (via `DATA_WRITE_REQ` `cmd_set=3, cmd_id=7` or `/dev/fmem` on Non‑Secure memory) with a micro-stub that decimates 123 MB/s → **7.68 MB/s** at `0x0B6DA000`, solving CVBS/OSD in Linux with NEON without depending on a CEVA compiler or touching `cp.img` in flash.
  3. **Low-latency per-field/per-line CVBS decoder (<5–8 ms):** support for **non-interlaced 240p/288p** FPV CMOS cameras (which with the current `good_fields == 3` would give 0 frames and keep triggering `auto_polarity`), without waiting for 2 full fields (+33 ms) and with *free-run* during RF dropouts.
  4. **Live UX integration inside the `wm150_gls` menu (`wtfos`):** switch between digital and analog mode in <1 s without rebooting the goggles, fixing the reboots after ~6 s caused by `/dev/watchdog` when launching the GUI by hand, and enabling real NV12 double-buffering.

## 2b. Progress verified on hardware and what is missing (2026‑12‑08)

### Done and verified [C]
- **Phase 1 — Fixed RX-only tuning (`analog/probe/analog_tune.c`, `analog/include/dmi_cmd.h`, `analog/include/fpv_channels.h`):**
  - Confirmed that `/dev/dmi_msg_local_cmd` is held open exclusively by `dji_hg_wm150` (`EBUSY`); the clean way to send, without restarting processes or touching the watchdog, is via `dji_mb_ctrl` to host `0x0E00` (`cmd_set=0x09, cmd_id=0x0D`, `-a 0`).
  - Tested live on the goggles with a VTX on **R1 (`5658 MHz`, LO = `5656 MHz`, `nf = 2470`, `SILENT_IND = 1`)**: `rfcfg.py` confirms the frequency pinned at 5656 MHz, `30720 kHz` (`bw = 4`), zero search hops and an AGC gain drop (`g = -36`).
  - Also tested live channel change (`analog_tune F1` → LO `5738 MHz`, `nf = 2552`).
- **Phase 2 — IQ ring (`analog/probe/phase2_iq_ring_probe.sh`, `analog/probe/ring_end.py`):**
  - Confirmed that the live IQ buffer at `0xFAD76780` continues past `0xFADC0000` and `0xFADC1780` (at least up to `0xFADC8000`, >334 KB).
  - **Measured safety limit [C]:** reading `/dev/fmem` up to `0xFAF00000` reboots the goggles (hole/protected region between `0xFADC8000` and `0xFAF00000`).
- **Phase 3 — Low-latency `analog_rx` v2 receiver and real OSD decoding (`analog/src/analog_rx.c`, `analog/src/cvbs_decoder.c`, `analog/hal/target_config.h`):**
  - `ANALOG_MAILBOX_BASE` corrected from `0x11F00000` to **`0x0B6DA000`** (avoids overwriting `.data` of `XC4500 #1`).
  - Added an NCO complex shift (`ddc_shift_hz`), a half-band IQ low-pass filter with ÷2 decimation before the discriminator (`iq_decim = 2`), dedicated FIR taps at 15.36 MHz, video support at `7.68 Msps`, a `low_latency` mode with per-field output and an immediate per-line callback (`on_line`), automatic detection + *line-doubling* of **progressive 240p/288p** cameras, *free-run* during RF micro-dropouts and fast auto-polarity from HSYNC.
  - Tested with real VTX captures on R1 (`DDC_HZ=-1500000 IQ_DECIM=2`): 7 of 10 dumps locked (`tip ≈ -14200`, `blank ≈ -5100`, `fs ≈ 30.714 MHz`) and sharply decoded the Betaflight OSD (`3.8V DE65PRO HOR`, `FLY 00:00`), saved in [img/r1_osd_phase1.png](img/r1_osd_phase1.png).
  - All host tests (`make -C analog test`) and the ARMv7 cross-build (`sh analog/view/build.sh`) pass.

### Phase 5 and optimisations verified on hardware [C]
- **Native integration into the goggles' menu (`analog/view/analog_view.c`, `analog/view/wtfos/analog-vrx.desktop`):**
  - Dedicated **"Built-in AV"** entry in DJI's main menu through `/opt/lib/libmenu_hook.so` + `/opt/share/applications/analog-vrx.desktop` (without interfering with the normal menu or the external AV‑IN).
  - On standby it reserves no display plane; on entering **"Built-in AV"** it takes plane 2 (coexisting with `msp-osd` on plane 6), uses NV12 *double-buffering* (648 KB/buffer) with **ARM NEON** (`-mcpu=cortex-a7 -mfpu=neon -O3`) and takes exclusive control of `/dev/input/event0` (`EVIOCGRAB`).
  - Real button map measured in `/proc/device-tree/gpio_keys` and verified live: **Up (`0xCE`) / Down (`0xCD`)** short = channel `1..8`, long (≥ 0.6 s) = band `A/B/E/F/R/L`; **Left (`0xCF`) / Right (`0xD0`)** free for brightness; **Back (`0xC9`)** releases `EVIOCGRAB`, frees the plane and runs `analog_tune --restore` (`SILENT_IND=0`, TLV `0A 00 00`) to remove the eye (Audience) icon and return to normal digital mode.
  - Faster `snap` mode with a single-block `pread64` read and a 2-thread ping-pong pipeline (no `usleep`), noticeably improving refresh but physically limited to ~6.6 MB/s by *Strongly-Ordered* access from Linux.
- **Bandwidth experiment in silent mode [C]:**
  - Tried `tag 4` (`HDVT_SDR_CFG_ID_BANDWIDTH`) with values `0` and `1` together with `SILENT_IND=1`: the initial search (ICS) stays at `rate 30720 kHz, bw 4` (20 MHz).
  - 2026‑12‑08: repeated while already tuned, with tag 4 in the same TLV as the frequency (`analog_tune --bw N`, order MODE, SILENT_IND=1, BANDWIDTH, FREQ) and values `0..3`: the RF register stays at `rate 30720 kHz, bw 4` with all of them; only the gain changes. No reboots. The radio ignores this tag in silent mode; getting 15.36 Msps would require finding in `cp_RTOSa.bin` which path applies `E_HLC_SET_DEFINED_FREQ_BW`.
  - 2026‑12‑14 (disassembly, no hardware): cause found. The R7's silent tuning order carries a constant bandwidth index `4` = 20 MHz **[C] instructions / [I] meaning**. Details in [session-2026-12-14-r7-silent-bw.md](session-2026-12-14-r7-silent-bw.md).

### Research: how to read `0xFAD76780` faster without patching the radio [C]
- **Diagnosis (`analog/view/physmap.c` updated to `mmap64`):**
  - Fixed the 32-bit `off_t` overflow (`0xFAD40000 > 2 GB`): `/dev/mem` maps `0xFAD40000` directly and measures **`6.6 MB/s`** both with and without `O_SYNC` (versus **54 MB/s** on the DDR at `0x0B6DA000`). The ARM Linux kernel maps every address `>= high_memory` as *Strongly-Ordered*, disabling AXI bursts and *pipelining*.
- **Linux hardware available on the goggles [C]:**
  - Kernel `Linux 4.9.130-rt125-647248-g7084ccf23c3c #1 SMP PREEMPT armv7l` (`vermagic=4.9.130-rt125-647248-g7084ccf23c3c SMP preempt mod_unload ARMv7 p2v8`), with **loadable unsigned `.ko` modules** and 1 Cortex‑A7 core (`cpu0`).
  - **Synopsys DesignWare AXI‑DMA** hardware DMA controller (`dw_axi_dmac` at `f040c000.dmac0`) already active in Linux (`/sys/class/dma/dma0chan0..7`), with **6 free channels (`dma0chan2..dma0chan7`, `in_use=0`)**.
- **Next experiment without touching the radio firmware:**
  - Build a small Linux kernel module (`analog_dma.ko`) to measure the real throughput reading `0xFAD76780` via:
    1. **`dmaengine` `DMA_MEMCPY`** on `dma0chan2` (hardware AXI bursts with 0 % CPU).
    2. **`ioremap_wc()`** (Write‑Combine / Normal Non‑Cacheable instead of *Strongly-Ordered*) to enable 64-byte AXI bursts from the Cortex‑A7.
  - If `dw_axi_dmac` exceeds **123 MB/s**, Linux could read the IQ ring continuously at a real 60 fps without changing anything in the radio; even at 40–80 MB/s it would multiply the capture rate 6×–12× with 0 % CPU spent on the read.
  - *(Later result: AXI‑DMA was tried and rejected, ~8 % saving; `ioremap_cache` was used instead, see §2c.)*

### What is missing for continuous live video (60/50 fps)
1. **Speeding up IQ capture → Linux (Linux DMA or Phase 4):** either through the **DesignWare AXI‑DMA (`dw_axi_dmac`) / `ioremap_wc`** experiment in a Linux `.ko` module (without patching the radio), or through the *freestanding* producer [r7_fm_bridge.c](../analog/hal/r7_fm_bridge.c) writing `video_ring_t` (7.68 MB/s) at `0x0B6DA000` (the `analog_view` viewer is already ready in `vring:0B6DA000` mode).

## 2c. Current state of the 100 % Linux AP continuous pipeline (2026‑12‑08, commit `d753681`)

Without patching `cp.img` or running code on the Cortex‑R7/CEVA, native 5.8 GHz analog reception from **"Built‑in AV"** in the top menu now works end to end:

### Achievements verified on hardware [C]
- **Exact geometry of the hardware IQ ring (`analog/probe/ring_period.c`):** `0xFAD76780..0xFADD0780` = **`368,640 B` (`0x5A000`, `3 × 1.000 ms`)** at `30.72 Msps × 4 B`.
- **Kernel module `analog_dma.ko` (`analog/kmod/analog_dma.c`):**
  - `ioremap_cache` + `v7_flush_kern_dcache_area` reaches **`388.1 MB/s`** in kernel (**`196.4 MB/s`** on `/dev/analog_iq` through `arm_copy_to_user` with DACR bracketing `CONFIG_CPU_SW_DOMAIN_PAN`, 30× faster than `/dev/fmem`).
  - A `SCHED_FIFO 70` `kthread` follows the 3 slots of `1.000 ms` with `usleep_range`, demodulates FM in kernel with 1-cycle ARMv7 SIMD (`SHADD16` + `SMUAD` + `SMUSDX`) + `fast_atan2_q14` with hardware `SDIV` (immune to AGC jumps) and publishes into a continuous `64 ms` FM ring (`/dev/analog_fm`) at **`5.12 Msps` (`FM_DECIM=6`, `10.24 MB/s`)**. *(On the current branch `FM_DECIM` only accepts 3 or 4; the 5.12 Msps module is built from commit `d753681`, see [getting-started.md](getting-started.md).)*
  - **Periodic radio pauses (`~3 ms` every `~20 ms`) [C]:** the hardware stops writing the last slot ~150 µs before each pause (leaving samples from 3 ms earlier with a `-30` sample offset). The last `200 µs` are blanked (`FM_PAUSE_TAIL_BLANK`) with `CVBS_GAP_SAMPLE (-32768)`, the pause is filled up to `16 ms` (`FM_GAP_NS=18 ms`) and the 3 slots are watched on restart (`cur==0` fix). In a continuous 3.0 s capture (`docs/img/r1_3s_50fps.gif`): **148/149 fields within ±1 px vertically and 149/149 within ±1 px horizontally (`lock_losses=0`, `false_vs=0`)**.
  - **Squelch on IQ power at the source (`mag < [128, 512]`):** masks dead LNA drops (`IQ RMS = 2..10`) before `atan2`.
- **Viewer `analog_view` (`analog/view/analog_view.c`) and CVBS decoder (`analog/src/cvbs_decoder.c`):**
  - Separate decode (`nice -12`) and present (`nice -4`) threads, 3 NV12 ION buffers, fast NEON render and presentation at **1 parity (`25 FPS` PAL / `30 FPS` NTSC)** to avoid ring overruns on the single Cortex‑A7 core (`rate=10.24/10.24 MB/s`, `dropped=0`, `skipped=0`, `losses=0`).
  - PAL/NTSC auto-detection from the raw pre-gate VSYNC period (`raw_vs_period`), preserving `tip/blank/thr` levels on switching; default LO offset **`0 MHz`** (`analog/probe/analog_tune.c`) to avoid *phase-wrap* with bright real cameras (verified with an AIR65 NTSC drone and a PAL drone).

### Why quality is still poor compared with dedicated analog goggles (open bottlenecks)
1. **X1643 AGC instability (`analog/probe/agc_sweep.c`) [C]:** in `SILENT_IND=1` mode, the AGC switches the LNA by ~30 dB and drops `IQ RMS` from `~3200` to `2–6` for **`30–65 ms`, 24–39 % of the time** at every offset tried (`-6..+10 MHz`). This freezes parts of the frame, causes flicker and drastically limits smoothness in motion. *(Revised on 2026‑12‑09, §2d: the low-gain states still carry video; the dropouts come from the demodulator and relock logic.)*
2. **Radio capture pause (`3 ms` every `20 ms`) [C]:** ~15 % of the video is never captured at `0xFAD76780` (it has to be interpolated/frozen from the previous field).
3. **Ceiling of a single Cortex‑A7 core [C]:** at `7.68 Msps` (`FM_DECIM=4`) the CPU saturates (`skipped > 0`, overruns); at `5.12 Msps` (`FM_DECIM=6`) there are no overruns but only ~270 active samples/line remain, OSD/fine scene sharpness is lost and the colour subcarrier (`3.58 / 4.43 MHz`) aliases (diagonal dither pattern).
4. **No colour decoding or video filters:** luminance only (black and white), no chroma notch/comb filter or FM de-emphasis, and with bright real cameras (AIR65 NTSC) residual `relocks` still appear (~20–40/s live) along with isolated degraded lines.
5. **Paths still to investigate (without breaking the `cp.img` signature):**
   - Check whether official/factory commands exist (`dji_hg_wm150`, `sdrs_log_cmd`, `amt_test_cmd`, additional TLV tags of `SET_VT_CONFIG_INFO`) that disable the AGC or the 3 ms pause in RX-only, or whether there is a second RX chain / alternative IQ buffer in `0xFAB00000..0xFADD1000`.
   - Optimise the kernel demodulator (NEON in kernel with `kernel_neon_begin()`, or `dw_axi_dmac` to free CPU from the SRAM read) to be able to go up to `7.68–15.36 Msps` with low-pass / chroma notch filtering + de-emphasis + PAL/NTSC colour decoding.
   - Analyse why live `analog_view` has more `relocks` than `dd` + offline decoding of the same `/dev/analog_fm` (`read()` latency, bus contention with `duss_disp` / `mem_sync`, or level variations from the AIR65).

## 2d. RF/DSP root causes resolved, 10.24 Msps NEON and PAL/NTSC NV12 colour (2026‑12‑09)

Full details in [goggles3-references.md](goggles3-references.md):
- **RF/AGC root cause resolved without patching the radio `[C]`:**
  - Located the X1643's AGC tables in `cp_X164a.bin` (`0x11610C74` / `0x11610E4C`, DDR protected by TZASC) and the live IQ slot descriptor in Non‑Secure DTCM at `0xF800E4C0`.
  - Showed on the 3 real AGC states in front of the AIR65 on R1 (`slot_A.iq` RMS `4218`, `slot_B.iq` RMS `114.3`, `slot_C.iq` RMS `8.74`) that **all 3 states carry coherent FM video and a full 40 IRE NTSC *colour burst***. With a `[1, 2, 1]/4` complex prefilter at `30.72 Msps` + suppression of false `-32768` (`FM_TINY`) + a median despiker, FM levels stay invariant across the AGC's 54 dB excursion (`gaps = 0` in A/B/C) and *relocks* on `n1.raw` fall from **`164` to `2`** (`+1 969` lines recovered).
- **NEON FM demodulator in kernel without *spills* (`analog/kmod/analog_neon.c`):**
  - `fm_neon_demod` stack reduced from `1 108 B` to **`124 B`** (`.bss`), 0 NEON *spills* and 0 `vmov.16` *stalls* in the 12-tap FIR loops (`FM_DECIM=3` → **`10.24 Msps`** and `FM_DECIM=4` → **`7.68 Msps`**), plus automatic lookup of `fs_hz` at `ANALOG_FM_INFO_OFFSET` (`0x7FFF0000LL`).
- **Exact Y/C separation + PAL/NTSC NV12 colour + 50/60 Hz viewer (`analog/src/cvbs_decoder.c`, `analog/view/analog_view.c`):**
  - ~550 kHz LPF sync separator with exact delay compensation, 8-sample NEON *fast path*, exact 3-tap trigonometric Y/C notch (`-∞ dB` at `f_sc`), chroma demodulation at the native rate + zero-phase `8×4` *boxcar* filter, *colour-burst* PLL with instant *rephase* after the `3.2 ms` pause, PAL 1H comb, ACC and coherence-based *colour killer* (`8/8` SMPTE/EBU bars with `max_err = 7 LSB`).
  - Removed the alternate-field skip (`g_fm_render_div`) and the dropping of odd rows in `analog_view.c`, which degraded the 1-line horizontal strokes of the MAX7456 OSD live compared with `fm_offline`, presenting both **NV12 planes (`Y` + `CbCr`)** at full 50/60 Hz.

## 3. Historical: choosing a path (before 2026‑12‑08)

These were the options weighed before the internal-radio path was chosen; kept for context.

1. **Choose a path.** Recommendation at the time: **A** to see analog on the goggles soon; **B** to keep working with the internal radio.

2. **If A:** open the goggles or check the manual to see whether the V2 has an AV input (connector and pins). With that, prepare the software side: enabling analog mode from wtfos.

3. **If B**, before sending any command to the radio:
   - Have something that can see whether the goggles transmit on 5.8 GHz during the test: a spectrum analyser, an SDR or, at the very least, other analog goggles watching RSSI on that frequency.
   - Turn the Vista off and leave the VTX on a known frequency.
   - Explicitly decide to send the AMT commands (`0x602` to enter AMT mode and `0x605` with the VTX frequency). If transmission is detected, stop and leave AMT mode (`0x602` with 0) or reboot the goggles. *(Superseded: the project now uses `SILENT_IND=1` tuning and keeps AMT commands out of the code.)*

4. **If C:** you need your own way to load a DSP image (`cp.img` is signed). Without that, this path cannot move forward.

## 3b. Bench with a single VTX: what is already measured (2026‑12‑02)

Details and **[C]/[I]/[?]** tags in `docs/radio-bench.md` §6–7b. Summary:

- **Confirmed [C]:** the front end's raw IQ contains the VTX channel at the expected position: F1 (5740 MHz) appears at −5…−6 MHz from the 5745 MHz LO, so the buffer's frequency axis and the formula nf = MHz − 3186 are correct.
- **Confirmed [C]:** the radio searches with a fixed 3.07 s cycle (5 hops of 0.33 s alternating 5745/5839 MHz at 20 MHz and 1.4 s in narrow mode at 5766 MHz). Narrow mode happens without a VTX.
- **Confirmed [C]:** at 5745 MHz the gain index drops as the VTX gets closer (−45…−40 close; 16…21 far; 21…27 farther), consistent with an AGC. Unit and gain↔power curve **[?]** (distances and mW not measured).
- **Confirmed [C]:** with the signal present (minimum power), neither the frozen tail nor `dsch 1/1` appeared, which we did see in another test with a link; those two signs are not proof that there is a signal, only that there is recognised video.
- **Pending [?]:** absolute power (impossible without a signal generator or attenuators), cause of the goggles' spontaneous reboots, bursts at 5839 MHz.
- **Consequence for C [I]:** the receiver will have to work on the LO's 20 MHz IQ and centre the channel with a digital shift; the radio's AGC already moves the gain, so the demodulation DSP should not assume a fixed level.

## 3c. State of the receiver and viewer (2026‑12‑02)

- **Done [C]:** the receiver locks onto real video from a VTX (NTSC); parts of the picture can be seen in the dumps (confirmed by the person looking at them). The DSP program and its HAL pass a full test on the Mac against a simulated radio (`make test` in `analog/`).
- **Not done (at the time):** live picture on the goggles. Missing were (a) loading the DSP and (b) a viewer on the goggles that does not leave them unstable: they froze in 4 sessions. Details and ordered list in `analog/README.md`, "Final state of the viewer on the goggles and what is missing". *(Later solved by the 100 % Linux pipeline of §2c.)*

## 4. Files and tools

| Path | What it is |
|---|---|
| `analog/src/`, `analog/include/` | `analog_rx` receiver (FM + CVBS) |
| `analog/test/` | synthetic test bench, `run_capture` for real captures |
| `analog/probe/iq_probe.sh`, `iqloop.sh` | read-only dumps on the goggles (also in `/blackbox/`) |
| `analog/probe/iq_find.c`, `iqan.py`, `skirt.py`, `fmline.py`, `lines.py`, `finepsd.py`, `seg.py` | IQ analysis on the Mac |
| `analog/probe/rfcfg.py` | decodes the RF registers (frequency, bandwidth, gain) |
| `analog/probe/captures/` | real captures (no link, with a link, VTX on R3/A7/F6) |
