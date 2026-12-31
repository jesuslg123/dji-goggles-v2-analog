# To try on the goggles

The order to do them in is in [priorities.md](priorities.md). Each needs the human's go-ahead in that session. When one is done, write the result in the document it names
and take it off this list. Tags as everywhere: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

**Before 7, 8 (point 2) and 10: make room on core #1, point 11.** Decided by the person on 2026-12-27.

## 1. Tune 3 MHz to the side, against false colours

**Near: done, it works** (2026-12-27, same document). The viewer now does it by default with
`auto`, so for a test without it write `R1 0`. Left: step 4, far away.

Why: near the goggles the radio's IQ is clipped, and that makes a tone on the colour subcarrier
([measurements](xc4500-hook-surface.md), "Where false colours come from"). In simulation +3 MHz cuts the error from 1.50 to 0.43 steps.

1. Drone on R1, camera still, on a scene with a plain bright wall. Analog open with `auto`. Do not move anything until step 4.
2. Record 3 s with `analog/probe/feed_record.c` at each of `R1`, `R1 3`, `R1 -3`, `R1 4` and again `R1` (written to `/blackbox/analog_view.ch`; wait 3 s after
   each). Receive only, nothing to install.
3. Leave `R1` as it was, and compare on the PC: the tone in flat parts, colour of the wall, corrections of the line position.
4. The same with the drone **far away or behind walls**, `R1` and `R1 3` only.

A quick check: count the samples that are exactly 0. Now 14.6 %; in simulation, none with +3.

Good if the tone falls by 6 dB or more near, and the far picture is no worse. Then make 3 the default.

## 2. Is the signal still clipped at flying distance?

Record 2 s at about 1, 5, 20 and 50 m, and look at the IQ pairs in the records: a square means clipped, a circle does not. Also try the
VTX's lowest power near the goggles.

### Is the gain held at a bad moment?

**To be tried; no time for it on 2026-12-28.** It may matter for a weak signal [?].

The viewer parks DJI's link search, and with it the gain, at the first look with a level of 60 rms or more
(`XC_PARK_GOOD`, `power=` 3,600) [C, code]. It then stays there while the level is over 10 rms and there is a picture. So a start at a moment of low gain may keep it for the whole
session. This is older than the line search of point 13.

`power=` on R1 with signal, 2026-12-28 [C, hardware]. It is the mean square of I and Q after the radio's gain, not the strength of the signal in the air:

| Viewer | `power=` |
|---|---|
| Before point 13, two starts | 3.0 to 13.2 million |
| Point 13, first session | 942 to 45 thousand; `votes=` fell to 30 here |
| Point 13, second session | 87 to 111 thousand |
| Point 13, six starts in a row | 17 thousand, 16 thousand, 2.6 million, 542 thousand, 2.6 million, 103 thousand |

- [I] Not the line search: the level is taken from the records before the decoder. But it was lower in most starts with the new viewer, the old one has only two,
  and the person moved in between. **Not proven.**
- [?] Whether a low level looks worse. Other starts as low as the bad one kept `votes=0/60`. A high level is not simply better: near the goggles it clips.

To do, receive only, drone and goggles still, nobody in between:

1. With the installed viewer, no restart needed: open and close Analog about ten times and note `power=`. Record 2 s with `feed_record` at a low and at a high level.
2. On the PC: compare noise in flat parts, clipped samples, relocks and lines in their right row.
3. If the low one is worse, try on the PC and then on the goggles a better moment to park: a higher limit, or the best level of some looks, with a time limit so that
   a weak signal still parks.
4. To clear the line search for certain: the same ten starts with the viewer of before, md5 `184aa03f...`. It needs a restart to go and one to come back.

### Setting the gain ourselves

**Read on the PC on 2026-12-28, nothing sent to the goggles yet.** The person lifted the rule against the factory command `0x605` for this trial only;
receive only still holds, and the command stays out of the viewer and the module until it is tried and decided. If it works, the viewer
could adjust the gain all the time instead of keeping the one of the start.

What the V01.07 firmware does with it (`cp_RTOSa.bin`, and `cp_X164a.bin` decoded with TRACE32; hashes in [firmware-reference.md](firmware-reference.md)):

- [C, disassembly] The R7 passes the 12 bytes of `0x605` to the X1643 as message type 24, without asking for AMT mode, so `0x602` is not needed. It ignores
  all AMT commands in its states 4 and 5. For the X1643's answer (`0x50B`) it only reads one byte and calls one function.
