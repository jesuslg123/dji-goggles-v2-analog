# The bigger picture

The picture as always is 720x480 dots (NTSC) or 720x576 (PAL) in the middle of a 1440x810 panel. This makes it 50 to 100 % of
1080x720, in steps of 10, below a strip of text. **Off unless the file `/blackbox/analog_view.scale` exists.**

**State: written and tested on a PC only. Nothing of it has run on the goggles [?].**

## What the person sees

- One shape, 3:2, as 720x480 has on the panel now. NTSC and PAL the same, and no question about 4:3 or 16:9. PAL changes with
  this: dot for dot it is 720x576, a fifth taller.
- Left makes it 10 % smaller, right 10 % bigger. Up and down still change the channel. The size stays in the file, so the goggles remember it.
- The strip, always there: band, channel, size, five bars of signal, NTSC or PAL, and the recording.
  The bars are the share of lines that had a sync pulse
  of their own in the last second. The steps (80, 65, 50 and 30 %) are chosen, not measured [S].

## DJI's icons and menus

With the analog view open only the battery of the goggles stays of DJI's screen. Its card, bit rate, delay, recording and aircraft icons, its warnings ("Image Transmission Stopped" and the others that use the same three boxes) and its menus are made transparent, and come back when the view is left. This is also so with the small picture. `analog/view/dji_osd.h` does it, inside DJI's own interface, in memory only. DJI's loop looks once a second, so it can take that long.

[C, simulator] with DJI's real interface: only the battery beside the picture, also when the card is taken out; after leaving, the same icons and menus as before. Not tried on the goggles. [?] Which of DJI's warnings can come while the view is open: none of them is seen then.

## The menu

It is in the strip, so it never covers the picture. Chosen by the person on 2026-12-31 among four drawings.

Everything has one place: opening the menu only puts boxes around band, channel and size, and nothing moves.

| Button | In flight | Menu open |
|---|---|---|
| OK (centre) | opens the menu | closes it |
| Back | says `HOLD BACK TO EXIT` for 2 s | closes it |
| Back held for 1 s | leaves | leaves |
| Left, right | size | which of band, channel and size |
| Up, down | channel; held: band | the value. Down is the next channel or band, up is a bigger size |

- Leaving by holding Back was chosen by the person on 2027-01-02, instead of a press and the question "EXIT ANALOG?". It works without the strip too, where a short Back does nothing.
- Without a button for 10 s the menu closes.
- The video never stops for it, and a new channel is tuned at once.
- No entry for starting a recording or leaving: the goggles' record button and Back do that.
- **Recording:** a red dot and the time, in flight, with the menu open and beside the hint. The recorder's other words take that place without a dot:
  `SAVED` in green, warnings such as `NO SD CARD` in amber. This branch only draws them. The recorder (branch `dvr`) has to set `rec_on` and `rec_text` of
  `disp_ctx_t`, from its `g_dvr.counting` and `g_dvr.text`. Without the strip its own text above the small picture stays.
- **AUTO REC**, whether a recording starts by itself when video comes, is a fourth box where the recorder's state stands. Chosen by the person on
  2027-01-01 among five drawings. It is there only with a recorder (`recorder` of `menu_t`), so not in this branch alone. Up or down changes ON and OFF.
  While it is ON, a small `AUTO REC` stands above the state in flight too, and the state is `READY` (it will start when video comes) or `STOPPED` (it will
  not, until the video has been away or the button is pressed) when the recorder has nothing else to say. With the menu open the time stands beside ON or
  OFF, and a message takes the place of the name.
- **Which code is Back?** [C, device tree] `0xC8` is `cancel_key` and `0xC9` is `func_key`, but [C, simulator] DJI's menus take `0xC9` as Back and
  ignore `0xC8`. Both have arrived on the goggles [C, log]. So both are Back here for now, and the record button held leaves too. Press each
  once and read `key 0x..` in the log to settle it.
- Without the strip (the picture as always, or the DSP stopped) there is no menu and no hint.
- DJI's menu gets the buttons only when Back is let go, or it would take the held button as its own.

Code: `view/strip_menu.h`, with the buttons' rules and the drawing apart from the viewer.

| Size | Dots | Compared with 720x480 now |
|---|---|---|
| 100 % | 1080x720 | 2.25 times the area |
| 90 % | 972x648 | 1.82 |
| 80 % | 864x576 | 1.44 |
| 70 % | 756x504 | 1.10 |
| 60 % | 648x432 | 0.81 |
| 50 % | 540x360 | 0.56 |

Switch it on, and off again (then leave and open Analog again):

```bash
adb shell "echo 100 > /blackbox/analog_view.scale"
```

```bash
adb shell rm /blackbox/analog_view.scale
```

