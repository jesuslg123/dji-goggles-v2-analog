# Getting started

From a fresh clone to analog video on your goggles. Read the
[safety section](../README.md#️-safety-first) first.

## 1. What you need

| Item | Notes |
|---|---|
| DJI Goggles V2 | Firmware **10.05.20.64** (V01.07.0000), DIY mode. Other versions are untested; please report results |
| Root + wtfos | Installed with [fpv.wtf](https://fpv.wtf/). `adb` must reach the goggles |
| `wtfos-modloader` package | Loads the viewer into DJI's UI, and its `libmenu_hook.so` makes the **Analog** menu entry (**Built-in AV** in installations before 2026-12-31). **[C]** Version 0.2.2 |
| An analog 5.8 GHz VTX | Any FPV VTX; note its band/channel (e.g. Raceband R1) |
| Computer | macOS or Linux, with a C compiler, `make`, Python 3 and `adb` |
| Android NDK | For the viewer and tools (`armv7a-linux-androideabi23-clang`). Set `NDK=/path/to/ndk` if it is not under `~/Library/Android/sdk/ndk` or `~/Android/Sdk/ndk` |
| `arm-none-eabi-gcc` | For the kernel module (`brew install --cask gcc-arm-embedded` or `apt install gcc-arm-none-eabi`) |

## 2. Build and test on your computer

The DSP code runs on the host against a synthetic PAL/NTSC FM signal:

```bash
cd analog && make test
```

All tests should pass. Decoded frames are written to `analog/build/*.pgm`.
For the automatic mode there are two more:

```bash
cd analog && make dsp-auto-test draw-view-test dvr-view-test
```

## 3. Build for the goggles

Kernel module (`analog/build/analog_dma.ko`). `FM_DECIM` picks the FM rate:
`3` = 10.24 Msps (default) or `4` = 7.68 Msps (lighter on the CPU, and the one
on the goggles where `auto` was tested):

```bash
FM_DECIM=4 sh analog/kmod/build.sh
```

**[C]** Watch /4 NEON (build with `FM_DECIM=4`) sustained 14.53–14.77 MB/s
in live reads. The colour viewer remained CPU-limited. See the
[measurement conditions](rf-rtos/README.md). For the tested live monochrome
path, build the scalar 5.12 Msps module.

```bash
sh analog/kmod/build.sh --scalar-5m12
```

Its source is `analog/kmod/analog_dma_scalar.c`, which does not blank weak
but usable signal, as an earlier version did. **[C]** In separate 30 s windows
on Goggles V2 with an NTSC VTX on R1, the kernel's `sq_ms` counter measured
7,256 ms of amplitude-based blanking with the original module and 16 ms with
this one. The radio's own pauses (`fill`) were similar: 4,389 and
4,194 ms.

Viewer and tools (`analog/view/dist/`: `libanalog_view.so`, `analog_tune`,
`stream_consumer`, …), with the loader `analog_dsp` and the DSP code
`analog_dsp.img` for the automatic mode. The DSP code is made by scripts of this
repository; no CEVA tools and no DJI files are needed:

```bash
sh analog/view/build.sh
```

## 4. Install

With the goggles connected over USB:

```bash
sh analog/view/wtfos/install.sh
```

This installs the viewer as a wtfos-modloader preload, the tuning tool, the DSP
loader and its code in `/blackbox/`, and the kernel module with an init script
that loads it at boot. It checks each copy, and it says what is missing: the
kernel module, the menu library, the source or the channel. Set
`ADB_SERIAL=...` if more than one device is connected.

Select the live source and a channel before rebooting (example: Raceband 1).
Without a source the viewer only shows a static test image.

| Source | What it does |
|---|---|
| `snap` | Linux reads the `/dev/analog_fm` stream of the kernel module and draws the picture |
| `auto` | **Experimental.** Analog loads our code into both XC4500 DSPs when it opens and puts everything back when it closes. If it cannot, it goes on as `snap`, so install the kernel module too |

**[C]** `auto` has run on one pair of goggles, firmware V01.07.0000, with an NTSC
camera, for 19 minutes: 60 fields/s in colour with about half the CPU free.
**[?]** Other firmware, PAL, and longer sessions. It writes only to RAM. If the picture or
the goggles hang, turn them off and write `snap` before you open Analog
again. See the [measurements](xc4500-hook-surface.md).

```bash
adb shell 'echo snap > /blackbox/analog_view.mailbox'
```

or, for the automatic mode:

```bash
adb shell 'echo auto > /blackbox/analog_view.mailbox'
```

and the channel:

```bash
adb shell 'echo R1 > /blackbox/analog_view.ch'
```

With `auto` the radio is tuned 3 MHz beside the channel, which removes grain and false colours. A second
word sets another offset in MHz, for example `R1 0`.

`sh analog/view/wtfos/install.sh --auto` installs and chooses `auto` in one go.

**Reboot the goggles**: until then the old viewer, or none, is loaded. The new
one waits in standby. Start it by selecting **Analog** in the top menu. The
entry comes from `analog-vrx.desktop` and wtfos-modloader's
`/opt/lib/libmenu_hook.so`, which `install.sh` links into DJI's UI. Or start it from your computer:

```bash
adb shell touch /blackbox/analog_view.start
```

While it runs, the 5D joystick switches channel (short Up/Down) and band
(long Up/Down), and holding Back for a second leaves. You can also change channel by writing a new
one to `/blackbox/analog_view.ch`.

## 5. Check what is happening

```bash
adb shell cat /blackbox/analog_view.log
```

```bash
adb shell cat /blackbox/analog_view.stats
```

With `auto`, the log says `core #0 runs, core #1 runs` when both DSPs work, and
`core #0 put back, core #1 put back` after you leave. The stats start with
`draw=dsp`. If the log says `the DSPs cannot be used now` or `no records from
the DSP`, you are looking at `snap`.

Hide the plane and stop the viewer loop:

```bash
adb shell touch /blackbox/analog_view.stop
```

## 6. Uninstall

```bash
sh analog/view/wtfos/uninstall.sh
```

Then reboot. It removes everything `install.sh` copied and the viewer's
settings. It leaves the log, and the link to wtfos-modloader's menu library,
which other mods may use.

## Reporting a problem

Open an issue with the bug template and include:

- goggles firmware version and wtfos version;
- VTX model, channel, power, camera (PAL/NTSC);
- `/blackbox/analog_view.log` and `/blackbox/analog_view.stats`;
- if possible, a short IQ or FM capture (see
  [analog/probe/README.md](../analog/probe/README.md)).

## Going further

- [analog/README.md](../analog/README.md): the DSP pipeline and its tests.
- [analog/probe/README.md](../analog/probe/README.md): probes and capture tools.
- [docs/firmware-reference.md](firmware-reference.md): getting DJI's
  firmware from your own goggles to follow the reverse-engineering notes.