- [C, disassembly] The six u16 are `{unused, nf, bandwidth index, unused, unused, gain}`. The X1643 (`0x1140B4A6`) never reads the `0x7FFF` and the `1` that worried us.
  Gain is signed; `0x7FFF` there means "leave it". An `nf` over `0x7FBC` makes it ignore the whole message.
- [C, disassembly] It stores `nf` and bandwidth as the only entry of the search list, and the gain in the first two of four words, one per antenna [I].
  It does not restart the search or change the state of the link.
- [C, 64 KB dumps saved earlier] Those four words are the live gain of DJI's automatic control: 60 with noise, about 20 with a link, down to -45, all four alike. [I] In dB.
- [C, disassembly] In the state our silent tuning (type 81) leads to, the code that prepares each reception copies the four words into its settings.
- **Transmitting:** [C, disassembly] the handler writes no transmit field and leaves the silence mark, set by our silent tuning, as it is. [I] So sent after a silent tuning, the
  goggles stay silent. Not measured with an RF meter, and no saved dump has the mark at 1.

What may spoil it:

- [I] DJI's automatic control writes the same words after each measurement of its search. The gain should stay only while the search is parked.
- [?] Whether the settings are still copied while the search is parked.
- [?] Whether the signal we take comes from one of the two antennas that are set.
- [?] Whether the clipping is before or after the stages this gain controls. If before, less gain does not remove it.

Where to read it. All of it lies in the 8 KB at `0xF800A000` that `probe/hoploop.sh` already reads:

| Address | u16 |
|---|---|
| `0xF800AD2A`, `AD2C` | `nf` (MHz - 3186), bandwidth index (4 = 20 MHz) |
| `0xF800AD2E` | silence mark, must be 1 |
| `0xF800AD38` to `AD3E` | gain, four signed words |

The test, drone and goggles still, picture on R1, search parked:

1. Only read: silence mark, `nf`, the four gains, and `power=`. If the mark is not 1, stop.
2. Send `0x605` with the `nf` just read and **the same gain**. Payload for R1 +3 MHz (`nf` 2475) and gain 30: `00 00 AB 09 04 00 FF 7F 01 00 1E 00`. Nothing should
   change. Read again; if the mark is no longer 1, switch the goggles off.
3. 6 dB less, then 6 dB more than at the start. `power=` should become a quarter and four times as much, unless it clips. Note how long each value stays.
4. If it works: 2 s with `feed_record` at each of some gains, near and far, to find the level with the best picture.
5. To undo: tune again, then switch the goggles off and on. Nothing is written to flash.

Risk: the picture lost, or the radio stuck until the goggles are switched off. Transmitting seems unlikely [I], not impossible.

**Would +3 MHz still be needed?** Probably yes, but it would matter less. Clipping is its main reason, not the only one ([measurements](xc4500-hook-surface.md)):

- [C] The one recording at 0 MHz without clipping still had 6.7 % of tone in flat parts, and red and black patches on the fan. +3 MHz had 5.7 %, even clipped.
- [I] At 0 the carrier passes the radio's notch at the centre, whatever the gain.
- [C, simulation] Without clipping +3 is as good as 0 down to 8 dB of carrier to noise, and a little worse at 6 dB (4.05 steps of error against 3.56). It costs no CPU.

To decide it: with the gain set so that nothing clips, record `R1 0` and `R1 3`, near and far, and compare. Until then +3 stays.

## 3. The new installer

`sh analog/view/wtfos/install.sh --auto` has only run on made-up goggles. Use it for the next real update, then uninstall and install again.

## 4. Delay from camera to screen

Film a millisecond stopwatch and the goggles' picture of it together at 240 frames per second. Our own part is about 0.7 ms [C]; the total is unknown [?].

## 5. Recordings still missing

With the camera moving, with a weak signal, and with a PAL camera. To work on the picture offline.

## 6. Sessions

- Over 30 minutes: memory, CPU, and heat by hand (the temperature cannot be read the usual way).
- Signal lost twice in a 19 minute session, once with the drone's restart. Note the time if it happens again.
- PAL with `auto`: never tried live (point 8).

### What the mod costs while Analog is closed

It does not stop fully: it waits. [C, code] The viewer looks for the menu entry 20 times per second, its button thread wakes 33 times per second
without reading the buttons, and the kernel module's thread wakes 50 to 100 times per second, sees no reader and sleeps again. The three
picture buffers, about 2 MB, stay reserved. No video is processed, and leaving the view gives both DSPs, the plane, the buttons and the radio back.

[C, hardware] With the view closed the whole CPU is 16.5 to 17.3 % busy, and no thread of ours was among the busiest. [I] So under 0.5 % for all of it.
[?] The same goggles without the mod: never measured.

