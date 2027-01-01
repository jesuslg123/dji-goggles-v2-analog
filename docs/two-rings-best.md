# Two receive rings: use the better one

The radio fills two IQ rings, and our receiver uses one. This makes the live loop of XC4500 #0 demodulate whichever of the two is stronger at each
moment. Off unless `/blackbox/analog_view.antennas` exists. **Tested on the PC only; nothing of this has run on the goggles.**

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## What is known of the second ring

- [C, hardware] `0xFADD0780` lies `0x5A000` after the first ring and fills in step with it; 100 pairs of 512 samples have a median correlation of 0.934.
  See [radio-rx-chain.md](radio-rx-chain.md#r1-descriptor-tracking-2026-12-14).
- [I] It is a second receive antenna. [?] Which one, and whether the two fade at different moments. Everything here depends on that.
- [?] The range up to `0xFAE2A780` has only been read in small pieces. The DSP has never read it in our loop.

## How it works

1. Each eighth chunk (67 us) the DSP puts a sample of the ring that is not in use into the record, and reads the word `PICK` (`0x0BBDF168`).
2. Linux compares the power of both, from the last four such records, each time the viewer comes by (`include/xc_pick.h`). It changes when the other ring
   has 3/2 of the power (1.8 dB), and writes 1 or 2 in `PICK`.
3. The DSP copies the next chunks from that ring. The kernel and the rest of the chain do not change.

With `PICK` at 0, the default, the DSP never reads the second ring. The loop always follows the words of the first ring, so timing, pauses and gaps work as before.

## Quality

[C, host] `make xc-pick-test`: a camera signal received twice, made-up fades at different moments, the demodulator's arithmetic in floating point and the
real decoder. PSNR in dB, with the viewer looking once per ms:

| C/N in 30.72 MHz | Fades per second | First ring only | This | Always the best ring |
|---|---|---|---|---|
| 8 | 0 | 27.1 | 27.1 | 27.1 |
| 8 | 30 | 10.8 | **25.3** | 25.7 |
| 8 | 60 | 11.3 | **22.5** | 25.6 |
| 8 | 200 | 10.9 | 14.6 | 25.8 |
| 14 | 0 | 32.1 | 32.1 | 32.1 |
| 14 | 30 | 15.8 | **30.8** | 31.0 |
| 14 | 60 | 15.8 | **30.3** | 31.0 |
| 14 | 200 | 14.4 | 20.5 | 31.2 |

- **It helps with slow fades and not enough with fast ones**, because Linux decides and comes by about once per ms. [I] At 5.8 GHz a fade is about 2.6 cm of
  movement, so 60 per second is 1.5 m/s and 200 is 5 m/s. The DSP cannot decide itself yet: we know no scalar "greater than" of its instructions.
- A change costs one or two wrong samples. With equal rings and 11 changes in 150 ms the picture is the same.
- It wins nothing when both rings are equally good, or fade together.

## Cost

[C, host] In the interpreter of `test_xc_live_stub.py`, which assumes 0.2 us per read outside the DSP's memory, per chunk of 8.33 us:

| | Core #0, per chunk | Longest time with interrupts off |
|---|---|---|
| Before | 6.98 us | 6.61 us |
| `PICK` = 0 | 7.15 us | 7.10 us |
| First ring in use | 7.18 us | 7.36 us |
| Second ring in use | 7.39 us | 7.56 us |

So 2 to 5 % of core #0, also when it is off. No chunk is lost in the simulation. Core #1: nothing. Linux: four reads of 16 bytes per look [?] not measured. No added delay.

## To try on the goggles

Needs a go-ahead that day, with `SILENT_IND = 1`. Step 2 is the first time that the DSP reads the second ring.

1. Install the viewer and `analog_dsp.img`, without the file: the picture and CPU must be as before, and no chunk may be lost.
2. `touch /blackbox/analog_view.antennas` and open the view. The stats say `ring=`, `levels=first/second` and `changes=`.
3. Stand still: do the levels differ by a constant? **[?]** If the two gains differ, the comparison needs a correction.
4. Cover one antenna and then another with a hand: does `ring=` follow, and which antennas are they?
5. Walk with the transmitter: do the levels fall at different moments? If they fall together, this is of no use.

Undo: remove the file and open the view again.
