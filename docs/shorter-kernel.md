# A shorter FM kernel for live video

XC4500 #0 turns each chunk of 256 IQ samples into 64 bytes of video every 8.33 us. This makes the same video in less time.
**Tested on the PC only; nothing of this has run on the goggles.** It changes `analog_dsp.img`, the image that the viewer loads.

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## Result

| [C, host] | Before | Now |
|---|---|---|
| Kernel, packets per chunk | 2,334 | 1,703 |
| Core #0 in the interpreter, of 8.33 us per chunk | 6.98 us (84 %) | **5.36 us (64 %)** |
| Longest time with interrupts off | 6.61 us | 5.01 us |

- The video is byte for byte the same [C, host]: `test_xc_native_fast.py` compares it with the reference for normal, weak, empty and full-scale
  signals, and for noise of any strength.
- [I] The real time may be a little less: an earlier loop took 6.42 us on the goggles where the simulator said 6.97 [C, hardware]. [?] Not measured for this one.
- Linux's CPU load and the delay of the picture do not change. The gain is room on core #0: fewer lost chunks when DJI's code takes the core [I], and space for other work.

## What changed

`analog/probe/xc_native_fast.py` has the arithmetic of `xc_native_dual.py`, written again:

1. **No 16-bit output.** Nobody read it in live video.
2. **Fewer instructions for the same result.** Some examples: a shift by 16 that never happened, because |X| + |Y| has 31 bits at most; the first step of the
   division, whose sign is known; the size of the energy, compared with 32 limits at once; and bytes packed for two vectors together.
3. **Two divisions at a time.** A division is one long chain, and the core waited for each result. The products of all four groups now come first, and then the
   loop works on two groups in turns.
4. **The live loop's instructions share 8 bytes** and change places where that saves waits (`Code`, `packed`, in `xc_live_stub.py`).

The kernel overwrites its IQ, and its filter history has another order than before. `xc_native_short.py` stays for the measuring tools that need the 16-bit output.

## Risks

- **Forms of known instructions that have not run [?]:** a permute by `vi8` that moves single halfwords (the one before `vmpy`, by `vo0`, did run); vector
  stores through `r0`; and several short scalar instructions for addresses and counters in 8 bytes.
- The table has two rows where the 16-bit output was. A test checks that it touches neither the IQ nor the state.

## To try on the goggles

Each step needs a go-ahead that day. All in RAM, `SILENT_IND = 1`.

1. Time the kernel alone on fixed data, and compare its output with the PC, as was done for the earlier kernels.
2. Install the new `/blackbox/analog_dsp.img` (keep the old one), turn the goggles off and on, open the view. The picture must change, and `missing` must not grow.
3. Compare with the old image at the same place.

Undo: put the old image back and turn the goggles off and on.
