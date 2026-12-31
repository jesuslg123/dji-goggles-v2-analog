# Contributing

Thanks for helping bring analog FPV to the DJI Goggles V2. You don't need to
be a DSP or reverse-engineering expert: testing on your own hardware is one of
the most useful things you can do.

## Ways to help

- **Test and report.** Different VTXs, cameras (PAL/NTSC), channels, power
  levels, firmware versions. Use the *Hardware report* issue template.
- **Captures.** Short IQ or FM captures of real signals are gold for working on
  the decoder without goggles. See [analog/probe/README.md](analog/probe/README.md).
- **DSP and performance.** Sync recovery, colour decoding, AGC dropout
  handling, keeping everything inside one Cortex-A7 core.
- **Reverse engineering.** The radio AGC, the capture pauses, other radio
  commands. Use the *Research finding* template.
- **Docs.** Clearer explanations, corrections and re-measurements of the
  research notes in `docs/`. Docs are written in English.

## Ground rules

1. **Receive only.** No code that makes the goggles transmit, and no use of
   the AMT factory commands. Respect the address ranges in the
   [guardrails](AGENTS.md#guardrails).
2. **No DJI files.** Do not add DJI binaries, decrypted modules, full
   disassembly listings or the goggles' rootfs. Short quotes inside an
   analysis are fine. Reference files by name and SHA-256
   ([docs/firmware-reference.md](docs/firmware-reference.md)).
3. **No unit-specific data.** RF calibration (`rf_nvram`), serial numbers and
   keys from your goggles stay private.
4. **Say how sure you are.** In docs and issues, tag claims with
   **[C]** confirmed (binary or hardware), **[I]** inferred, **[S]** assumed,
   **[?]** unknown, and say how you measured.

## AI-assisted contributions

Welcome, on the same terms as any other: you have read and checked what you
submit, you can explain it, and the PR says what was tested on hardware and
what was not. Keep the `Co-Authored-By` trailer your tool adds. Agents working
in this repo follow [AGENTS.md](AGENTS.md).

## Development workflow

1. Fork the repo and create a branch from `main`.
2. Run the host tests before and after your change:
   ```bash
   cd analog && make test
   ```
3. If you touch `analog/kmod` or `analog/view`, make sure they still build
   (`sh analog/kmod/build.sh`, `sh analog/view/build.sh`), and say in the PR
   whether you tested on goggles, with which VTX and what you saw
   (`/blackbox/analog_view.stats` numbers help).
4. Keep pull requests focused: one fix or feature each. Describe the problem,
   the change and how you checked it.
5. Large files (captures over ~1 MB) go in a release asset or an external
   link, not in git.

## Code style

- C99, 4-space indentation, no tabs, `snake_case`.
- `analog/src` must stay portable and freestanding: integer-only, no dynamic
  allocation, no `libm`; it builds for the host, the goggles' ARM and
  (eventually) the radio DSPs.
- `analog/kmod`: no VFP/NEON outside `analog_neon.c` (the build script checks
  this).
- New source files start with `SPDX-License-Identifier: GPL-2.0-only`.

## License

By contributing you agree that your contribution is licensed under
[GPL-2.0-only](LICENSE), like the rest of the project.

## Conduct

Be kind and constructive. See [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