1. View closed, two minutes after switching on: CPU over 30 s, twice (`health.py 30`).
2. With a go-ahead for it, as it changes installed files: take the viewer and the module out (`uninstall.sh`, or `opkg remove` if the package is installed), off
   and on, and the same two readings. Write down first what was installed, and put it back afterwards: `install.sh` could bring older tools.
3. The difference is the mod. Less than 1 point is about what two readings differ by.

If it matters: the module's thread could sleep until someone reads, and the viewer look 5 times per second. [I] A small change, and hardly a gain.

## 7. Comb lines when the camera moves

[C, code] Each field fills every other row of the one shared frame, so two moments 1/60 s apart are always mixed. The person wearing the
goggles saw it as interlacing in movement. [C, simulation] The averaged recording was moved sideways and sent through the whole chain at
+3 MHz, with 20 dB of carrier to noise. Error against the still picture, moved to the best place, of 255:

| Fields joined by | 2 px/field | 6 px/field | 15 px/field | Still picture: change per field |
|---|---|---|---|---|
| every other row (now) | 20.7 | 31.5 | 37.5 | 4.2 |
| each line in two rows | 14.9 | 23.3 | 31.1 | 12.2: it trembles, half the detail |
| **new field, gaps = mean of the lines above and below** | 14.1 | 22.7 | 30.4 | 10.4: thin level lines still flicker |
| two rows only where it moves | 15.1 | 23.5 | 31.2 | 4.2, but bits of comb stay |

With 11 dB of carrier to noise and 6 px/field, in the same order: 34.2, 27.0, 26.1 and 27.0; still: 10.8, 18.5, 16.0 and 16.4. There
the last one takes the noise for movement, and loses its advantage.

**To try first: the mean.** It has the least error in movement and with noise, and needs only the line before. It fills a gap
one line (0.064 ms) later. [?] Whether the flicker disturbs in the goggles: only a look there can tell. If it does, the last row is next.

The last row compares each line with the same row one frame before, in groups of 8 pixels (mean difference above 14). It needs that
earlier line kept apart: comparing with the frame itself, which holds doubled rows, never settles. None of them waits for a
field, so none adds delay by itself. Here the letters of the OSD moved with the picture; in flight they stay still, and
in the goggles the person sees them clean now. [C, code] The colour is not mixed: each field writes all its rows.
[?] Whether core #1 has time for it: a line used 50.4 of 63.6 us when this was written, and uses 40.0 since [point 11](#11-first-make-room-on-core-1). [?] The threshold with a weak signal.

**On hold** since 2026-12-27: the person decided to do nothing for now. Expected cost, neither is written yet:

| | Now [C] | Mean of the neighbours [S] | Two rows where it moves [S] |
|---|---|---|---|
| Core #1 per line, of 63.6 us, with the code before point 11 | 50.4 us | about 52 us | about 54 to 57 us |
| CPU of Linux | 50 to 54 % | the same | the same |
| Extra memory traffic | - | about 10 MB/s: one more row written | about 40 MB/s: earlier line read and kept, row next to it changed |
| Extra delay of a new line | - | 1 to 2 us | 4 to 7 us |

The mean's filled rows come one line (0.064 ms) later. When it is taken up: measure the time per line on the goggles first, and
give it a switch, to compare both pictures live.

## 8. PAL

[C, host] Written in branch `pal`: core #1 draws PAL as it draws NTSC, in colour, and goes from one to the other
without stopping. Nothing of it has run on the goggles, nor with a real PAL camera [?]. Numbers and details: `docs/pal.md` in that branch.
Without `pal`, PAL is drawn by Linux, in black and white, until the viewer is started again.

With a PAL camera, in this order:

1. Does the picture come, in colour, with `std=PAL` and `draw=dsp`, about 50 fields/s? CPU as with NTSC? Record some seconds (point 5).
2. `touch /blackbox/analog_view.palgrey` and open the view again: is colour better than black and white, with trees and grass in the picture?
3. The tuning at 0, +3 and -3 MHz. [C, host] The colour gets noisier beside the centre.
4. An NTSC camera, a PAL one, and back, without leaving the view.
5. The text covers the first rows for 5 s only. Is its place right, and are the edges of the picture fine?

## 9. DVR: record the picture

**In work since 2026-12-30: [dvr.md](dvr.md).** First version: the record button starts and stops, and 10 s without video stop too. The compressor belongs to the
R7, not to Linux as first thought. Linux cannot compress by itself: the CPU is at 45 to 48 % [C], and it would take 50 to 100 % [S]. Saving the signal and converting
it later was ruled out by the person.

