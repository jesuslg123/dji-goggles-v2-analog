# Analog FPV on DJI Goggles V2

Receive **analog 5.8 GHz FPV video (FM, PAL/NTSC)** on DJI Goggles V2 using
their **internal radio**: no external receiver, no AV-IN cable. The radio is
tuned in receive-only mode, two of the radio's own DSPs demodulate the signal and
draw the picture, and Linux only finds the lines.

[![Goggles screen filmed with a phone: Betaflight OSD over analog video, R1 5658 MHz](docs/img/goggles_live_r1.jpg)](docs/img/goggles_live_r1.mp4)

*The goggles' screen filmed with a phone on 2026-12-27, an NTSC camera on R1 (click for the 5 s video, without sound).
At the start, false colours show in the middle of the fan for a moment.*

> **Status: experimental, not flyable yet.** It works in colour on real hardware, but it was tested on one pair of
> goggles only, and the delay from camera to screen has not been measured.

## ⚠️ Safety first

Read this before running anything on your goggles.

- **Receive only.** Every radio path in this project tunes with DJI's own
  transmit-silence flag (`SILENT_IND = 1` with the official broadcast/VT
  config). Nobody has measured the RF output yet. Never use
  the AMT factory commands (`0x602` / `0x605` / `0x607`); pull requests that
  add transmit features will not be accepted.
- **Some memory reads reboot the goggles.** Use only the tools of this project and the addresses they read
  ([list](AGENTS.md#guardrails)).
- **It runs our code on two of the radio's DSPs.** It writes only to RAM and puts back what it changed when you leave;
  turning the goggles off clears the rest. Tried on one firmware version only.
- **Load the viewer through wtfos-modloader**, never by killing and
  restarting `dji_gls_wm150` by hand: the DJI service owns `/dev/watchdog`
  and the goggles reboot a few seconds later.
- You use this at your own risk. It is not affiliated with or endorsed by DJI.

## What works today

Measured on Goggles V2, firmware 10.05.20.64, with an NTSC camera on R1:

| | |
|---|---|
| Fields shown | 60 per second, in colour |
| Lines drawn wrong or left out | 0 of 18 million, in 19 minutes |
| CPU busy | 45 to 48 %; 57 % without a signal |
| From the DSP taking the signal to the line drawn | half within 0.7 ms, slowest of 899 lines 4.2 ms |
| Leaving, entering again, changing channel | work without a reboot |

| Part | State |
|---|---|
| RX-only tuning to any 5.8 GHz channel (`analog_tune`, e.g. `R1`) | ✅ tuning confirmed, TX silence flag set; RF output never measured |
| Composite decoder: sync, PAL/NTSC auto-detect, colour (NV12) | ✅ host-tested; NTSC colour on hardware with `auto`, black and white with the 5.12 Msps module |
| FM demodulation and line drawing on both XC4500 DSPs (`auto`) | [C] NTSC, on one pair of goggles. PAL lines are still drawn by Linux [?] not tried live |
| On-screen viewer `analog_view` (wtfos mod), **Analog** in the top menu, channel/band switching with the 5D joystick | ✅ |

## Current limitations

- **Total delay not measured.** Our own part is about 0.7 ms; the camera, its transmitter and the display are not in that.
- **Weak signal.** The picture fills with snow, and the radio's gain stays where it was at the start.
- **One setup tested.** One pair of goggles and mostly one NTSC camera. PAL, other firmware and long sessions are open.

## How it works

```
VTX (FM, 5.8 GHz)
  → goggles' radio, tuned RX-only
  → XC4500 #0: takes the IQ, demodulates FM, 7.68 Msps records in RAM
  → analog_view on Linux: finds lines, levels and colour phase
  → XC4500 #1: draws each line straight into the frame the display reads
```

## Documentation

| Document | Topic |
|---|---|
| [priorities.md](docs/priorities.md) | What to do next, in order: open pull requests, tests and features |
| [to-try-on-goggles.md](docs/to-try-on-goggles.md) | Each test and feature in detail: steps, limits, measurements |
| [xc4500-hook-surface.md](docs/xc4500-hook-surface.md) | Our code on both XC4500 DSPs: how it runs beside DJI's, and every measurement |
| [ceva-offload.md](docs/ceva-offload.md) | Offline XC4500 experiments and Cortex-A7 synthetic benchmarks |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | The radio's receive chain from antenna to screen, with evidence |
| [firmware-reference.md](docs/firmware-reference.md) | Firmware versions, radio partitions, how to get them and their SHA‑256 |
| [getting-started.md](docs/getting-started.md) | Build, install, run and report |

The code is in [`analog/`](analog/README.md), and older research notes are in [`docs/`](docs/). Notes mark each claim as **[C]** confirmed,
**[I]** inferred, **[S]** assumed or **[?]** unknown. DJI's firmware is not included.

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
sh analog/view/wtfos/install.sh --auto
```

```bash
adb shell 'echo R1 > /blackbox/analog_view.ch'
```

Reboot the goggles, then start the viewer from the top menu (**Analog**)
or with `adb shell touch /blackbox/analog_view.start`.

This runs our code on the radio's DSPs: read the [safety section](#️-safety-first) first.

The mod can also be made as [one `opkg` package](analog/view/wtfos/README.md).

## Contributing

Testing on your goggles is what helps most. The [open pull requests](https://github.com/jesuslg123/dji-goggles-v2-analog/pulls) are written and
tested on a computer, but none has run on the goggles: [what to try, in order](docs/priorities.md). Then see
[CONTRIBUTING.md](CONTRIBUTING.md).

This project was made with much help from AI coding assistants. If you use one here, point it at [AGENTS.md](AGENTS.md).

## License

[GPL-2.0-only](LICENSE). DJI and other trademarks belong to their owners.
