---
name: goggles-dev
description: Develop and debug the analog receiver of DJI Goggles V2 - change the viewer, decoder, kernel module or DSP code, try it on the goggles, and measure. Use for a code change, a picture, CPU, latency or DSP fault, or a health check of running goggles.
---

# Develop and debug

The loop: reproduce on the computer, fix, test, and only then try it on the goggles. Hold the guardrails in
[AGENTS.md](../../../AGENTS.md); every `adb` step needs the human's go-ahead in this session, and the human reboots the goggles.
To put a finished version on for good, use the `goggles-install` skill.

## 1. Find the part

| Part | Where | Its test (`cd analog && make …`) |
|---|---|---|
| Decoder: sync, levels, colour | `analog/src`, `analog/include` | `test` |
| Kernel module | `analog/kmod` | `test` (runs `fm_slot.h` and the NEON code) |
| Viewer, and drawing by DSP | `analog/view/analog_view.c`, `include/xc_draw.h` | `draw-view-test` |
| DSP loader | `analog/view/analog_dsp.c` | `dsp-auto-test` |
| DSP programs | `analog/probe/xc_*.py`, packed by `xc_image.py` | `xc-native-join-test`, and `python3 -B probe/test_xc_live_run.py` |

What is known about the DSPs, with every measurement, is in [xc4500-hook-surface.md](../../../docs/xc4500-hook-surface.md):
search it before you decide that something is new.

## 2. Reproduce on the computer

For the picture, work on a recording of the real signal. `analog/probe/feed_record.c` saves up to 30 s while the video runs with `auto`
(build it like `analog_dsp` in `view/build.sh`; write to `/blackbox`, 11.5 MB/s). Then, in `analog`:

```bash
make build/xc_feed_offline build/fm_offline
build/xc_feed_offline IN.rec build/x.raw video && build/fm_offline build/x.raw 7680000 ntsc build/x
```

`fm_offline` holds 400 fields, so cut longer recordings at a multiple of 96 bytes. Recordings stay in `analog/build/`, out of git.

Make a test fail for the reported reason, then fix the code. `test/test_dsp_auto.c` runs the real viewer and loader against made-up
goggles: when hardware does something they do not, teach it to them first, so the old code goes red.

`make test` must exit 0 with `all passed` before and after the change, and the part's own test must pass.

## 3. Try it on the goggles

Build with `sh analog/view/build.sh` or `FM_DECIM=4 sh analog/kmod/build.sh`, and install as in `goggles-install`, saving the old viewer or `analog_dsp.img` first.

| Changed | Takes effect |
|---|---|
| `libanalog_view.so` | after a **reboot**: DJI's UI keeps the old one loaded until then |
| `analog_dsp` | the next time Analog opens |
| `analog_dsp.img` | after the goggles are turned **off and on**, if its code changed: the old code stays in RAM, the loader refuses to write over it, and `auto` falls back to `snap` |
| `analog_dma.ko` | after a reboot |
| `/blackbox/analog_view.mailbox` | the next time Analog opens; must hold a live source at boot |
| `/blackbox/analog_view.ch` | at once |

Drive it without the menu. Each command is one empty file:

```bash
adb shell touch /blackbox/analog_view.start   # open
adb shell touch /blackbox/analog_view.off     # close, keep the standby
```

Reload the viewer only by reboot. Killing or restarting `dji_gls_wm150` reboots the goggles through the watchdog.

**New DSP code goes through a RAM trial before it is installed.** A cold start first, with Analog left closed, so that the code goes to
blank memory. Each stage only if the one before passes:

1. One line: `probe/xc_line_stub.py` builds it, `probe/xc_line_run.sh` runs it. Every byte must be the simulator's.
2. 64 slots with the DMA: the loop at the addresses of `xc_image.py`, run by `probe/xc_draw_run.sh`. Every byte again, and the time per line.
3. Live video: all pieces of `xc_image.py`, run by `probe/xc_live_run.sh viewer`. Then install, and check that `analog_dsp` starts it.

The scripts restore entries and radio; what you loaded into DSP data memory you put back yourself. The kernel refuses bind mounts, so a file
cannot be tried from `/tmp` over the installed one. The whole run, with its criteria, is in
[to-try-on-goggles.md](../../../docs/to-try-on-goggles.md#the-new-code-on-the-goggles).

## 4. Look

```bash
python3 -B .claude/skills/goggles-dev/health.py       # 10 s; only reads
adb shell cat /blackbox/analog_view.log
```

For a session with several tests, a page on the computer shows the load once a second and compares the tests by name:

```bash
python3 -B analog/tools/live_panel/panel.py --simulate   # made-up goggles, no adb
python3 -B analog/tools/live_panel/panel.py              # the real ones, once Start is pressed: needs the human's go-ahead
```

It only reads: Linux, DSP #1's time per line, fields, signal level and the counters below. DSP #0, the R7 and the radio DSP publish no load.
[I] It should cost the goggles under 1 %, as a reading starts no program there; not measured yet. The page shows its own cost.

Reference with `auto`, NTSC, 2026-12-28: CPU busy 45 to 49 %, viewer thread 27 % (without signal 57 and 37 %), 60 fields/s, `line_us` 40.0, DJI process 134 to 135 MB, 58 threads.

| Field of the stats | Meaning |
|---|---|
| `draw=dsp`, `src=dsp` | the DSPs work; anything else is Linux |
| `bad`, `left_out` | lines refused or not drawn: must be 0 |
| `skipped`, `lost`, `overruns` | Linux came late. A few at the start or at a channel change are normal; growth is not |
| `relocks` | small shifts of the line position, mostly reception |
| `losses`, `locked=0` | signal lost: ask whether the drone or camera was off before looking for a bug |

`analog/probe/draw_delay.c` measures the time from the DSP taking the signal to the line drawn, live. It is built by hand; its command line is
that of `analog_dsp` in `view/build.sh`.

Traps met here:

- **Stale viewer.** A run once measured the old code because nobody had rebooted. Check `viewer:` in the health output first.
- **The measurement is the load.** There is one CPU core. A shell loop left behind on the goggles took 40 % of it: keep checks short, and look
  in `ps` for your own leftovers when a figure jumps.
- **`line_us` is DSP time.** Faster DSP code leaves the CPU of Linux as it was: that falls only when work moves off Linux.
- **Counters are not a picture.** Ask the human what they see; a frozen picture once had good counters.
- **`core #1 NOT FINISHED`** in the log means that DSP memory was not put back. It is a bug even when the picture was fine.

## 5. Record

Write the result with its tag ([C], [I], [S], [?]) and how it was measured in the document of that part. The commit says what ran on the goggles
and what did not.
