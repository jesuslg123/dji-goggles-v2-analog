# Watch /4 FM processing on the Cortex-A7 and XC4500 experiments

**[C]** The goggles ran the ARM tests below with synthetic input. The XC4500
experiments ran on a development computer. **[?]** DSP execution, timing,
live video and any reduction in Linux CPU use remain unverified.

## What took time on the A7

**[C]** Two user-space programs processed six seconds of changing synthetic
NTSC video on the single Cortex-A7. Watch /4 takes 30.72 million complex
IQ samples per second and produces 7.68 million FM samples per second.
Each row averages 6,000 one-millisecond slots. The timer covered processing
and scheduling delays. It excluded signal synthesis and the pixel checks.

| ARM implementation | FM and ring publication | Ring read and CVBS decode | Total per slot | Slots over 1 ms |
| --- | ---: | ---: | ---: | ---: |
| SIMD32 | 823 µs | 1,529 µs | 2,352 µs | 5,946 |
| Generated C99 | 1,918 µs | 1,523 µs | 3,441 µs | 6,000 |

**[C]** Each run decoded 359 fields, detected 59 brightness changes and
passed 60 color checks. The producer waited for the consumer. Neither run
used the live radio, a kernel module or the display.

**[I]** Even with FM computation removed, the combined ring read and CVBS
stage exceeded the 1 ms budget in this test. Profiling those two components
separately would help decide what to optimize. Zero ring overruns in this
sequential test cannot establish real-time playback.

**[C]** A separate paired test reused eight precomputed pseudorandom IQ
buffers. After 16 warm-up slots, it alternated which implementation ran
first every eight slots. Across three runs of 400 timed slots each, median
FM thread CPU time ranged from 740 to 744 µs for SIMD32 and 1,553 to
1,555 µs for generated C99. The test checked the FM output and the carried
state after each slot. This comparison excludes the ring and video decoder.

## Offline XC4500 work

**[C]** The host tests compare filtering, phase, gain transitions, missing
samples and signed 8-bit output with the portable Watch /4 reference.
They check continuity across groups of eight samples and chunks of 64.
The differential suite matched 524,224 FM samples and 4,096 state
snapshots. An additional replay of 16 archived snapshots matched 245,760
Q14 and packed samples, including gaps. One block was duplicated.
The snapshots do not form a continuous video recording.

**[C]** TRACE32 in simulator mode decoded four candidate instruction
listings, covering both selector layouts and two interpretations of the
repeat count. The host model checks the order of reads and writes,
table bounds, the shared intermediate buffer and the final return.
Keeping literals in unused registers reduced postprocessing constant
loads from 209 to 162 per chunk.

| Selector layout | Code bytes | Table bytes | Modeled packets per chunk |
| --- | ---: | ---: | ---: |
| Plain | 7,570 | 1,632 | 3,377 |
| Packed | 7,682 | 1,344 | 3,561 |

**[S]** The model assumes eight loop passes, immediate register writeback,
a particular lane order, byte increments and visibility of earlier stores.
**[I]** At an assumed 459 MHz, a 256-input chunk has a budget of 3,825
cycles. Packet counts alone do not account for dependencies, memory
stalls or caller overhead. **[?]** The faster layout on silicon is unknown.

**[C]** The generator produces offline test fragments and a host replay.
**[?]** There is no validated device runtime for these fragments. Do not
load generated packets onto goggles or write DSP program memory.

## Sample-rate observations

**[C]** In an earlier receiver test, 304 classifiable FM windows agreed
with the corresponding uniform 15.36 or 30.72 Msps configuration records.
Another 157 windows could not be classified. In a separate fast trace,
only 12 of 48,360 retained records indicated 5,745 MHz. Those records
appeared near six of ten transitions back to the lower sample rate.

**[I]** The pattern fits a transient during a rate change. **[?]** A retained
configuration cannot establish an actual retune or a periodic ping.
These multi-second rate changes also leave the short recurring gaps in
the IQ stream unexplained.

## Reproduce the checks

**[C]** Run the synthetic tests from the repository root with a C99
compiler, Make and Python 3. No goggles or capture files are required.

```sh
cd analog
make test
make xc-native-join-test
./build/xc_join_video --motion
```

**[C]** With the Android NDK installed, `sh probe/bench/build_a7_motion.sh`
builds four ARM programs under `build/a7-motion`. The build script performs
no device operations. The timing runs used `compare`, `paired`,
`simd32 --motion` and `generated --motion`. The motion stimulus uses
fixed-point oscillators with 4,096-entry tables. Compare results on the
same device under similar background load.

Set `NDK` or `ANDROID_NDK_HOME` to the NDK installation directory before
running the ARM build.

## Diagnosing a stalled picture

**[C]** The viewer counts accepted and failed frame submissions separately.
Experimental frame return tracking is disabled by default. Run
`make viewer-stats-test` in `analog` to check the counters and frame
lifecycle on the host. **[?]** A successful submission alone cannot tell
us whether the picture on the display changed.

**[C]** Three offline tools in `analog/probe` have synthetic test cases.
Use `fm_rate.py` to estimate the NTSC sample rate in successive windows,
`fm_repeats.py` to find repeated samples outside gaps and `scan_timing.py`
to inspect timing counters in saved logs.

## CVBS vectorisation and NEON FM

**[C]** A 6,000-block synthetic NTSC run on the Linux A7 initially measured
about 1.48 ms of CVBS work per 1 ms block. Sampling the decoder attributed
roughly half of that time to chroma mixing, filtering and UV output.
The updated NEON path handles Y/C separation, chroma mixing and filtering
in tiles, and UV interpolation. The tiled implementation averaged
1.15 ms for CVBS and 1.99 ms for the full loop in two repeat runs. Both runs
decoded 359 fields with 59 brightness changes, 60 colour checks and no
overruns. These timings exclude live RF and display.

**[C]** The ARM tests compared the SIMD and scalar Y/C, chroma and UV paths,
including clipped input values and short tails. The field-copy benchmark
measured the first handoff copy independently from display. With three
rotating buffers, it still had to update both line parities before reusing a
buffer.

Separate live measurements and the proposed two-worker split are in the
[radio RTOS notes](rf-rtos/README.md).
