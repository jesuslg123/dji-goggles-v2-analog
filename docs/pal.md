# PAL: drawn by the same DSP as NTSC, with colour

Branch `pal`, on top of `main`. **Nothing here has run on the goggles, and no real PAL camera was used [?].**

## Who does what

The same as with NTSC, whichever the camera sends: XC4500 #0 demodulates, Linux finds the lines, XC4500 #1 draws them.
There is no PAL program for the DSP. The viewer tells the two apart by the length of a field, as before, and goes from one to the other and back while core #1 goes on.

Before, PAL ended the drawing on core #1 until the viewer was started again, and the picture was black and white.

## What changed

1. **The width shown.** PAL now shows 52.66 us of the line, as NTSC does, not 52.0. So samples per pixel and samples per line are
   the numbers that the DSP code is made for, and the rest (colour frequency, filters, gains, addresses) comes in each line's slot.
   A pixel has the same width with both standards. The picture is 1.3 % narrower than before, with at most 4.5 black pixels on each side.
2. **The first row.** PAL has 576 rows and fills the frame: it starts at row 0, NTSC at 48.
3. **Colour above half the sample rate.** At 7.68 Msps the PAL colour, at 4.43 MHz, is above half the rate, so the decoder left it out. It is not lost: it is
   seen at 7.68 - 4.43 = 3.25 MHz, and the same arithmetic takes it from there. Less of it comes through the demodulator (about 0.30, NTSC 0.48),
   so its gain is higher and the limits to accept it lower.
4. **The text** ("ANALOG VRX", channel) has no black strip with PAL. It covers the first 36 rows for 5 s after opening the view or changing channel, then the picture takes them.

## What it costs in quality

**[C, host]** `test_pal_colour`: colour bars through FM, noise, the project's demodulator, 8 bits and the decoder. "Wrong" is the rms error of the colour, of 128.

| Signal | PAL | NTSC |
|---|---|---|
| clean, 40 dB | 6.7 | 2.3 |
| 25 dB | 7.5 | 3.1 |
| weak, 15 dB | 13.0 | 7.2 |
| very weak, 11 dB | 20.0 | 11.5 |
| 25 dB, tuned 3 MHz beside | 11.5 | 5.6 |
| fine detail of 2.5 MHz | 8.3 | 2.4 |
| fine detail of 2.9 MHz | 20.7 | 2.8 |
| fine detail of 3.25 MHz | 24.8 | 5.9 |
| fine detail of 3.6 MHz | 15.7 | 10.9 |

- The hue is right within 0.3 degrees, and the strength within 14 %.
- The colour is about twice as noisy as with NTSC, and fine detail (branches, grass, fences) will show more false colour. Brightness does not get noise from this.
- A camera without colour stays grey, also at 11 dB.
- Brightness is as good as before: PSNR 36.5 dB before and after, without 12 pixels at each side, where the black edges are.

If the colour is worse than none, `touch /blackbox/analog_view.palgrey` and open the view again: PAL in black and white, still drawn by core #1.

## How DJI does PAL in its AV IN

Read in `cp_RTOSa.bin` (V01.07) and `dji_gls_wm150`. Nothing was run on the goggles. The table of settings is in the program's packed data, unpacked on the PC.

- **[C, disassembly]** No program decodes it: a chip does, the ADV7280M. PAL and NTSC get the same settings, and the chip finds out which one comes.
- **[C, disassembly]** The R7 reads the chip's status register (`0x10`) every 100 ms. When the value is new and then repeats 4 times, it takes the standard from bits 4 to 6: 0 and 1 are NTSC, all the rest PAL.
  So PAL-M and PAL-60, which have 525 lines [I, the chip's data sheet], go as 576.
- **[C, disassembly]** When the standard changes, it stops the whole picture, waits 500 ms and starts it again.
- **[C, disassembly]** Sizes from the chip: 712x502 at 60/s for NTSC, 712x576 at 50/s for PAL. It records 712x480 or 712x576.
- **[I]** The chip gives a full picture for each field: DJI turns on its interlaced-to-progressive part (VPP registers `0x55` = `0x80`, `0x5B` = 0, `0xA3` = 0).
  So moving edges should show no comb lines, and some vertical detail is lost. A reference for our comb lines, on hold.

**Can we use that chip for the radio? No, not without new wires.**

- **[I]** Its inputs are analog pins, and what we have is numbers in memory. The chip has no digital video input.
- **[C, disassembly]** DJI selects input 0 of the chip, and nothing else. **[I]** It comes from the 3.5 mm socket: `dji_gls_wm150` has a switch, `GPIO_CVBS_SW`, between that and the audio.
- **[I]** To feed it, something in the goggles must put out analog video, about 5 MHz wide. The audio output is far too slow, and the radio's converters belong to transmission, which stays off.
- **[?]** The board's wiring was not looked at. A receiver outside, on the AV IN socket, does work with it, and is not what this project is for.

## Checked without the goggles

- **[C, host]** `test_xc_draw_loop.py`, `test_xc_line_draw.py`: the DSP's own code, simulated, gives the decoder's bytes for PAL lines, with pauses and copied rows too. No line was refused.
- **[C, host]** `draw-view-test`: PAL, PAL in grey, NTSC to PAL to NTSC without the drawing stopping, and the text giving its rows back.
- **[C, simulator]** a simulator of the goggles (not published): core #1 draws about 14,450 lines/s of PAL with colour, Linux none, and goes on with NTSC after it.
  One run of its `sim-test` failed at a channel change, while other tests ran beside it. It passed in 2 runs after that, and in 2 without this branch.
- **[I]** CPU and time per line as with NTSC: the same code, and 15,625 lines/s instead of 15,734. Not measured.

## To try on the goggles, with a PAL camera

1. Does the picture come, in colour, with `std=PAL` and `draw=dsp` in `/blackbox/analog_view.stats`? About 50 fields/s, `left_out=0`, `bad=0`. CPU as with NTSC?
2. Compare with `palgrey`. Is the false colour in trees and grass acceptable?
3. Tuning 0, +3 and -3 MHz. The numbers above say that beside the centre the colour gets noisier.
4. From an NTSC camera to a PAL one and back, without leaving the view.
5. Is the text's place right, and does it go after 5 s? Are both edges of the picture fine?
6. Record some seconds, for work on the PC.