About 1.8 GB per hour at 4 Mbit/s. [?] The card's write speed.

**The aim: start on arming and stop on disarming, by itself.** Analog video carries no arming state, only the picture, so it has to be
read from the OSD. None of this is written or tried.

| Sign | Good | Bad |
|---|---|---|
| The flight timer of the OSD runs [I: "00:00" in the recordings, with the drone disarmed] | in the picture during the whole flight | needs its place in the OSD; must be the armed timer |
| The words the flight controller shows on arming and disarming [S: Betaflight's `ARMED`, `DISARMED`] | says exactly what is wanted | may show only for a moment, or be switched off or in another font |
| There is video | easy, no OSD needed | records on the bench too |
| The signal gets stronger, if the VTX is set to low power while disarmed [S] | no OSD needed | distance and the radio's gain change it as well |

Plan: compare a small box around the timer about once a second. It changes for some seconds: armed. It stands still for some
seconds with good video: disarmed. No letters need to be read, only whether they change, so the CPU cost should be small [S]. The person
sets the box once. Also:

- Losing the signal must not stop the recording at once: that is a crash or a far flight. Wait, for example 30 s.
- Keep the last seconds in memory, if there is room, so that the moment of arming is in the file.
- Close the file in pieces, so that a power cut loses little.
- A button to start and stop by hand, for when the OSD has no timer.

This comes after the first version. First step, no DVR needed: record the video while arming and disarming, propellers off, and find the timer's changes on the PC.

## 10. Make the picture bigger

**Written, [C, host] only: `big-picture`, `docs/big-picture.md` in its branch.** 50 to 100 % of 1080x720 in one shape, 3:2, for NTSC and PAL, as the person
decided on 2026-12-30, so without the choice between 4:3 and 16:9 below. What to try on the goggles is there. The rest of this point is how we got there.

[C, code] The panel is 1440x810 and the picture is put on it dot for dot: 720x480 for NTSC, centred, so 30 % of the area.

**Rule from the person: never deform.** Enlarge until the first side touches the edge, and leave the rest black. For both shapes:

| Camera | Picture on the panel | Black | Now, dot for dot |
|---|---|---|---|
| 4:3 | **1080x810** | 180 dots at each side | 12.5 % too wide for its height |
| 16:9 | **1440x810** | none: the panel is 16:9 | a sixth too narrow |

Both use the whole height. Smaller steps keep the shape: 960x720 and 1280x720. Analog video does not say which shape it has [I], so the
person chooses it, and the goggles remember it.

**The display cannot do it by itself.** This corrects a first note here, which went by the name of a function.

- [C, disassembly of `libduml_hal.so` in V01.07] `duss_hal_display_plane_scale_set` calls entry 0x80 of the display's table.
  `platform_disp_hal_class_get` does not fill that entry for this chip, nor 0x7c (`plane_crop_set`). [I] Then they return an error.
  What it does fill: the window's place, blending, order, and `crop_plane`.
- [C, strings in `cp_RTOSa.bin`] The display controller there has functions for crop, blending, dimming and peaking of a plane, none
  for scaling. The video decoder has a scaler of its own, for what it decodes.
- [C, strings] The chip has a GDC, a block that bends and scales pictures ("is scaler enable", "scl_config"), run by the other processor.
  [?] Whether Linux can ask for it, whether it is free in receive-only, and its delay: it seems to take whole pictures.

**So the way to look at first is core #1**, drawing bigger. Each line of a field would give 3.4 rows of 1080 or 1440 dots:

- It solves the comb lines (7) too: every field fills the whole picture, with the rows between two lines blended.
- [?] Room for the bigger frame, 1.9 MB. [C, arithmetic] It fits in the 2.0 MB now kept for three frames, and only one is used.
- No detail is gained, and the grain shows more.

**Drawn on the PC, 2026-12-27**, from the +3 MHz recording and from the moving simulation of 7. [C, seen on the PC] Both shapes fill
the panel's height, and nothing of the comb is left in movement. What makes it cheap: 1440 is twice 720 and 1080 twice 540, so core #1
draws half the dots as it does now and doubles them with means of neighbours, 64 bytes at a time. The rows between two lines are
means too: a quarter, a half, three quarters.

| Time per line of 63.6 us | 4:3, 1080x810 | 16:9, 1440x810 |
|---|---|---|
| The code of before, on the goggles [C] | 50.4 us | 50.4 us |
| Arithmetic | +1 us: fewer dots to draw first | +5 us |
| Copies to the frame, 5 rows on average instead of 2 | +5 us | +7.5 us |
| **Together** | **about 56.5 us, at most 58** | **about 63, at most 65: does not fit** |

- [C, host] The packets come from the scheduler of the real DSP code: colour and luma at 540 dots save 1,545 packets; the rows between
  cost 455 (4:3) or 546 (16:9) each for luma and colour, the doubling 570 or 684. [S] About 450 or 650 more to put the dots in order.
- [I] 2.22 ns per packet, 0.8 GB/s and 0.1 us per copy, as measured before. The new routines have not been run, not even simulated.
- 16:9 needs one of these: copy the finished luma while the colour is computed (it could save most of the copies' time), or 1280x720,
  the same shape a little smaller.
- [?] Core #1's data memory: about 15 KB more for the rows, with 16 KB free. Scratch space can be used again.

[?] Which shape the person's camera has. A round thing in the picture does not tell, because the lens is a fisheye. Its menu or its
model does, or a square held flat in front of the middle of the lens.

To do: on the PC, make the C drawing and the DSP code give the same bytes, and overlap the copies for 16:9. Only then
the goggles: one still picture, then live with the time per line measured. Then steps of size with the joystick, kept after power-off.
Left and right already set DJI's brightness, so the size needs another key or a long press.

## 11. First: make room on core #1

**[C, hardware, 2026-12-27] The new code draws a line in 40.0 us of live video, instead of 50.4: [the result](#the-new-code-on-the-goggles).
It is installed since that night.**

Where it started: [C] a line takes 50.4 us of 63.6, so 13 us are free. The plans ask for: the comb lines alone about 2 us, 4:3 about 6 us (it includes the
comb lines), 16:9 about 13 us. **Aim: 40 us per line or less with today's picture**, so that 16:9 fits and 10 us stay free.

Where the time goes, in packets of 2.22 ns [C, host]:

| Routine | Packets | |
|---|---|---|
| `split` + `luma` | 7,474 | 35 % |
| `mix` + `box` + `tint` + `color` | 13,685 | **65 %: the colour, which carries the least detail** |

Ideas, the most promising first. The gains here are the first guesses; the
counted ones are in the table below:

1. **Colour with half the samples.** After the 8x4 box the colour has little left above 1 MHz, but `tint` and `color` go on at
   7.68 Msps. Keeping every second sample there halves `tint`, and makes `color` read fewer rows. About 1,300 to 2,500 packets, 3 to 6 us.
2. **540 dots, doubled.** For 4:3 it already saves 1,545 packets, 3.4 us [C, scheduler]. With fewer colour dots still (270 or 360 pairs
   doubled from 135 or 180) `color` could fall by half: up to 4 us more.
3. **Copy while drawing.** The rows go out by DMA after the drawing. Sending the luma while the colour is computed hides that copy:
   1 us today, 4 to 6 us with the big picture.
4. **Better packing.** More seeds for the scheduler, fewer empty packets where loops close, and joining routines that load what
   the one before has just stored. A few per cent.
5. **Linux**, apart from this: the sync search was the next big part of its CPU. Now it needs far less without moving: point 13.

The gains of 1 and 2 overlap in `color`, so they do not simply add up.

**What each one costs in picture quality.** [C, host, 2026-12-27] Variants of the C reference against today's drawing, on 60 fields of
one still recording at +3 MHz, as received and with noise added before the decoder. Steps are of 255, rms. The person asked for this
before choosing: time matters, but not at any cost.

| Change | Time saved per line | Difference, as received | With strong noise | What is lost |
|---|---|---|---|---|
| Better packing | 1.1 us | 0 by design | 0 | nothing |
| Copy while drawing | 1 us; 4 to 6 us with the big picture | 0 by design | 0 | nothing |
| 180 colour pairs, doubled | 2.9 us | 0.43 | 0.97 | almost nothing: at most 1 point of colour detail |
| Colour with half the samples | 3.2 us | 1.07 | 3.57 | small coloured things get paler: at 0.2 MHz 66 % kept becomes 57 %, at 0.3 MHz 45 % becomes 34 % |
| Half samples and 180 pairs | 6.3 us | 1.10 | 3.66 | as the line above |
| 90 colour pairs, doubled | 5.0 us | 0.78 | 2.68 | up to 3 points of colour detail; single errors up to 90 with noise |
| 4:3 big, 540 dots doubled, against 1080 drawn | about 8 us | 1.06 | 2.85 | fine luma: at 2 MHz 0.44 kept becomes 0.41 |
| 16:9 big, 720 doubled, against 1440 drawn | about 11 us | 0.74 | 1.87 | fine luma: at 2 MHz 0.44 becomes 0.42 |
| Big: rows in quarters, against exact weights | not counted | 2.01 | 2.79 | slanted edges, slightly |
| **Today's size, 360 dots doubled** | about 2 us | **1.87** | **5.20** | **fine luma: at 2 MHz 0.44 becomes 0.37, at 2.5 MHz 0.24 becomes 0.18** |

How the times were found, at 2.22 ns per packet; none was measured on the goggles:

- [C, host] Packing: 960 more seeds per block give 492 packets less, most in `level` and `notch`. The new order has not been
  run in the simulator yet.
- [I] Colour: `color` was scheduled for each variant and takes 2,343 packets with 180 pairs, 1,281 with 90, 3,708 with half the samples
  and 2,052 with both, against 3,939 today (the same count gives today's number exactly). Then about 270 packets are
  added to double 180 pairs, 400 for 90, and `tint` is taken at 14 chunks instead of 27, 1,200 packets less. These variants only
  count: they have not drawn a line.
- [I] Dots of luma: from the packets of `scale` and `color`, in proportion to the dots.
- [I] The copies: from their size, as in 10. They hide only while there is something left to compute.

[I] What it adds up to, from 50.4 us: about 48.3 with what costs nothing, 45.4 with 180 pairs, 42.0 with half the samples too.
(Before the work of the same day described below.) **So 40 us is not reached with these alone.** But the big 16:9 picture, about 63 us, comes to 56 to 58 with only what costs nothing:
it would fit without losing more quality.

- For scale: the colour of this still picture already changes by 5.0 from one frame to the next, and by 27.8 with the strong noise.
- [C, seen on the PC] In crops at 2x and 3x, clean and with medium noise, no colour change can be told apart, nor the letters of the
  OSD. One scene only; small coloured things such as LEDs or gate edges are what to look at next.
- [I] Order: first what costs nothing (copies, packing), then 180 pairs, and half the samples only if the time is still short. 90 pairs
  is not worth its errors. Do not halve the luma dots at today's size: that is the detail of the letters.

**Done in the code, 2026-12-27. The picture is the same, byte for byte.**

| Step | Packets of the six routines | Slot written to rows in the frame, simulator |
|---|---|---|
| Code on the goggles | 21,159 | 54.1 to 55.1 us |
| Luma copied while the colour is drawn, and other seeds | 20,667 | 52.0 to 53.0 us |
| **Same results with less work** | **16,443** | **42.5 to 43.4 us** |

What the last step does; each is an identity, not an approximation:

- The multiplier takes eight packed halfwords. The code spread them over words and packed them again; now a permute picks them packed.
- `mix` makes the phasors and uses them in one loop. Unit 0 starts again at sample 192 with unit 1's first ones, instead of copying them
  later. 4,043 packets became 2,552.
- `scale` and `color`: the weights of 16 pixels at once, three products instead of four and two subtractions, and the colour's limits on
  bytes. `color`: 3,936 became 2,127.
- `split`: the second limit of the notch can never act when `notch_side` is not negative: the result lies between a sample and the mean
  of its neighbours. `xc_draw_pack()` now refuses a negative one.
- The scheduler can refine a seed with small changes.

How sure:

- [C, simulator] The usual tests, and 2,381 random lines against the C reference: pictures, noise, extremes, lines without colour, and
  the subcarrier up to 1.9 kHz off. All bytes equal.
- [I] The big 16:9 picture would come to about 48 to 50 us: the estimate from the simulator, plus the 1 us that today's picture took more.
- New for the silicon and right there too [C, hardware], though built from known instructions at known distances: a product straight from a loaded row, 7 packets
  after the load, and factors whose upper half holds other numbers.

### The new code on the goggles

Run on 2026-12-27 with the human's go-ahead, after a cold start, on R1 with the drone transmitting. All in RAM, receive only.

| Step | What | Result [C, hardware] |
|---|---|---|
| 1 | One line of noise, drawn twice (`xc_line_stub.py`, hook at `0x11E90000`) | all 38,080 bytes right. Second pass **41.8 us** for the six routines; the old code took 52.0 |
| 2 | 64 slots: 54 lines and 10 copied rows (`xc_draw_run.sh`) | frame and buffer right, every byte. Lines after the first **40.0 to 40.6 us**, mean 40.2; the first 99.4, its code comes from DDR |
| 3 | Live video, 32 s (`xc_live_run.sh viewer`) | 469,133 slots drawn, `bad=0`, `left_out=0`, no loss of lock, 60.0 fields/s. **40.0 us per line, longest 40.9** in the 22 readings |

- [C, hardware] The memory around the data was untouched, and after each step the entries, the idle tasks and the old content were back.
- [C, hardware] The picture changed in all 22 samples of the frame. The last frame, read back, has good colour and letters.
  **[?]** The person has not said yet how it looked in the goggles.
- [I] The copy during the drawing costs little: step 2 with its DMA takes less than step 1 without it. How much exactly was not
  measured.
- **A bind mount does not work on these goggles** [C]: the plan was to put the new `analog_dsp.img` over the installed one that way, and
  the kernel refuses every bind mount, also between two files in `/tmp`. Step 3 used `xc_live_run.sh` with the same pieces as the image.
  It changes the video source to `dsp` for the run and puts `auto` back.
- **Installed the same night**: only `analog_dsp.img` changed, the viewer stays. [C, hardware] `analog_dsp` started it by itself, over the
  same code that the test had left in RAM: 439,931 lines, none bad, 40.0 us, and both cores put back. The signal was weaker then and was lost four times in 20 s.
- **CPU of Linux: 49.9 % over 20 s, as before** (49.7 to 53.7 %); the viewer's thread 34.0 %, before 35.1 %. [I] To be expected: this work was on
  core #1 already. What it gives is time on that core.
- To go back: the old `analog_dsp.img`, md5 `2e171fe3d2cfa6cdc7e11bc668a7ec2e`, over the new one, then off and on.
- **[?]** The start after a power cycle, long sessions and a weak signal with the new code.

**Where the rest goes, and what could still come out without loss** [S]: of about 16,400 packets, some 3,100 are still empty and 1,600
load constants, many of them again, because there are only 12 registers. `box` (2,944) computes each sample's history twice, once per row of 16. Joining
loops that follow each other (`box` with its last mean, `level` with `notch`) would save stores and loads. A guess: 2 to 4 us more.

Rules: one change at a time; the C reference, the NEON code and the DSP code stay byte for byte the same; `make test` before and after;
where the picture changes (1 and 2), compare it with today's on the recordings, near and with a weak signal, and show it to the person.
Then, with a new go-ahead, measure the time per line on the goggles.

## 12. Noise and flashes when the light changes suddenly

Seen by the person on 2026-12-27, with +3 MHz and the new drawing of core #1: covering the camera and uncovering it gives more noise than
before, and some flashes. Otherwise the picture is as good as before. **On hold**: noted, nothing recorded or changed.

[I] Not the new drawing: it gives the same bytes for the same input, and Linux decides the levels and the sync. Suspects, none confirmed:

1. [S] The camera: full gain in the dark brings noise, and it is overexposed for a moment when uncovered. Any analog goggles would show it.
2. [S] Our levels: `update_levels()` ignores a jump of sync tip or blank by more than a quarter of the sync depth until 100 lines agree
   (`LEVEL_ALT_LINES`): 6.4 ms, over a third of a field, enough to be seen as a flash. Until then lines may be drawn with the wrong brightness, or the sync lost. [C, code] for the rule.
3. [S] The +3 MHz offset: a very bright or dark picture moves the FM signal, perhaps to the edge of what we receive.

**To check first: is the 6.4 ms wait the cause of the flash?** [C, code] 100 lines of 63.6 us. In that time the old tip and blank set the
threshold of the sync, the black level and the gain. It can be tried on the PC, without goggles: make a recording or made-up video jump by
more than a quarter of the sync depth, and count the lines drawn with the wrong brightness and the lock losses, with 100 lines and
with fewer. [?] The price of fewer: a short burst of noise could be taken for a new level. It is there for that reason.

To tell them apart: record 20 s with `feed_record` while the camera is covered and uncovered several times, at +3 MHz and at 0. In the
recording, see whether the flash is already in the video or comes with a change of `tip` and `blank`, a relock or a lock loss.

## 13. The line search with 60 % less work

Done on the PC, 2026-12-27: [how and how sure](xc4500-hook-surface.md), under "The line search with much less work". The picture is the same, byte for byte.
**On the goggles since 2026-12-28: [the result](#the-line-search-on-the-goggles).** Left of these steps: 4, and 5.

1. Save the installed `libanalog_view.so` (md5 `184aa03f...`). Install the new one, then off and on. The DSP image stays.
2. Analog on R1: `health.py 20`. [I] Expected: CPU about 39 % instead of 50, the viewer's thread about 24 % instead of 34, still
   60 fields/s, `bad=0` and `left_out=0`.
3. Turn the drone off for 20 s and measure again: without signal the old code needed 4.6 times the work.
4. With the video closed, `bench_draw_feed` of before and of now, on the same recorded records: the cost of each part.
5. The person looks at the picture, also when changing the channel and when the signal comes back.

### The line search on the goggles

2026-12-28, R1 with +3 MHz, `auto`, the viewer of `9f3a812` against the one installed before (`5a69303`); `health.py`, 10 to 20 s each. The goggles
were restarted for each change. Receive only.

| [C, hardware] | Before | Now |
|---|---|---|
| CPU with signal | 52.1 and 51.2 % | **45.4 to 48.5 %**, five readings |
| Viewer's thread with signal | 34.1 and 34.4 % | **26.3 to 26.7 %** |
| CPU without signal | **94.9 %**, and Linux came late 33 times in 22 s | **56.6 %**, never late |
| Viewer's thread without signal | 78.1 % | 36.7 % |

- [C, hardware] With both: 60.0 fields/s with signal, 40.0 to 40.2 us per line, `bad=0`, `left_out=0`. Both DSPs started by themselves after each restart.
- It saves less than the 39 % expected: instructions in an emulator are not time. [?] Where the rest goes; step 4 would tell.
- The two readings without signal differ in one thing: the new viewer had a picture before and lost it, the old one started without.
- Relocks grew to 51 in one session while the person moved near the goggles, and stopped when they stood still. [I] The body in the way.
- [C, hardware] `power=` went from 16 thousand to 2.6 million by closing and opening Analog, with the same viewer.
  [I] It says at which gain the radio was held, not which decoder runs; not proven, see [point 2](#is-the-gain-held-at-a-bad-moment).
- [C, host] 5 s recorded with the new viewer, as they are and with 120 disturbances added, give the same with both decoders.
- **[?]** The person has not said yet how the picture looks, nor whether it comes back well with the signal and after a change of channel.

### Where the video goes, and what would come next

| Step | Who | What |
|---|---|---|
| 1 | Core #0 | radio to video, 64 samples per record, into shared memory |
| 2 | Linux | reads all of it, finds the lines, measures levels and colour phase, copies the samples of each line into a slot with its job |
| 3 | Core #1 | takes the slot, draws the line into the frame that the display reads |

So the video leaves one DSP, passes through Linux and enters the other. The work of this point is all in step 2: Linux does the same with less
arithmetic. It still touches every sample twice [C, measured before this change]: 6.3 % of the CPU to read the records and 3.1 % to make
and write the slots. The loop around takes 3.2 %. To decide, it only needs the samples near each sync pulse.

Two ways on, neither started [I]:

1. **Linux leaves the video where it is.** Core #0 puts the least value of each 64 samples into the two unused words of the record. Linux reads the
   headers, and samples only where a pulse may be, and for the levels and the burst. Its job says where the line starts, and core #1 fetches the samples
   from the records by DMA. Linux keeps all decisions. Open: what the least value costs core #0, and the DMA core #1; a line across
   a pause of the radio, whose records do not follow each other; how long a record must stay before it is written over.
2. **A DSP finds the lines too**, and Linux little more than tells the display. Harder: noise, lost signal, field order and
   channel changes are many branches and few numbers, which suits Linux better.

Core #1 has about 23 us free per line, but the bigger picture (10) and the comb lines (7) want them too. Both ways change DSP programs and need trials in
RAM with a go-ahead.

**Order:** this point is measured: about 45 to 48 % with signal, not the 39 % hoped for. [I] The first way is the next one worth doing.

## 14. Fields that stay one line too short

Seen on the goggles on 2026-12-28 [C]: after some relocks with a weak signal, `votes=` stayed at 30 per second instead of 60 for over a minute,
though the picture kept 60 fields/s. The signal was not recorded then. It did not come back in seven later starts.

[C, host] The same state comes out of a recording with bursts of noise or weak signal added, in 8 of 240 runs, and
in the same way with the decoder of before point 13. A field that loses one line teaches the decoder a length one too short. From then on it ends
that field just before its vertical sync, so it never measures it again, and takes the source for a progressive one in every second field: those lines
are drawn in two rows, over the other field. [I] On the goggles it was this too.

Fixed on the PC: a sync that comes just after such an early end now corrects the length. [C, host] None of the 240 runs stays in that state. In
recordings with made-up radio pauses of 3 ms every 20, lines in their right row: 85.0 to 98.6 % in the longest one, 93.0 to 99.2 % in the newest.

**Not on the goggles yet.** To try: walk between the drone and the goggles until `relocks` grows, then stand still. `votes=` must go back to `0/60`.
Look also whether flashes or trembling get less (point 12) [?].