It needs the source `auto`. If its DSP file is missing, the memory is in use or the display refuses the frame, the viewer goes on as always.

## How it is drawn

- **Across:** a line's 405 samples are drawn at the final width at once, not enlarged from 720. So there is no second blur.
- **Down:** each field fills the whole picture. A row between two lines of the field is a mean of both, in quarters of their distance.
  The older field is not used, so nothing of the comb of [point 7](to-try-on-goggles.md) is left in movement.
- **A lost line** leaves what the field before left there. A line too weak for the DSP code is left out too; `own_rows` counts them.
- Core #1 has one loop for each size, and changes to another when a slot asks for it, between two lines. Linux only lists the rows
  that each line completes: `cvbs_big_rows()`, `xc_draw_pack_big()`.

What it costs in quality: no detail is gained, and the grain is larger. In a still picture a thin horizontal edge may tremble, because
each field has only half of the lines and they are half a line apart [I].

## Time

[C, host] From the interpreter of the real DSP code, with the packet time measured on the goggles. Of 63.6 us per line. The same
interpreter gives 42.5 to 43.4 us for the picture as always, and the goggles measured 40.0.

| Size | NTSC and PAL, longest line |
|---|---|
| 50 % | 43.9 us |
| 60 % | 45.2 us |
| 70 % | 46.0 us |
| 80 % | 49.5 us |
| 90 % | 50.8 us |
| 100 % | 50.5 us |

- A new size costs one line of up to 81 us. The ring of slots takes that.
- Latency: a line is finished about 7 us later than now. A row between two lines waits for the second one, 64 us.
- Linux: one list of up to eight rows more per line, and the strip when it changes, 124 KB [I: small. Not measured].

## Memory

- Frame: 1152x810 in the memory now kept for three small ones, `0x0B9E0000`, 1,399,680 bytes. One is used.
- Code: `analog_dsp_big.img`, 222 KB, in the DSP code window at `0x11EAC000` to `0x11EEF400`, where the usual file has nothing. So
  both can be used without switching the goggles off between them. `analog_dsp.img` is byte for byte the same as before [C, host].
- Each loop with its routines fits the program cache of 32 KB, away from the places of the stock DMA code.
- Core #1's data memory: `0x33000` to `0x3C1C0`, put back afterwards as before.

**Clash with the recorder (branch `dvr`):** its compressor uses `0x0BA82000`, inside this frame, and it is made for pictures of 720. Both together
need another place for one of them, and a decision: record the small picture or the bigger one.

## Tests on the PC [C, host]

- `test_xc_big_draw.py`: the DSP code gives the same bytes as `cvbs_big_draw()` in all six sizes, NTSC and PAL, with noise and clipped lines.
- `test_xc_big_loop.py`: the loops with lines of the real decoder: pauses, new sizes, damaged slots, time.
- `test_big.c`: each row is written once per field, at most an eighth of two lines' distance from its place.
- `test_strip_menu.c`: every button in every state, and that nothing is drawn outside the strip.
- [C, simulator] With DJI's real interface, and the bigger picture added to a copy of the simulator: menu, three quick presses of a channel, size,
  band, the hint, leaving, and DJI's menu afterwards.
- `draw-view-test`, `dsp-auto-test`: viewer and loader with made-up DSPs: sizes, buttons, a DSP that hangs, a display that refuses.

## To try on the goggles, in this order

1. **Does the display take a plane of 1152x810?** The first push says it in the log: `dsp drawing: push rc=0 shared=1`. If not, the
   viewer goes back to the picture as always.
2. `line_us` and `longest_us` in `/blackbox/analog_view.stats`: below 63, and `waiting` near 0.
3. Is the picture where it should be, is the strip readable, and are its edges visible through the lenses?
4. The button codes: left (`0xCF`), right (`0xD0`), Back and record (`0xC8` and `0xC9`, which is which?). Each press is in the log as `key 0x..`.
   Then the menu: open it, change each value, close it with Back, a short Back in flight, Back held.
5. All six sizes, back to 100 %, another channel, and out and in again.
6. By eye against the picture as always: edges in a still picture, and movement.
- DJI's icons and menus: gone with the view open, all back after leaving, also after ten times, and digital video as always.

## How DJI does it

Read in the firmware, nothing run.

- [C, disassembly of `libtp1801_gui.so`] AV IN has a "Scaling" from 50 to 100 in steps of 10, in a strip 76 dots high at the top. No question about
  the shape was found there.
- [C, disassembly of `libapp_util.so` and `cp_RTOSa.bin`] `gs_media_adjust_fov` sends the size and an offset to the other processor, which takes 50 to 100
  and picks one of its tables.
- [I] The GDC block then scales whole pictures, inside DJI's own video path. [?] Whether we could use it, and its delay. Drawing at the right
  size line by line needs no whole picture first.
