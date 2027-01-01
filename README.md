# Analog FPV on DJI Goggles V2

Watch **analog 5.8 GHz video** on your DJI Goggles V2 with nothing plugged in: no receiver module, no AV cable.
The goggles' own radio picks up the signal, and you open it from the top menu.

[![Goggles screen filmed with a phone: Betaflight OSD over analog video, R1 5658 MHz](docs/img/goggles_live_r1.jpg)](docs/img/goggles_live_r1.mp4)

*Filmed through the goggles with a phone. Click for the 5 s video.*

> **Experimental: do not fly with it yet.** It works on one pair of goggles, and nobody has measured the delay from
> camera to screen.

## What you get

- Live analog video in colour, 60 fields per second, with an NTSC camera.
- An **Analog** entry in the goggles' top menu.
- Change channel and band with the joystick.
- Leave and go back to the normal goggles without a reboot.

**Not there yet:** PAL has not been tried live in this version. A weak signal gives a snowy picture. There is no recording.

## Before you start

- **Only for Goggles V2 with firmware V01.07.0000** (10.05.20.64). Other versions are untested.
- **Things can go wrong.** This runs our own code on the goggles' radio chip. It changes only memory that is cleared when you turn the
  goggles off, but the installer also copies files that stay until you uninstall. You use it at your own risk.
- **If the picture or the goggles hang,** turn them off and on.
- **Receive only.** Every radio path in this project tunes with DJI's own
  transmit-silence flag (`SILENT_IND = 1` with the official broadcast/VT
  config). Nobody has measured the RF output yet. Never use
  the AMT factory commands `0x602` / `0x607`. `0x605` is only for the receive
  gain, through `gain_set` ([docs/gain-control.md](docs/gain-control.md)), and
  has not run on the goggles yet; pull requests that
  add transmit features will not be accepted.

This project is not affiliated with or endorsed by DJI.

## Install

There is no ready-made download yet, so you build it on a computer with macOS or Linux.

**You need:**

- Goggles rooted with [fpv.wtf](https://fpv.wtf/), with the `wtfos-modloader` package installed.
- An analog 5.8 GHz video transmitter and camera.
- `adb`, `make`, a C compiler, Python 3, the Android NDK and `arm-none-eabi-gcc`
  ([how to get them](docs/getting-started.md#1-what-you-need)).

1. Build it, from the project's folder:

   ```bash
   FM_DECIM=4 sh analog/kmod/build.sh && sh analog/view/build.sh
   ```

2. Connect the goggles by USB and install:

   ```bash
   sh analog/view/wtfos/install.sh --auto
   ```

3. Choose your channel, for example R1:

   ```bash
   adb shell 'echo R1 > /blackbox/analog_view.ch'
   ```

4. Reboot the goggles.

Something not working? See the [full guide](docs/getting-started.md).

## Use it

Turn on your video transmitter and choose **Analog** in the top menu.

| Joystick | What it does |
|---|---|
| Up / Down, short press | Change channel |
| Up / Down, long press | Change band |
| Back | Leave |

To remove it, run this and reboot the goggles:

```bash
sh analog/view/wtfos/uninstall.sh
```

## Help the project

**Trying it on your goggles is what helps most.** Tell us how it went, good or bad, in an
[issue](https://github.com/jesuslg123/dji-goggles-v2-analog/issues), with your firmware, camera and channel.

PAL in colour, a bigger picture and other improvements are written, but nobody has tried them on goggles yet. They are in the
[open pull requests](https://github.com/jesuslg123/dji-goggles-v2-analog/pulls), and this is
[what to try first](docs/priorities.md). To change the code, start with [CONTRIBUTING.md](CONTRIBUTING.md).

## For developers

Two of the radio's DSPs do the heavy work: one turns the radio signal into video, the other draws the picture. Linux only
finds where each line starts.

<details>
<summary>State of each part, and documents</summary>

**[C]** means confirmed, **[I]** inferred, **[S]** assumed and **[?]** unknown.

| Part | State |
|---|---|
| RX-only tuning to any 5.8 GHz channel (`analog_tune`, e.g. `R1`) | ✅ tuning confirmed, TX silence flag set; RF output never measured |
| Composite decoder: sync, PAL/NTSC auto-detect, colour (NV12) | ✅ host-tested; NTSC colour on hardware with `auto`, black and white with the 5.12 Msps module |
| FM demodulation and line drawing on both XC4500 DSPs (`auto`) | [C] NTSC, on one pair of goggles. PAL lines are still drawn by Linux [?] not tried live |
| On-screen viewer `analog_view` (wtfos mod), **Analog** in the top menu, channel/band switching with the 5D joystick | ✅ |

| Document | Topic |
|---|---|
| [priorities.md](docs/priorities.md) | What to do next, in order: open pull requests, tests and features |
| [to-try-on-goggles.md](docs/to-try-on-goggles.md) | Each test and feature in detail: steps, limits, measurements |
| [gain-control.md](docs/gain-control.md) | Our own gain control: what the firmware does, the algorithm and the plan |
| [xc4500-hook-surface.md](docs/xc4500-hook-surface.md) | Our code on both XC4500 DSPs: how it runs beside DJI's, and every measurement |
| [ceva-offload.md](docs/ceva-offload.md) | Offline XC4500 experiments and Cortex-A7 synthetic benchmarks |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | The radio's receive chain from antenna to screen, with evidence |
| [firmware-reference.md](docs/firmware-reference.md) | Firmware versions, radio partitions, how to get them and their SHA‑256 |
| [getting-started.md](docs/getting-started.md) | Build, install, run and report |

The code is in [`analog/`](analog/README.md). DJI's firmware is not included.

</details>

Made with much help from AI coding assistants. If you use one here, point it at [AGENTS.md](AGENTS.md).

## License

[GPL-2.0-only](LICENSE). DJI and other trademarks belong to their owners.
