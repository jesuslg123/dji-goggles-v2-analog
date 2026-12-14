# analog-vrx (`wtfos-modloader`)

Clean-loading package for `libanalog_view.so` on DJI Goggles V2 with **wtfos**, avoiding the `/dev/watchdog` reboot that happened when `dji_gls_wm150_original` was restarted by hand.

## Installation

```bash
sh analog/view/build.sh
sh analog/view/wtfos/install.sh
```

## Live control (no reboot)

- **Choose the video source (`/blackbox/analog_view.mailbox`):**
  - `vring:0B6DA000` — Phase 4 continuous `video_ring_t` stream (7.68 MB/s `int8` → low-latency CVBS decoder at 60/50 fps).
  - `0B6DA000` (or `file:/blackbox/test.box`) — `frame_mailbox_t` mailbox.
  - `snap` — continuous `/dev/analog_fm` stream from `analog_dma.ko` when it is loaded; otherwise a mosaic of fast snapshots on the ARM with a `−1.5 MHz` DDC + IQ ÷2 filter.
- **Change channel live (`/blackbox/analog_view.ch`):**
  ```bash
  adb shell 'echo R1 > /blackbox/analog_view.ch'
  ```
  Updates the Mini‑OSD (`ANALOG R1 5658MHZ`) and runs `/blackbox/analog_tune R1` (RX-only, `SILENT_IND=1`).
- **Enable VSYNC wait (optional, not recommended):** `adb shell touch /blackbox/analog_view.vsync`. Measured on 2026‑12‑12: it drops presentation to ~1 frame/s.
- **Hide the plane and leave the loop:** `adb shell touch /blackbox/analog_view.stop`.
- **Log:** `/blackbox/analog_view.log`.

## Uninstall

```bash
sh analog/view/wtfos/uninstall.sh
```
