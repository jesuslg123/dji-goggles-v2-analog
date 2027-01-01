# Two receive rings: add them

The radio fills two IQ rings, and our receiver uses one. This is a kernel and a live loop for XC4500 #0 that use both at the same time. It is a separate
image, `analog_dsp_both.img`; the normal `analog_dsp.img` does not change. **Tested on the PC only; nothing of this has run on the goggles.**

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## The idea

Two antennas receive the same signal with a different phase, so adding their IQ can cancel it. Aligning them first needs a phase estimate and a
rotation. Our FM kernel already multiplies each sample by the conjugate of the one before, and **in that product the phase of the antenna
disappears**. So `xc_native_sum.py` averages and multiplies each ring by itself, adds the products, and does the rest once: filter, angle, spikes, 8 bits.
The stronger ring weighs more by itself, by its power.

What is known of the second ring: `0xFADD0780`, `0x5A000` after the first, filled in step with it, correlation 0.934 [C, hardware]
([radio-rx-chain.md](radio-rx-chain.md#r1-descriptor-tracking-2026-12-14)). [I] It is a second antenna. [?] Whether both fade at different moments,
and whether both have the same gain and noise.

## Quality

[C, host] `make xc-sum-test`: a camera signal received twice, made-up fades, floating-point copy of the arithmetic, the real decoder. PSNR in dB:

| C/N in 30.72 MHz | Case | First ring only | **Sum** | Always the best ring | Ideal aligned sum |
|---|---|---|---|---|---|
| 8 | equal | 27.1 | **29.5** | 27.1 | 29.9 |
| 8 | 60 fades/s | 11.4 | **25.9** | 25.6 | 26.7 |
| 8 | 200 fades/s | 11.0 | **26.2** | 25.8 | 26.9 |
| 8 | second 10 dB weaker | 27.1 | 26.8 | 27.1 | 27.5 |
| 14 | equal | 32.1 | **33.7** | 32.1 | 33.8 |
| 14 | 60 fades/s | 15.5 | **31.7** | 31.0 | 31.8 |
| 14 | 200 fades/s | 14.5 | **31.8** | 31.2 | 32.0 |
| 14 | second 10 dB weaker | 32.1 | 32.2 | 32.1 | 32.4 |

It has nothing to decide, so fast fades are no problem. It loses 0.3 dB when the second ring is much weaker and the signal is poor.

The kernel itself [C, host], `test_xc_native_sum.py`: with silence in one ring it gives byte for byte the video of today's kernel; 3 and 4 times a signal, turned
by different quarter turns, give exactly what 5 times the signal gives (9 + 16 = 25); no overflow with both at full scale.

## Cost

| [C, host] | Today | Sum |
|---|---|---|
| Kernel, packets per chunk | 2,334 (2,280 without its unused 16-bit output) | 2,051 |
| Core #0 in the interpreter, of 8.33 us per chunk | 6.98 us | **5.98 us** |
| Longest time with interrupts off | 6.61 us | 6.96 us |

- **It takes 72 % of the time in the interpreter**, 84 % today: two rings now cost less than one, because today's kernel does not have the changes below. There no chunk is lost with DJI's search parked, its messages included. While the search
  runs, chunks are lost, as today.
- [I] On the goggles it may be about 5.5 us: an earlier loop took 6.42 us where the simulator said 6.97 [C, hardware]. [?] Not measured.
- The first ring's next chunk is copied by DMA while the kernel runs, into a second buffer. That needs one more chunk complete, so it adds 8.3 us of delay.
- The first version took 8.08 us. What made it shorter, without changing the video:

  | Change | Saves |
  |---|---|
  | The loop's instructions share 8 bytes and wait less; the code of a chunk is there four times, with fixed addresses; and records go out four at a time | 0.42 us |
  | A longer search for the order of the kernel's instructions, 2,725 to 2,660 packets | 0.16 us |
  | The kernel's arithmetic written again: fewer instructions for the same result, and two divisions at a time instead of waiting for each, 2,660 to 2,051 packets | 1.52 us |

  The new arithmetic was compared with the old one on 720 chunks with different signals in both rings [C, host]. All are equal, except when every
  sample of both rings is -32768 in I and Q, and the chunk after that. There the old one overflowed too, and no real signal does that.

  Sending four records at a time adds up to 25 us of delay, more only before a pause of the radio. Several short instructions in 8 bytes ran in
  our kernels, but these ones, for addresses and counters, never did [?].
- Linux, core #1 and the viewer: no change.

## Risks

1. **New memory in core #0.** `0x2BF80..0x2C3A0` and `0x7BE00..0x7C800` lie in gaps of the stock map [I], but nobody has watched them on the goggles [?].
   The loader refuses if they are not all zero, and changes nothing then.
2. **DMA into DTCM while the kernel runs** has never been tried [?].
3. **The second ring** has only been read in small pieces from Linux, and never by the DSP in our loop [?].
4. **Time on core #0** is only computed. If it is slower than thought, chunks are lost and the picture has gaps.
5. **Forms of known instructions that have not run [?]:** a permute by `vi8` that moves single halfwords (the one before `vmpy`, by `vo0`, did run), and
   vector stores through `r7`. Step 3 below shows whether they work.

## To try on the goggles

Each step needs a go-ahead that day. All in RAM, `SILENT_IND = 1`.

1. Read-only: are the two memory gaps zero, and do they stay so for a minute with the viewer in use?
2. Read-only: levels of both rings over some seconds, still and walking. If they always fall together, stop here.
3. Time the kernel alone on fixed data, and compare its output with the PC, as was done for the earlier kernels.
4. Install `analog_dsp_both.img` as `/blackbox/analog_dsp.img` (keep the old one), turn the goggles off and on, open the view. `missing` must not grow, and the picture
   must change. Compare with the old image at the same place, still and walking.

Undo: put the old image back and turn the goggles off and on.

If it does not fit: core #1 could do the last part of the kernel (481 of the packets), or the choice of the better ring, which costs far less.
