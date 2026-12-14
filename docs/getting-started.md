# Getting started

From a fresh clone to analog video on your goggles. Read the
[safety section](../README.md#️-safety-first) first.

## 1. What you need

| Item | Notes |
|---|---|
| DJI Goggles V2 | Firmware **10.05.20.64** (V01.07.0000), DIY mode. Other versions are untested; please report results |
| Root + wtfos | Installed with [fpv.wtf](https://fpv.wtf/). `adb` must reach the goggles |
| An analog 5.8 GHz VTX | Any FPV VTX; note its band/channel (e.g. Raceband R1) |
| Computer | macOS or Linux, with a C compiler, `make` and Python 3 |
| Android NDK | For the viewer and tools (`armv7a-linux-androideabi23-clang`). Set `NDK=/path/to/ndk` if it is not under `~/Library/Android/sdk/ndk` or `~/Android/Sdk/ndk` |
| `arm-none-eabi-gcc` | For the kernel module (`brew install --cask gcc-arm-embedded` or `apt install gcc-arm-none-eabi`) |

## 2. Build and test on your computer

The DSP code runs on the host against a synthetic PAL/NTSC FM signal:

```bash
cd analog && make test
```

All tests should pass. Decoded frames are written to `analog/build/*.pgm`.

## 3. Build for the goggles

Kernel module (`analog/build/analog_dma.ko`). `FM_DECIM` picks the FM rate:
`3` = 10.24 Msps (default) or `4` = 7.68 Msps (lighter on the CPU):

```bash
sh analog/kmod/build.sh
```

> **Known issue:** this module's SIMD32 demodulator does not yet keep up live
> (measured 6 of 15 MB/s at `FM_DECIM=4`). For a working picture today, build
> the module from commit `d753681` (5.12 Msps, black and white):
> `git checkout d753681 -- analog/kmod && sh analog/kmod/build.sh`,
> then `git checkout HEAD -- analog/kmod`.

Viewer and tools (`analog/view/dist/`: `libanalog_view.so`, `analog_tune`,
`stream_consumer`, …):

```bash
sh analog/view/build.sh
```

## 4. Install

With the goggles connected over USB:

```bash
sh analog/view/wtfos/install.sh
```

This installs the viewer as a wtfos-modloader preload, the tuning tool in
`/blackbox/`, and the kernel module with an init script that loads it at
boot. Set `ADB_SERIAL=...` if more than one device is connected.

Select the live source and a channel before rebooting (example: Raceband 1).
`snap` reads the continuous `/dev/analog_fm` stream from the kernel module;
without this file the viewer only shows a static test image:

```bash
adb shell 'echo snap > /blackbox/analog_view.mailbox'
```

```bash
adb shell 'echo R1 > /blackbox/analog_view.ch'
```

Reboot the goggles. The viewer waits in standby. Start it by selecting
**Built-in AV** in the top menu (needs a menu hook at `/opt/lib/libmenu_hook.so`,
which `install.sh` links when present), from the wtfos app launcher entry **analog-vrx**, or from your
computer:

```bash
adb shell touch /blackbox/analog_view.start
```

While it runs, the 5D joystick switches channel (short Up/Down) and band
(long Up/Down), and Back leaves. You can also change channel by writing a new
one to `/blackbox/analog_view.ch`.

## 5. Check what is happening

```bash
adb shell cat /blackbox/analog_view.log
```

```bash
adb shell cat /blackbox/analog_view.stats
```

Hide the plane and stop the viewer loop:

```bash
adb shell touch /blackbox/analog_view.stop
```

## 6. Uninstall

```bash
sh analog/view/wtfos/uninstall.sh
```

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
