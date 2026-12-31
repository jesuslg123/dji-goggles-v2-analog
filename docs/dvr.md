# DVR: record the picture on the SD card

As of 2026-12-30. The code named here is in branch `dvr`. **It does not record yet:** the button, the stop, the text and the file are in the viewer; the compressor is missing. Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

Decided by the person: the goggles write compressed video. Saving the demodulated signal and converting it on a computer is out.

## The first version

| | |
|---|---|
| Start | the goggles' record button |
| Stop | the same button, or 10 s without video (can be set; 0 = only the button) |

Starting and stopping by arming comes later. When the video is back after such a stop, the recording does not start again by itself.

- `include/dvr_ctl.h` has the rules: button, video or noise, start and stop. `test/test_dvr_ctl.c` checks them, in `make test`.
- **Video or noise:** each pull asks whether the decoder follows the lines; counted per half second, 50 % is video and under 15 % is noise, in between the last
  answer stays. [C, host] Eight recordings from the goggles, 43 s, near: 99 to 100 %. Made-up noise of three kinds: 0 %.
  [?] A weak signal, and the noise of an empty channel as the goggles receive it: no recording of them exists.
- It knows that there is video, not whose. A covered camera is still video.
- `view/dvr_rec.h` writes the MP4, tested the same way (`test/test_dvr_rec.c`). `rec_picture()` only copies; a thread writes to the card, so a slow card loses recorded
  pictures and does not hold up the view. The file is in pieces of one second, each complete, so a power cut costs the last one or two. It stops with 50 MB left.
  [C, host] 150 pictures of real H.264 (made on a Mac) in our file: macOS decodes all 150, each with the right content. Cut off at 70 % of its length, it shows 84.
  [?] The goggles' own player and other programs.
- `view/dvr_view.h` connects them in the viewer. **Off unless `/blackbox/analog_view.dvr` exists:** without it the record button leaves the view, as before.
  The file holds the seconds without video until a recording ends (empty: 10).
  - Files: `ANALOG/ANLG0001.mp4` and so on, on the card. 30 pictures/s, without the text above the picture.
  - Next to the channel: `REC 0:05`, then `SAVED`, or why it does not record: `NO SD CARD`, `SD FULL`, `REC ERROR`, `ENCODER ERROR`, `NO ENCODER`, and `NOT WITH THIS PICTURE` when the
    DSP does not draw (PAL, or another source).
  - The thread that finds the lines only decides; opening, compressing and writing are in two other threads with less priority.
  - Leaving the view ends the recording and closes the file in the background.
  - [C, host] `make dvr-view-test` runs the viewer's loop and its button thread with a made-up encoder and card: all of the above except a full card, which `test_dvr_rec` has.
    [?] The CPU it takes on the goggles.
- **Today the button answers `NO ENCODER`.** The place for the compressor is `dvr_encoder` in that file: open, header, picture, close.

### Which code is the record button?

[C, device tree, read on 2026-12-08] `0xC9` is `func_key`, `0xC8` is `cancel_key`. [C, log] Both arrive on these goggles. The viewer leaves on both today, and
[analog-status.md](analog-status.md) calls `0xC9` Back, so one of the notes is wrong [?]. To settle it: press each once and read `key 0x..` in
`/blackbox/analog_view.log`. With the DVR on, holding `0xC9` for 1.5 s still leaves, so that a mix-up cannot lock anybody in.

## Where the compressor is

Not in Linux. This corrects the first idea, to call `duss_hal_venc_encfrm`:

- [C, symbols] `libduml_hal.so` exports it, but has no function that attaches a video encoder, and no other library or program does. [I] The calls have no driver
  behind them here.
- [C, strings and disassembly of `cp_RTOSa.bin`] The R7 has it: a driver, an encoder service, and `StartGNDAvInStoreApp`, which records DJI's **AV IN**. That way
  is: video input, scaler, compressor, stream to Linux. Linux writes the MP4 (`dji_gls_wm150`, `libduml_ffremux.so`).
- [C, disassembly] Linux starts it with a message on `/dev/dmi_media_control` [I, the device]: `mdia`, a command, two parameters. 120 starts AV IN, 102 starts
  recording (of AV IN if it runs, else of the digital picture), 103 stops.
- [C, name] The stream comes back over `/dev/dmi_liveview_store`.

### What the hardware wants for each picture

[C, disassembly] For each picture the R7 copies 128 words to `0xFD208400` to `0xFD2085FC`, writes 0 to `0xFD208620` and `0x411` to `0xFD20861C`; bit 0 of that starts it. It
answers with an interrupt; status is at `0xFD208014` (bit 0: ready), the length of the result at `0xFD208094`.

