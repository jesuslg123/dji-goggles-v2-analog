# Analog FPV on DJI Goggles V2

Receive **analog 5.8 GHz FPV video (FM, PAL/NTSC)** on DJI Goggles V2 using
their **internal radio**: no external receiver, no AV-IN cable. The radio is
tuned in receive-only mode. In the newer mode, two of the radio's own DSPs
demodulate the signal and draw the picture, and Linux only finds the lines. In
the older one, a kernel module and the goggles' ARM CPU do all of it.

[![Goggles screen filmed with a phone: Betaflight OSD over analog video, R1 5658 MHz](docs/img/goggles_live_r1.jpg)](docs/img/goggles_live_r1.mp4)

*An early version on the goggles' screen, filmed with a phone (click for the
7 s video). It was black and white and kept breaking up. The current version
shows colour at 60 fields/s; there is no newer video here yet.*

> **Status: experimental, not flyable yet.** It works end to end on real
> hardware, now in colour, but it has been tested on one pair of goggles
> only, and latency from camera to screen has not been measured. See [Current limitations](#current-limitations).
> The faster line search and drawing are in `main` since 2026-12-31. They ran on the goggles, but these checks are still open: a close look at the
> picture, the signal coming back after a loss, and changing channel ([list](docs/priorities.md)).
> We are looking for help: see [Contributing](#contributing).

## ⚠️ Safety first

Read this before running anything on your goggles.

- **Receive only.** Every radio path in this project tunes with DJI's own
  transmit-silence flag (`SILENT_IND = 1` with the official broadcast/VT
  config). Nobody has measured the RF output yet. Never use
  the AMT factory commands (`0x602` / `0x605` / `0x607`); pull requests that
  add transmit features will not be accepted.
- **Some memory reads reboot the goggles.** Reading physical `0x10420000`
  trips the TrustZone controller (`f0480000.tzasc`), and reading the radio
  SRAM at or beyond `0xFAF00000` or the DSP program memory at `0xF9200000`
  reboots too (treat `0xF8A00000` the same). One write to DSP
  program memory through the R7 was followed by a reboot, cause unknown. Stick to the tools and ranges the code uses.
- **The automatic mode runs our code on two of the radio's DSPs.** It writes
  only to RAM and puts back what it changed when you leave; turning the
  goggles off clears the rest. It refuses to start if the DSPs are not in the state it
  knows, but that has only been tried on one firmware version.
- **Load the viewer through wtfos-modloader**, never by killing and
  restarting `dji_gls_wm150` by hand: the DJI service owns `/dev/watchdog`
  and the goggles reboot a few seconds later.
- You use this at your own risk. It is not affiliated with or endorsed by DJI.

## What works today

Measured on Goggles V2, firmware 10.05.20.64, DIY mode, wtfos. There are two
ways to run it, chosen by one file on the goggles
([how](docs/getting-started.md#4-install)):

- **`snap`**: Linux does all the work, with the kernel module. The older way.
- **`auto`** (experimental): two of the radio's DSPs demodulate and draw, and
  Linux only finds the lines. Falls back to `snap` if the DSPs cannot be used.

[C] Measured on 2026-12-27 and 28 with `auto`, an NTSC camera on R1:

| | `auto` |
|---|---|
| Fields shown | 60 per second, in colour |
| Lines drawn wrong or left out | 0 of 18 million, in 19 minutes |
| CPU busy | 45 to 48 %; 57 % without a signal (all of it when Linux drew the picture) |
| From the DSP taking the signal to the line drawn | half within 0.7 ms, slowest of 899 lines 4.2 ms |
| Leaving, entering again, changing channel | work without a reboot |

The 19 minutes and the changes of channel were tried with the version before the faster line search. `auto` tunes 3 MHz
beside the channel, which removes grain and false colours; another offset can be [set](docs/getting-started.md#4-install).

| Part | State |
|---|---|
| RX-only tuning to any 5.8 GHz channel (`analog_tune`, e.g. `R1`) | ✅ tuning confirmed, TX silence flag set; RF output never measured |
| IQ capture from the radio's SRAM ring (30.72 Msps) by `analog_dma.ko` | ✅ ~390 MB/s in kernel |
| FM demodulation in the kernel module, continuous stream on `/dev/analog_fm` | [C] Scalar 5.12 Msps works with live monochrome video. Watch /4 NEON sustained 14.53–14.77 MB/s in live reads. [?] Sustained colour presentation. |
| Composite decoder: sync, PAL/NTSC auto-detect, colour (NV12) | ✅ host-tested; NTSC colour on hardware with `auto`, black and white with the 5.12 Msps module |
| FM demodulation and line drawing on both XC4500 DSPs (`auto`) | [C] NTSC, on one pair of goggles. PAL lines are still drawn by Linux [?] not tried live |
| On-screen viewer `analog_view` (wtfos mod), **Analog** in the top menu, channel/band switching with the 5D joystick | ✅ |

## Current limitations

Where help is most needed, roughly in order of impact.

1. **Signal breaks and jumps with `snap`.** Live, the picture tears into
   horizontal bands, loses lock and jumps several times per second (video
   above). With `auto` the picture held for a 19 minute session, with some
   short corrections of the line position. Two causes are known:
   - **Capture pauses [C]:** the radio stops writing its IQ ring for ~3 ms
     every ~20 ms, so ~15 % of the signal is never captured. The module fills
     the gaps so timing is kept, but those lines are lost.
   - **Live vs offline [C]:** decoding the same `/dev/analog_fm` stream
     offline relocks far less than the live viewer. Why is still open
     (read latency, bus contention with the display, CPU starvation [?]).
2. **Total latency not measured [?].** With `auto`, our own processing adds
   about 0.7 ms (table above). The camera, its transmitter and the goggles'
   display are not in that figure. With `snap` there are more buffers (1 ms IQ
   slots, the module's FM ring, 4 ms reads), and the viewer can fall behind and
   skip fields. Flying needs well under ~25 ms; we don't know where it stands. A glass-to-glass
   measurement (LED or stopwatch filmed through both camera and goggles at
   high frame rate) is a very welcome first contribution.
3. **One Cortex-A7 core [C].** Linux, DJI's UI, the kernel demodulator and
   the viewer share one core. `auto` leaves about half of it free. With `snap`, the 5.12 Msps scalar module produced live
   monochrome video. Watch /4 NEON kept up in live FM reads, and the colour
   viewer remained CPU-limited. See the [RTOS measurements](docs/rf-rtos/README.md)
   and the [build options](docs/getting-started.md).
4. **Weak or noisy signal [I].** With a weak VTX the picture fills with
   snow. With no signal at all `snap` uses the whole CPU, `auto` 57 % [C].
   No de-emphasis is applied (real VTX pre-emphasis is unknown [?]).
5. **Only one setup tested.** One pair of goggles (firmware 10.05.20.64,
   DIY mode), mostly a BetaFPV Air65 (NTSC) on R1 and one PAL drone. Other
   firmware, VTXs and cameras are untested.
6. **Integration [S].** Starting the viewer needs files under `/blackbox`
   and the menu hook of wtfos-modloader; there is no settings UI. The longest
   session looked at was 19 minutes; the temperature was not measured.

Details and measurements: [docs/analog-status.md](docs/analog-status.md).

## How it works

```
VTX (FM, 5.8 GHz)
  → goggles' radio, tuned RX-only (analog_tune, via DJI's own message bus)
  → IQ ring in radio SRAM 0xFAD76780 (30.72 Msps, 3 × 1 ms slots)
  → analog_dma.ko: kthread copies the ring, demodulates FM (ARMv7 SIMD), /dev/analog_fm
  → analog_view (wtfos mod inside the DJI UI): CVBS decode → NV12 → display plane
```

That is `snap`. With `auto` the DSPs do the heavy parts:

```
VTX (FM, 5.8 GHz)
  → goggles' radio, tuned RX-only
  → XC4500 #0: takes the IQ, demodulates FM, 7.68 Msps records in RAM
  → analog_view on Linux: finds lines, levels and colour phase
  → XC4500 #1: draws each line straight into the frame the display reads
```

The details and measurements are in
[docs/xc4500-hook-surface.md](docs/xc4500-hook-surface.md).

## Repository layout

| Path | What it is |
|---|---|
| [`analog/src`, `analog/include`](analog/README.md) | Portable DSP: FM discriminator, decimating FIR, composite (CVBS) decoder, IQ ring and frame mailbox formats |
| [`analog/kmod`](analog/kmod/) | `analog_dma.ko`: IQ capture and in-kernel FM demodulator |
| [`analog/view`](analog/view/README.md) | `analog_view`: the on-goggles viewer, plus the [wtfos package](analog/view/wtfos/README.md) |
| [`analog/probe`](analog/probe/README.md) | Hardware probes, tuning tool, capture scripts, IQ analysis, summaries of captures; the generators of the DSP code |
| [`analog/view/analog_dsp.c`](analog/view/analog_dsp.c) | Loads our DSP code for `auto`, and puts everything back |
| `analog/hal` | Hardware abstraction for running on the radio's DSPs (research, not used by the Linux pipeline) |
| `analog/test` | Host tests: synthetic PAL/NTSC FM signal generator and pipeline tests |
| `analog/tools` | Generators for FIR coefficients and FM tables |
| [`docs/`](docs/) | Research notes (see [below](#research-notes)), [firmware reference](docs/firmware-reference.md) |

### Research notes

- [Radio RTOS offload](docs/rf-rtos/README.md) records the experimental workers and live Watch /4 measurements.
- [Watch and scan measurements](docs/neonlightzz-port.md) describes the scan timing experiments and offline replay.

| Document | Topic |
|---|---|
| [priorities.md](docs/priorities.md) | What to do next, in order: open pull requests, tests and features |
| [to-try-on-goggles.md](docs/to-try-on-goggles.md) | Each test and feature in detail: steps, limits, measurements |
| [xc4500-hook-surface.md](docs/xc4500-hook-surface.md) | Our code on both XC4500 DSPs: how it runs beside DJI's, and every measurement |
| [ceva-offload.md](docs/ceva-offload.md) | Offline XC4500 experiments and Cortex-A7 synthetic benchmarks |
| [analog-status.md](docs/analog-status.md) | Overall status: what is known, what was measured on the bench, open bottlenecks |
| [analog-implementation-plan.md](docs/analog-implementation-plan.md) | The original 5-phase plan for a low-latency internal analog mode |
| [session-2026-12-08-findings-and-architecture.md](docs/session-2026-12-08-findings-and-architecture.md) | Critical review (2026‑12‑08): CEVA section map, safe Broadcast/Silent tuning, bug fixes, low-latency architecture |
| [session-2026-12-14-r7-silent-bw.md](docs/session-2026-12-14-r7-silent-bw.md) | Why silent tuning is fixed at 20 MHz / 30.72 Msps |
| [neonlightzz-comparison.md](docs/neonlightzz-comparison.md) | Comparison with `goggles-v2-analog-sdr`, and the radio's 15.36 Msps scan ring measured on our goggles |
| [native-expert-questions.md](docs/native-expert-questions.md) | Nine open questions for anyone who knows this radio |
| [goggles3-references.md](docs/goggles3-references.md) | Comparison with Goggles 3 projects (`OpenDJI-Analog`, `fuck-visor`) and the X1643 AGC findings |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | The radio's receive chain from antenna to screen, with evidence |
| [dvr.md](docs/dvr.md) | Recording to the SD card: what is known and what is missing |
| [radio-bench.md](docs/radio-bench.md) | What can be observed of the radio on a receive-only test bench |
| [firmware-reference.md](docs/firmware-reference.md) | Firmware versions, radio partitions, how to get them and their SHA‑256 |
| [getting-started.md](docs/getting-started.md) | Build, install, run and report |
| `docs/img/` | Captures of decoded video, from the first lines to the live screen |

DJI's firmware is **not** included. To follow the reverse-engineering notes,
get the files from your own goggles: [docs/firmware-reference.md](docs/firmware-reference.md).

## Getting started

You need goggles rooted with [fpv.wtf](https://fpv.wtf/) and the **wtfos-modloader** package,
which also provides the menu hook. Quick version (full guide:
[docs/getting-started.md](docs/getting-started.md)):

```bash
cd analog && make test
```

```bash
FM_DECIM=4 sh analog/kmod/build.sh
```

```bash
sh analog/view/build.sh
```

```bash
sh analog/view/wtfos/install.sh
```

```bash
adb shell 'echo snap > /blackbox/analog_view.mailbox; echo R1 > /blackbox/analog_view.ch'
```

Reboot the goggles, then start the viewer from the top menu (**Analog**)
or with `adb shell touch /blackbox/analog_view.start`.

To try the experimental mode on the DSPs, install with
`sh analog/view/wtfos/install.sh --auto` instead, or write `auto` in place of
`snap`. Read the [safety section](#️-safety-first) first.

Instead of the script, the mod can also be one package for `opkg`, which goes on and off the goggles in one piece:
[how to make and install it](analog/view/wtfos/README.md). GitHub makes one for each pull request too. There is no
release yet.

## Open pull requests

Written and tested on a computer. **None has run on the goggles**, so each needs somebody to try it. What is missing for
each, and the order we suggest: [docs/priorities.md](docs/priorities.md).

| Pull request | What it does |
|---|---|
| [#5](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/5) `field-length` | Corrects a field length that was learnt one line too short |
| [#6](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/6) `weak-sync` | Finds the vertical sync in noise |
| [#7](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/7) `relearn-5ms` | Picture back sooner after a jump of the signal level |
| [#8](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/8) `viewer-loop` | Fewer system calls in the viewer |
| [#9](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/9) `short-delay` | When Linux comes late, goes on with the newest video |
| [#10](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/10) `pal` | PAL drawn by the DSP, in colour |
| [#11](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/11) `big-picture` | Bigger picture, 50 to 100 %, never deformed. On top of #10 |
| [#12](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/12) `strip-menu` | A menu above the bigger picture, and a question before leaving. On top of #11 |
| [#13](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/13) `shorter-kernel` | The same demodulation in less time on the DSP |
| [#14](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/14) `antenna-sum` | Adds both receive rings of the radio |
| [#15](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/15) `antenna-best` | Takes the better ring. Plan B for #14 |
| [#16](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/16) `mode-load` | Measures the CPU of DJI's menu, AV IN and our viewer |
| [#17](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/17) `gain-control` (draft) | Sets the radio's receive gain ourselves, off by default |
| [#18](https://github.com/jesuslg123/dji-goggles-v2-analog/pull/18) `dvr` (draft) | Records to the SD card; the compressor is still missing. On top of #10 |

## Documentation conventions

Research docs tag every claim with how sure we are:
**[C]** confirmed (binary or hardware), **[I]** inferred, **[S]** assumed,
**[?]** unknown. Please keep using them.

## How this was built

This project was developed with substantial help from AI coding assistants
(Claude). They helped write the code, analyse captures and binaries, and draft
the docs; commits they helped with carry a `Co-Authored-By: Claude` line.
Every **[C]** claim was checked on real hardware or in the binaries; anything
tagged **[I]**, **[S]** or **[?]** has not been, so treat it as a lead, not a
fact. Independent reviews and re-measurements are especially welcome.
If you use an AI agent here, point it at [AGENTS.md](AGENTS.md). There are three
skills for it: [`goggles-dev`](.claude/skills/goggles-dev/SKILL.md) to change, try and
measure the code, [`goggles-install`](.claude/skills/goggles-install/SKILL.md) to
install the mod so it runs without a computer, and
[`goggles-package`](.claude/skills/goggles-package/SKILL.md) to make and install it as one wtfos package.

## Contributing

Contributions of every size are welcome: testing on your goggles and VTX,
captures, DSP ideas, reverse engineering, improving the docs.
Start with [CONTRIBUTING.md](CONTRIBUTING.md) and the list of
[what to do next](docs/priorities.md).

## License

[GPL-2.0-only](LICENSE). DJI and other trademarks belong to their owners.
