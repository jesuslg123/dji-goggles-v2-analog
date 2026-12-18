# Analog FPV on DJI Goggles V2

Receive **analog 5.8 GHz FPV video (FM, PAL/NTSC)** on DJI Goggles V2 using
their **internal radio**: no external receiver, no AV-IN cable. The radio is
tuned in receive-only mode, raw IQ samples are pulled from its memory by a
small Linux kernel module, and the goggles' ARM CPU demodulates FM and decodes
composite video in real time.

[![Goggles screen filmed with a phone: Betaflight OSD over analog video, R1 5658 MHz](docs/img/goggles_live_r1.jpg)](docs/img/goggles_live_r1.mp4)

*The goggles' screen today, filmed with a phone (click for the 7 s video).
The Betaflight OSD is readable, but the picture is black and white, noisy,
and keeps breaking up and jumping.*

> **Status: experimental, not flyable yet.** It works end to end on real
> hardware, but the picture breaks up and jumps, and latency has never been
> measured. See [Current limitations](#current-limitations).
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
  reboots too (treat `0xF8A00000` the same). Writing DSP program memory was
  also followed by a reboot. Stick to the tools and ranges the code uses.
- **Load the viewer through wtfos-modloader**, never by killing and
  restarting `dji_gls_wm150` by hand: the DJI service owns `/dev/watchdog`
  and the goggles reboot a few seconds later.
- You use this at your own risk. It is not affiliated with or endorsed by DJI.

## What works today

Measured on Goggles V2, firmware 10.05.20.64, DIY mode, wtfos.

| Part | State |
|---|---|
| RX-only tuning to any 5.8 GHz channel (`analog_tune`, e.g. `R1`) | ✅ tuning confirmed, TX silence flag set; RF output never measured |
| IQ capture from the radio's SRAM ring (30.72 Msps) by `analog_dma.ko` | ✅ ~390 MB/s in kernel |
| FM demodulation in the kernel module, continuous stream on `/dev/analog_fm` | [C] Scalar 5.12 Msps works with live monochrome video. Watch /4 NEON sustained 14.53–14.77 MB/s in live reads. [?] Sustained colour presentation. |
| Composite decoder: sync, PAL/NTSC auto-detect, colour (NV12) | ✅ host-tested; black and white on hardware at 5.12 Msps |
| On-screen viewer `analog_view` (wtfos mod), channel/band switching with the 5D joystick | ✅ ~43 fps presented |

## Current limitations

Where help is most needed, roughly in order of impact.

1. **Signal breaks and jumps.** Live, the picture tears into horizontal
   bands, loses lock and jumps several times per second (video above).
   Two causes are known:
   - **Capture pauses [C]:** the radio stops writing its IQ ring for ~3 ms
     every ~20 ms, so ~15 % of the signal is never captured. The module fills
     the gaps so timing is kept, but those lines are lost.
   - **Live vs offline [C]:** decoding the same `/dev/analog_fm` stream
     offline relocks far less than the live viewer. Why is still open
     (read latency, bus contention with the display, CPU starvation [?]).
2. **Latency not measured [?].** Nothing has measured camera-to-screen
   latency yet. The path adds buffering at several points (1 ms IQ slots,
   the module's FM ring, 4 ms reads in the viewer, decode, display), and
   the viewer can fall behind the ring and then skip fields. Flying needs
   well under ~25 ms; we don't know where it stands. A glass-to-glass
   measurement (LED or stopwatch filmed through both camera and goggles at
   high frame rate) is a very welcome first contribution.
3. **One Cortex-A7 core [C].** Linux, DJI's UI, the kernel demodulator and
   the viewer share one core. The 5.12 Msps scalar module produced live
   monochrome video. Watch /4 NEON kept up in live FM reads, and the colour
   viewer remained CPU-limited. See the [RTOS measurements](docs/rf-rtos/README.md)
   and the [build options](docs/getting-started.md).
4. **Weak or noisy signal [I].** With a weak VTX the picture fills with
   snow; with no signal at all the decoder free-runs and uses the whole CPU.
   No de-emphasis is applied (real VTX pre-emphasis is unknown [?]).
5. **Only one setup tested.** One pair of goggles (firmware 10.05.20.64,
   DIY mode), mostly a BetaFPV Air65 (NTSC) on R1 and one PAL drone. Other
   firmware, VTXs and cameras are untested.
6. **Integration [S].** Starting the viewer needs files under `/blackbox`
   and a menu hook; there is no settings UI, and no long sessions (>15 min)
   have been run.

Details and measurements: [docs/analog-status.md](docs/analog-status.md).

## How it works

```
VTX (FM, 5.8 GHz)
  → goggles' radio, tuned RX-only (analog_tune, via DJI's own message bus)
  → IQ ring in radio SRAM 0xFAD76780 (30.72 Msps, 3 × 1 ms slots)
  → analog_dma.ko: kthread copies the ring, demodulates FM (ARMv7 SIMD), /dev/analog_fm
  → analog_view (wtfos mod inside the DJI UI): CVBS decode → NV12 → display plane
```

## Repository layout

| Path | What it is |
|---|---|
| [`analog/src`, `analog/include`](analog/README.md) | Portable DSP: FM discriminator, decimating FIR, composite (CVBS) decoder, IQ ring and frame mailbox formats |
| [`analog/kmod`](analog/kmod/) | `analog_dma.ko`: IQ capture and in-kernel FM demodulator |
| [`analog/view`](analog/view/README.md) | `analog_view`: the on-goggles viewer, plus the [wtfos package](analog/view/wtfos/README.md) |
| [`analog/probe`](analog/probe/README.md) | Hardware probes, tuning tool, capture scripts, IQ analysis, real captures |
| `analog/hal` | Hardware abstraction for running on the radio's DSPs (research, not used by the Linux pipeline) |
| `analog/test` | Host tests: synthetic PAL/NTSC FM signal generator and pipeline tests |
| `analog/tools` | Generators for FIR coefficients and FM tables |
| [`docs/`](docs/) | Research notes (see [below](#research-notes)), [firmware reference](docs/firmware-reference.md) |

### Research notes

- [Radio RTOS offload](docs/rf-rtos/README.md) records the experimental workers and live Watch /4 measurements.
- [Watch and scan measurements](docs/neonlightzz-port.md) describes the scan timing experiments and offline replay.

- [Radio RTOS offload](docs/rf-rtos/README.md) records the experimental workers and live Watch /4 measurements.
- [Watch and scan measurements](docs/neonlightzz-port.md) describes the scan timing experiments and offline replay.

| Document | Topic |
|---|---|
| [ceva-offload.md](docs/ceva-offload.md) | Offline XC4500 experiments and Cortex-A7 synthetic benchmarks |
| [analog-status.md](docs/analog-status.md) | Overall status: what is known, what was measured on the bench, open bottlenecks |
| [analog-implementation-plan.md](docs/analog-implementation-plan.md) | The original 5-phase plan for a low-latency internal analog mode |
| [session-2026-12-08-findings-and-architecture.md](docs/session-2026-12-08-findings-and-architecture.md) | Critical review (2026‑12‑08): CEVA section map, safe Broadcast/Silent tuning, bug fixes, low-latency architecture |
| [session-2026-12-14-r7-silent-bw.md](docs/session-2026-12-14-r7-silent-bw.md) | Why silent tuning is fixed at 20 MHz / 30.72 Msps |
| [neonlightzz-comparison.md](docs/neonlightzz-comparison.md) | Comparison with `goggles-v2-analog-sdr`, and the radio's 15.36 Msps scan ring measured on our goggles |
| [native-expert-questions.md](docs/native-expert-questions.md) | Nine open questions for anyone who knows this radio |
| [goggles3-references.md](docs/goggles3-references.md) | Comparison with Goggles 3 projects (`OpenDJI-Analog`, `fuck-visor`) and the X1643 AGC findings |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | The radio's receive chain from antenna to screen, with evidence |
| [radio-bench.md](docs/radio-bench.md) | What can be observed of the radio on a receive-only test bench |
| [firmware-reference.md](docs/firmware-reference.md) | Firmware versions, radio partitions, how to get them and their SHA‑256 |
| [getting-started.md](docs/getting-started.md) | Build, install, run and report |
| `docs/img/` | Captures of decoded video, from the first lines to the live screen |

DJI's firmware is **not** included. To follow the reverse-engineering notes,
get the files from your own goggles: [docs/firmware-reference.md](docs/firmware-reference.md).

## Getting started

Quick version (full guide: [docs/getting-started.md](docs/getting-started.md)):

```bash
cd analog && make test
```

```bash
sh analog/kmod/build.sh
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

Reboot the goggles, then start the viewer from the top menu (**Built-in AV**)
or with `adb shell touch /blackbox/analog_view.start`.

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
If you use an AI agent here, point it at [AGENTS.md](AGENTS.md).

## Contributing

Contributions of every size are welcome: testing on your goggles and VTX,
captures, DSP ideas, reverse engineering, improving the docs.
Start with [CONTRIBUTING.md](CONTRIBUTING.md) and the issues labelled
`good first issue`.

## License

[GPL-2.0-only](LICENSE). DJI and other trademarks belong to their owners.
