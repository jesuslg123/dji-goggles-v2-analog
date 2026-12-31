# analog-vrx (`wtfos-modloader`)

Clean-loading package for `libanalog_view.so` on DJI Goggles V2 with **wtfos**, avoiding the `/dev/watchdog` reboot that happened when `dji_gls_wm150_original` was restarted by hand.

## Installation

```bash
sh analog/view/build.sh
sh analog/view/wtfos/install.sh          # keeps the chosen video source
sh analog/view/wtfos/install.sh --auto   # and chooses the experimental automatic mode
```

The **Analog** menu entry needs `libmenu_hook.so`, which comes with the
wtfos-modloader package. Reboot the goggles after installing.

## As a wtfos package

One file for `opkg`, wtfos's package manager, instead of the installer. **Not installed on goggles yet**: `test_package.py` checks its
contents and scripts on the computer, without `opkg`. The whole way, with its checks, is in the skill
[`goggles-package`](../../../.claude/skills/goggles-package/SKILL.md).

GitHub makes it: every push to a pull request puts a link in a comment there, and a tag `vX.Y.Z` on `main` makes a release
([package.yml](../../../.github/workflows/package.yml)). By hand:

```bash
FM_DECIM=4 sh analog/kmod/build.sh && sh analog/view/build.sh
python3 -B analog/view/wtfos/package.py 0.1.0     # analog/view/dist/analog-vrx_0.1.0_pigeon-glasses-v2.ipk
```

Install, then turn the goggles **off and on** (a reboot alone may leave old DSP code in RAM):

```bash
adb push analog/view/dist/analog-vrx_0.1.0_pigeon-glasses-v2.ipk /tmp/
adb shell '/opt/bin/opkg install /tmp/analog-vrx_0.1.0_pigeon-glasses-v2.ipk'
```

- **After `install.sh`** the files are there already and belong to no package. [S] `opkg` then refuses, and wants `--force-overwrite` once.
- **Which goggles:** `preinst` refuses all but the Goggles V2 with firmware 10.05.20.64. The DSP and radio addresses are of that version.
- **Settings:** source and channel stay if they are set; otherwise `auto` and `R1`. Removing the package leaves them.
- **Update:** the same command with a higher version. **Remove:** `opkg remove analog-vrx`, then off and on. Use one way or the other,
  not `uninstall.sh` over a package.
- **On fpv.wtf:** its [repository](https://github.com/fpv-wtf/opkg-repo#adding-your-package) takes packages from the releases of a public
  GitHub project.

## Live control (no reboot)

- **Choose the video source (`/blackbox/analog_view.mailbox`):**
  - `vring:0B6E0000` — Phase 4 continuous `video_ring_t` stream (7.68 MB/s `int8` → low-latency CVBS decoder at 60/50 fps).
  - `0B6E0000` (or `file:/blackbox/test.box`) — `frame_mailbox_t` mailbox.
  - `snap` — continuous `/dev/analog_fm` stream from `analog_dma.ko` when it is loaded; otherwise a mosaic of fast snapshots on the ARM with a `−1.5 MHz` DDC + IQ ÷2 filter.
  - `auto` — **experimental**: loads our code into both XC4500 DSPs with `/blackbox/analog_dsp`, and puts everything back on leaving. Goes on as `snap` if it cannot ([docs](../../../docs/xc4500-hook-surface.md)).
  - `dsp` — records of the experimental XC4500 loop ([docs](../../../docs/xc4500-hook-surface.md#from-the-dsp-to-the-viewer)); the loop must be started separately.

  The file is read each time the viewer starts, but it must hold a live source at boot.
- **Change channel live (`/blackbox/analog_view.ch`):**
  ```bash
  adb shell 'echo R1 > /blackbox/analog_view.ch'
  ```
  Updates the Mini‑OSD (`ANALOG R1 5658MHZ`) and runs `/blackbox/analog_tune R1` (RX-only, `SILENT_IND=1`).
- **Enable VSYNC wait (optional, not recommended):** `adb shell touch /blackbox/analog_view.vsync`. Measured on 2026‑12‑12: it drops presentation to ~1 frame/s.
- **Use the better of the radio's two rings (off by default, not tried on the goggles yet):** `adb shell touch /blackbox/analog_view.antennas`, then open the view again. See [two-rings-best.md](../../../docs/two-rings-best.md).
- **Hide the plane and leave the loop:** `adb shell touch /blackbox/analog_view.stop`.
- **Leave analog mode and keep the standby (same as Back):** `adb shell touch /blackbox/analog_view.off`.
- **Log:** `/blackbox/analog_view.log`.

## Uninstall

```bash
sh analog/view/wtfos/uninstall.sh
```