DJI's own setup code from `cp_RTOSa.bin` was run on a computer (`probe/j1_emulate/run.sh`: QEMU, the hardware replaced by plain memory), with the settings DJI records AV IN with, except the
picture rate and bit rate. [C, emulator]

- **Of the 128 words, 11 change from picture to picture:** quality and picture type, two counters, the addresses of the picture, of the two pictures it keeps, and of the result.
  `include/j1_words.h` computes them all; the test compares four pictures with the emulator's.
- The stream is H.264, High profile. Its description (SPS, PPS) comes out of the same run, and macOS accepts it as 720x480 [C, host].
- The input is NV12 with 768 bytes per line, as our picture is. [I] So it can read the picture where core #1 draws it, with nothing to copy. [?] Whether blue and red
  are in the order it expects.
- **Memory:** 1,083,392 bytes to work in, and room for the result. [I] Between our frame and the draw slots, `0x0BA82000` to `0x0BBC6000` are 1,327,104 bytes, which leaves 243,712
  for the result; at 4 Mbit/s a picture is about 17 KB, a key picture some times that. Only the R7 trials used an address in there (`0x0BAE2000`), and they are not part of the viewer.

## Three ways to give it our picture

| | Way | Good | Bad |
|---|---|---|---|
| A | Linux writes the registers | no code of DJI's is changed, little CPU [S] | [?] whether Linux may touch `0xFD208000`, and whether the block has its clock on when DJI does not record. A wrong guess restarts the goggles |
| B | The same, with the R7's own "write a word" message | that message works [C, hardware, for DDR and SRAM]; 13 messages per picture, about 400 per second [I] | [?] whether it reaches these registers, and what 400 messages per second cost. The end must be found from the result in memory |
| C | Our code in the R7 calls DJI's encoder | uses DJI's driver as it is | [C, hardware] five trials of running code there, five restarts ([log](r7-launch-hook-hardware-log.md)); changes DJI's code in use |

**A first, then B.** C only with a new idea and the person's permission.

## Next

1. **PC:** ~~the words for each picture, and the MP4~~ done, see above.
2. **Goggles:** the button codes, and one read of the compressor: see below.
3. **Goggles:** one still picture, then 10 s, then CPU and delay while recording.
4. **PC:** put the compressor in `dvr_encoder`. The rest is connected.

[?] To look at in step 3: core #1 draws into the picture while the compressor reads it, so a recorded picture can hold lines of two fields.

If the registers cannot be reached by A or B, there is no known way left without changing DJI's code.

## The first test on the goggles: can Linux read the compressor?

Prepared, never run. `probe/venc_look.c` reads one word, the picture size at `0xFD208400`, and cannot write. `probe/venc_look.sh` runs it and says whether the goggles restarted.

**Risk:** `read` may restart the goggles, or hang them until they restart. Nothing is stored, so a restart undoes everything. It needs the person's go-ahead that day, for exactly this read.
Not while flying.

**When:** while DJI records its own AV IN. Then the compressor is on for certain, and the right answer is known: `0x02c801e0` (712x480), or `0x02c80240` for PAL.

1. `sh analog/view/build.sh`. A card is in the goggles, and nobody needs them for a flight.
2. `sh analog/probe/venc_look.sh look`. Reads only files of the system. If the device tree shows an encoder, note its name, clock and status.
3. The person opens DJI's **AV IN** and starts a recording with the record button. An analog source on the AV IN socket may be needed [?].
4. `sh analog/probe/venc_look.sh read`, once.
5. Stop the recording and play it, to see that the read did no harm.
6. Only if step 4 gave the size: ask again, then `read` once more without a recording. That says whether the block stays on when DJI does not use it. This read is the riskier one.

| Answer of step 4 | Meaning |
|---|---|
| 712x480 or 712x576 | Linux can read it. Writing is a separate test, with its own go-ahead |
| 0 or `0xffffffff` | off, or closed to Linux. Way B next |
| Restart or hang | closed to Linux. Never again from Linux; way B next |

**The button codes, and the text:** no risk for the goggles beyond a new viewer. Install this branch's viewer, `touch /blackbox/analog_view.dvr`, open Analog and press the record button briefly. `NO ENCODER` above the picture
means that it is `0xC9`. If the view closes instead, it sends another code: `grep "key 0x" /blackbox/analog_view.log`. Then hold it for 2 s: the view must close.
