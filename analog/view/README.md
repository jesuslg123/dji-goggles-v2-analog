# analog_view: showing a picture on the Goggles V2

Test mod for the analog receiver's **image output**. It shows a greyscale frame (PGM) on the screens. Later it will receive frames from the receiver running on the radio.

> **Review note (2026‑12‑08):** see [../../docs/session-2026-12-08-findings-and-architecture.md](../../docs/session-2026-12-08-findings-and-architecture.md).
> - **Cause of the hangs/reboots after ~6 s identified [C/I]:** `libduml_hal.so` / `libduml_frwk.so` open `/dev/watchdog` (`Watchdog_Init`/`Watchdog_Feed`) and only hand the watchdog back to the kernel when exiting on `SIGINT`; stopping `dji_gls_wm150` and starting `dji_gls_wm150_original` by hand from `adb` breaks the watchdog cycle and `RCCommon`. It must always be loaded through `wtfos-modloader`.
> - **Latency and refresh stability:** `analog_view.c` currently allocates `2 × 4.66 MB` but calls `push_frame` only once on `fb[0]` and overwrites `va[0]` live with `mem_sync` every 8 ms. It should change to **real double-buffering** (`fb[0]` ↔ `fb[1]`, `768 × 480/576` NV12 = ~550–660 KB per buffer) synchronised with `duss_hal_display_wait_sync_signal`.
> - **Mailbox address:** do not use `0x11F00000` (it overwrites `.data` of `XC4500 #1`); use `0x0B6E0000`.

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## Result (2026‑12‑02)

**[C] It works.** With the mod loaded in the goggles' UI, the test card decoded by `analog_rx` (`analog/build/clean.pgm`, 720 × 576) **shows on the screens**, confirmed by the user. `push_frame` returns 0 and the UI keeps working.

## How it works

