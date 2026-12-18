# AGENTS.md

Analog 5.8 GHz FPV receiver for DJI Goggles V2: the goggles' own radio is tuned
receive-only, `analog/kmod` pulls IQ from radio SRAM and FM-demodulates it,
`analog/view` decodes composite video and draws it. Layout and status:
[README.md](README.md).

## Guardrails

These protect real hardware and the project. Hold them even when a task seems
to need otherwise; stop and ask the human instead.

- **Receive only.** Tune with `analog_tune` (`SILENT_IND = 1`). Transmit paths
  and the AMT factory commands (`0x602`, `0x605`, `0x607`) stay out of the code.
- **Safe addresses only.** Physical `0x10420000` (TZASC), radio SRAM at or
  past `0xFAF00000` and the XC4500 program memory (PTCM, `0xF9200000`; treat
  `0xF8A00000` the same) reboot the goggles when read from Linux. Read only
  ranges the code already reads; a range merely named in `docs/` is not proof
  that Linux may read it.
- **Never write DSP program memory.** One word written to XC4500 PTCM through
  the R7 and restored ~2 s later was followed by a reboot within ~20 s.
- **Goggles are shared hardware.** Running anything over `adb` (push, insmod,
  reboot, tuning) needs the human's go-ahead each session; build and host-test
  freely.
- **DJI files stay out of git**: binaries, decrypted modules, rootfs, long
  disassembly, unit RF calibration. Refer to them by name and SHA-256
  ([docs/firmware-reference.md](docs/firmware-reference.md)).

## Build and check

- Host tests, run before and after every change in `analog/src`,
  `analog/include` or `analog/kmod`: `cd analog && make test` must end with
  `all passed`. It includes `test_kmod_sim`, which runs the module's own
  `kmod/fm_slot.h` and `kmod/analog_neon.c` against a simulated radio: keep
  per-slot producer logic in `fm_slot.h` so the bench exercises it.
  `make iq-ring-test` is timing-sensitive (real-rate writer thread): run it alone on an idle machine.
- Kernel module: `sh analog/kmod/build.sh` (Watch /3 or /4; Scan /4 or /6 for
  build and offline comparison). Live tuning uses watch mode with `SILENT_IND=1`.
  The script fails if VFP/NEON code leaks outside `analog_neon.c`: keep all NEON there, entered only through `fm_neon_demod()`.
- Viewer and tools: `sh analog/view/build.sh` (needs the Android NDK; set `NDK`).

## Constraints you cannot see from the code

- **One Cortex-A7 core** runs Linux, DJI's UI, the module and the viewer. CPU
  is the bottleneck, not memory bandwidth: AXI-DMA was tried and rejected
  (~8 % saving). Float NEON demodulation at the raw 30.72 Msps rate is too slow;
  so is the SIMD32 demod of `167f95a` live (6 of 15 MB/s at `FM_DECIM=4`).
  The scalar 5.12 Msps module from `d753681` is the last one measured to keep up;
  `sh analog/kmod/build.sh --scalar-5m12` builds it with the weak-signal patch.
- **The radio stops writing the IQ ring ~3 ms every ~20 ms** (~15 % of air
  time). The module fills pauses with `CVBS_GAP_SAMPLE` (-32768) so the stream
  stays time-continuous; the decoder coasts through them. Software cannot
  recover that signal.
- **AGC gain steps are not signal loss**: all three gain states carry video
  and colour burst. Look for dropouts in the demodulator and relock logic.
- `analog/src` is freestanding: integers only, no `malloc`, no `libm`, no
  64-bit division. It must keep building for host, ARM and the CEVA DSPs.
- `/blackbox/analog_view.vsync` makes the viewer present ~1 frame/s; leave it off.
- Measure on hardware by checking the picture actually changes (offline dump
  over >5 s), not only fields/s counters: a frozen-picture bug once looked
  like a speed-up.

## Writing docs and commits

- Tag every claim **[C]** confirmed (hardware or binary), **[I]** inferred,
  **[S]** assumed, **[?]** unknown, and say how it was measured. An agent's
  reasoning alone is never [C].
- Write docs, comments and commit messages in English.
- New source files start with `SPDX-License-Identifier: GPL-2.0-only`.
- Commit messages say what was tested on the goggles and what was not, and end
  with the `Co-Authored-By` trailer of the assisting agent.
