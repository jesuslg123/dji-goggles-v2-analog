<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Radio RTOS offload on the Goggles V2

**[?] Deployment status.** The two workers are experimental and have been
checked in host simulations and freestanding ARMv7 builds. Launching the
worker in the stock radio RTOS and receiving moving video through it still
need hardware validation. The normal viewer continues to use the Linux
receiver.

## Architecture

- **[C, firmware analysis]** The V01.07 DIY radio firmware runs its display
  service on a second Cortex-A7 with NEON. Its LCDC service accepts NV12 plane
  buffers and returns consumed frames asynchronously. See the
  [firmware reference](../firmware-reference.md) for the module hashes.
- **[C, source and host simulation]** Phase 1 follows the three-slot IQ ring on
  the radio core, demodulates FM and publishes a 7.68 Msps signed 8-bit stream
  in shared DDR. Linux consumes it and handles CVBS decoding and display.
- **[C, source and host simulation]** Phase 2 decodes CVBS and queues NV12
  buffers directly on the radio core. The host mock covers buffer returns,
  display plane selection and stopping the worker.
- **[C, source]** The current DDR base is `0x0B6E0000`, with the control
  block at `0x0BAE2000`. The earlier base overlaps a header that changed
  during read-only hardware scans.

## Performance evidence

| Measurement | Result | Conditions |
|---|---:|---|
| Scalar SIMD32 FM bridge | 601.8 µs per 1 ms block | 6,000 synthetic blocks on the Linux A7, no live radio SRAM or display |
| Four-wide NEON FM bridge | 371.6 µs per 1 ms block | Same benchmark, within 1 output LSB of SIMD32 |
| Watch /4 NEON kernel reader | 14.53–14.77 MB/s | Two live reader windows of 5.28 s and 2.08 s |
| Watch /4 with colour viewer | 4.71 MB/s consumed, 154 overruns | 30 s hardware counters, with Linux CPU idle at 0% |

**[C]** The first two results came from `bench_r7_bridge.c`. The live
figures came from reads of `/dev/analog_fm` and the module and viewer
counters. **[I]** The viewer is still the bottleneck in that live run.
The synthetic bridge benchmark gives a CPU budget estimate for offload.
**[?]** The radio RTOS scheduling budget, display ABI behaviour and sustained
motion are unmeasured.

## Reproduce the host checks

```sh
make -C analog video-ring-test
```

**[C, build]** With the ARM bare-metal tools on PATH, this target also
checks that the Cortex-A7 bundle has no unresolved symbols.

**[?] Before a hardware run.** Validate DMA recovery after a full ring
rotation, the pre-pause sample masking in Phase 1, and MMU restoration on
exit. Hardware work requires the operator's go-ahead.