Same method as [fpv-wtf/msp-osd](https://github.com/fpv-wtf/msp-osd) (`jni/hw/dji_display.c`, `jni/displayport_osd_shim.c`), reimplemented without copying code (msp-osd is GPL‑3):

1. It is loaded **inside `dji_gls_wm150_original`**. The UI holds `/dev/dmi_display_tx` exclusively, so a separate app cannot draw (tested with `test_disp`).
2. It hooks two functions of `libduml_hal.so`:
   - `duss_hal_mem_alloc`: the first call yields the UI's ion handle;
   - `duss_hal_display_aquire_plane`: when the UI acquires its plane 5, it yields the display instance.
3. Its own thread waits for those handles (in the test they arrived after 1.1 s) and:
   - acquires an extra plane (`aquire_plane` with mode 6 on V2, requested id 6);
   - configures blending: `is_enable 1`, `blending_alg 1`, `order 2`, no global alpha, `voffset 575`;
   - allocates 2 ion buffers of `0x473100` bytes (1440 × 810 × 4) and maps them;
   - draws into buffer 1, copies it to 0 and does **a single `push_frame`** of buffer 0. Later updates are written straight into buffer 0, which the hardware keeps reading.
4. Format on V2: `DUSS_PIXFMT_RGBA8888_GOGGLES_V2` = **20012**, 1440 × 810, stride 5760. Bytes per pixel: **B, G, R, inverted A** (0 = opaque, 255 = transparent).

| Fact | Certainty |
|---|---|
| `duss_frame_buffer` structure: starts with `duss_object { int ref_count; void *lock; void (*on_released)(); }`. Without `ref_count`, `push_frame` reads the format as a buffer and the UI crashes (`SIGSEGV` in `duss_hal_mem_get_size(0x4e2c)`) | [C] tombstone of the first attempt |
| The picture is fitted to the plane's full height (810 rows) and centred | [C] seen by the user / [S] exact placement in each eye |
| What plane mode 6 and the `voffset` value do exactly on V2 | [?] |

## Trying it by hand

> Superseded for normal use: load it with wtfos-modloader ([wtfos/README.md](wtfos/README.md), [docs/getting-started.md](../../docs/getting-started.md)). Starting the UI by hand breaks the watchdog cycle (see the note above).

```bash
./build.sh
```

```bash
adb push dist/libanalog_view.so /tmp/libanalog_view.so
```

```bash
adb push ../build/clean.pgm /blackbox/analog_view.pgm
```

Stop the normal UI and start one with the mod. The `adb` session must stay open: if it closes, the hand-started UI dies.

```bash
adb shell 'setprop dji.glasses_wm150_service 0; sleep 3; cd /system/bin; LD_PRELOAD=/tmp/libanalog_view.so exec dji_gls_wm150_original -g -f'
```

To go back to normal (with modloader, msp-osd, etc.):

```bash
adb shell 'kill $(busybox pidof dji_gls_wm150_original); sleep 3; setprop dji.glasses_wm150_service 1'
```

Mod log: `/blackbox/analog_view.log`. The picture lasts `ANALOG_VIEW_SECONDS` (45 s) and then the plane is hidden. Pixel mode in `/blackbox/analog_view.cfg`: `rgba` (default, 1440 × 810), `nv12` (720 × 576 centred) or `y8` (not supported by the display).

**Notes:**

- Starting `dji_gls_wm150_original` by hand does not load the wtfos mods (msp-osd, low-band). For normal use it has to be packaged for modloader and checked to coexist with msp-osd, which hooks the same functions and uses the same plane id.
- The UI's video channel can be followed with `GlassVideoChnlUIManager::setNextVideoChannel` (1 playback, 3 live video, 4 AV‑IN, according to msp-osd).

## Formats and memory (2026‑12‑02, on hardware)

| Fact | Certainty | Evidence |
|---|---|---|
| The extra plane accepts **NV12** (`DUSS_PIXFMT_YUV8_SP420_YUV` = 2) at 720 × 576, stride 768, unscaled: the card looks smaller and centred | [C] | seen by the user, `push_frame` 0 |
| `DUSS_PIXFMT_SINGLE_PLANE_8BIT` (40000, luma only) **is not supported** | [C] | `push_frame` −1001 |
| The mod's ion buffers are at physical memory **0x18825000 and 0x18C99000**, the same addresses across two different boots, outside the device tree's ion zones (0x13F00000–0x17300000, 0x1B300000–0x1B700000) | [C] | mod log |
| That memory is read by the display engine (R7 side) from the physical address Linux passes it, so radio-side bus masters reach it | [I] | `push_frame` works with those buffers |
| Whether the radio's DSPs can address that memory | [?] | DSP address map unknown |
| **Linux can map the modem's DDR** with `mmap` of `/dev/mem` (read only); `/dev/fmem` does not support `mmap` | [C] | `physmap` on 0x0B6DA000 and 0x11A00000, data identical to `dd` |
| Copying from that mapped DDR: **~54 MB/s** (with or without `O_SYNC`) → 7.7 ms per 720 × 576 luma frame, ~19 % of a core at 25 fps | [C] | `physmap ... bench` |

`physmap.c` is the tool for those measurements (read only; use only addresses from the `sdrs_log` regions).

## Radio → Linux frame exchange (design)

Option chosen **[S]**, because it does not require the radio to know Linux addresses:

1. The receiver on the radio writes each frame (720 × 576 luma, 8 bits) into a ring of 2–3 frames inside **modem DDR** controlled by its own firmware. A header goes in front with magic, width, height, stride, a per-frame sequence counter and frame-ready.
2. The Linux mod maps that area with `/dev/mem`, polls the counter (e.g. every 5 ms) and copies the luma of the latest complete frame into the Y plane of the displayed **NV12** buffer. Chroma is fixed at 128 and `push_frame` is done once.
3. Measured cost on Linux: ~8 ms of copying per frame.

Pending **[?]**: which modem DDR address the custom radio firmware will use for that ring. It must be an area the stock firmware does not use, or that the custom firmware reserves. The convention (fixed address and header format) is set once the radio code exists.

## Next step

Connect it to the receiver following the design above as soon as there is radio code writing frames.

## Modes with the receiver (2026‑12‑02)

`/blackbox/analog_view.mailbox` chooses where frames come from:

| File contents | Mode | Status |
|---|---|---|
| (does not exist) | static frame from `/blackbox/analog_view.pgm` or test pattern, 45 s | **[C]** works |
| `HEXADDR` (0x0B6DA000, 0x11A00000 or 0x11F00000, 4 KB aligned) | live: copies the most recent frame from the DSP mailbox (`include/frame_mailbox.h`) | builds; cannot be tested without the DSP **[?]** |
| `file:/path` | live from a file (with `dist/mailbox_feed` as a fake radio) | the line was seen moving; then the goggles hung **[C]** |
| `snap` | snapshots: reads the IQ buffer, decodes on the ARM and draws rotating strips | unverified **[?]** |

`touch /blackbox/analog_view.dvr` gives the record button to the DVR, which cannot record yet ([dvr.md](../../docs/dvr.md)).
With `/blackbox/analog_view.autorec` too, a recording starts by itself when video comes.

Stop: `touch /blackbox/analog_view.stop`. Log: `/blackbox/analog_view.log` (every 2–3 s). `touch /blackbox/analog_view.nosync` disables per-frame cache sync (faster). See the reliability status in `analog/README.md`, "Final state of the viewer".

*Current behaviour (later than this table): `snap` reads the continuous `/dev/analog_fm` stream from `analog_dma.ko` when it is loaded, and `vring:0B6DA000` reads a baseband video ring; see [wtfos/README.md](wtfos/README.md) and [docs/getting-started.md](../../docs/getting-started.md).*
