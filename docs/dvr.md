# DVR: record the picture on the SD card

As of 2027-01-01. The code named here is in branch `dvr`. **It does not record yet:** the button, the stop, the text and the file are in the viewer; the compressor is missing. Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

Decided by the person: the goggles write compressed video. Saving the demodulated signal and converting it on a computer is out.

## The first version

| | |
|---|---|
| Start | the goggles' record button, or by itself when video comes, if `AUTO REC` is on (off at first) |
| Stop | the same button, or 10 s without video (can be set; 0 = only the button) |

Starting and stopping by arming comes later. Without `AUTO REC`, a recording does not start again by itself when the video is back after such a stop.

**`AUTO REC`** starts a recording after 2 s of video without a break. It is in the menu above the bigger picture ([big-picture.md](big-picture.md)), and is kept in the file
`/blackbox/analog_view.autorec`: there is one, or there is none. With the small picture, make the file and open the view again.

- One recording for each video. After the button, a full card or an error it does not start again until the video has been away for 10 s (or what is set for the stop), the view is
  opened again, or `AUTO REC` is put off and on. The button works as always. Putting it off does not end a recording.
- A loss shorter than 10 s stays in the same file. After a longer one the next video is a new file.
- It is the signal that starts it, not the flight: it also records on the bench, and somebody else's video on that channel. The first 2 to 2.5 s are not in the file.
- [C, host] `test_dvr_ctl`, and `make dvr-view-test` with the real loop and buttons. [?] On the goggles nothing of it has run. A weak signal and a real empty channel have to be recorded
  first, to see that the limits below neither start it in noise nor end it in flight.

- `include/dvr_ctl.h` has the rules: button, video or noise, start and stop. `test/test_dvr_ctl.c` checks them, in `make test`.
- **Video or noise:** each pull asks whether the decoder follows the lines; counted per half second, 50 % is video and under 15 % is noise, in between the last
  answer stays. [C, host] Eight recordings from the goggles, 43 s, near: 99 to 100 %. Made-up noise of three kinds: 0 %.
  [?] A weak signal, and the noise of an empty channel as the goggles receive it: no recording of them exists.
- It knows that there is video, not whose. A covered camera is still video.
- `view/dvr_rec.h` writes the MP4, tested the same way (`test/test_dvr_rec.c`). `rec_picture()` only copies; a thread writes to the card, so a slow card loses recorded
  pictures and does not hold up the view. The file is in pieces of one second, each complete, so a power cut costs the last one or two. It stops with 50 MB left.
  [C, host] 150 pictures of real H.264 (made on a Mac) in our file: macOS decodes all 150, each with the right content. Cut off at 70 % of its length, it shows 84.
  [C, simulator] DJI's own Playback plays our file: all of its pictures. There with another H.264 stream, not the goggles' encoder's.
  [C, simulator] A file cut off inside the head of a piece, or just before the end of a picture, stops Playback for good, and Back does not leave (2 of 9 cuts).
- **After a power cut the viewer cuts the unfinished end off.** An empty `ANLG0001.rec` lies beside the file while it is written. Where one is left, the file ends after its last whole
  piece; without any, it is removed. That happens within some seconds after the card is there, also while the view is closed, and before a recording. Other files are not touched: the mark
  must be there, and the file must be as we write them. Only while `/blackbox/analog_view.dvr` exists.
  [C, host] Cut at 3,000 places, the longest whole part stays. [C, simulator] Four power cuts while recording, three of them inside a piece; and DJI's Playback plays the files that stopped it before.
  [I] Somebody who opens Playback in the first seconds can be faster. [?] What a real card loses beyond the last piece.
  [?] Other programs.
- `view/dvr_view.h` connects them in the viewer. **Off unless `/blackbox/analog_view.dvr` exists:** without it the record button leaves the view, as before.
  The file holds the seconds without video until a recording ends (empty: 10).
  - Files: `DCIM/100MEDIA/ANLG0001.mp4` and so on, on the card, next to DJI's. [C, simulator] DJI's Playback lists every `.mp4` there and in the root of the card,
    whatever its name, and no other folder. A new file shows `00'00"` in the list until the goggles start again; it plays all the same.
    [?] Whether DJI's own recorder deletes our files when it makes room.
    NTSC: 30 pictures/s, without the text above the picture. PAL: below.
  - Next to the channel: `REC 0:05`, then `SAVED`, or why it does not record: `NO SD CARD`, `SD FULL`, `REC ERROR`, `ENCODER ERROR`, `NO ENCODER`, and `NOT WITH THIS PICTURE` when the
    DSP does not draw (another source).
  - The thread that finds the lines only decides; opening, compressing and writing are in two other threads with less priority.
  - Leaving the view ends the recording and closes the file in the background.
  - [C, host] `make dvr-view-test` runs the viewer's loop and its button thread with a made-up encoder and card: all of the above except a full card, which `test_dvr_rec` has.
    [?] The CPU it takes on the goggles.
- **Today the button answers `NO ENCODER`.** The place for the compressor is `dvr_encoder` in that file: open, header, picture, close.

### PAL

This branch stands on `pal`, where the DSP draws PAL too. **[C, host]** `dvr-view-test` and `test_dvr_rec`; nothing of it ran on the goggles.

- 720x576 from the top of the frame, 25 pictures/s, a key picture each second. NTSC stays 720x480 and 30.
- The compressor has a place of its own for each size: `dvr_encoder` and `dvr_encoder_pal`. Both are missing.
- An MP4 has one size. When the camera changes between NTSC and PAL during a recording, the file is closed and another one begins by itself. The time on the screen starts at 0 again.
  In the test both files together hold 3.68 s of about 3.7. The viewer needs a second or two to notice the change, and until then the first file goes on with a wrong picture.
- PAL leaves no room for the text. `REC` and what comes at the end cover the first 36 rows for 5 s, then the picture has them again. **So with PAL the time is not on the screen all the while,
  and those 5 s are in the recording**, since the compressor reads the same frame.
- The words for the compressor: seven more of them change with the size. [C, emulator] `run.sh cp_RTOSa.bin YOFF=0 CH=576 FPS=25 BITS=160000 FRAMES=33`; the test compares four pictures of each size.
- **Memory:** solved on paper, see the next part.

### With the bigger picture

This branch also stands on `strip-menu`. With `/blackbox/analog_view.scale` the state is in the strip above the picture: a red dot and the time while it records, `SAVED` in green, warnings in amber.
It stays there with the menu open and beside "EXIT ANALOG?", with NTSC and PAL, and never covers the picture. The viewer has one state for both pictures: `rec_on` and `rec_text` of `disp_ctx_t`.

- Another size or another channel does not end the recording. Nor does a short Back; leaving does.
- **The record button (`0xC8`) with the DVR on:** a short press records or stops; held for 1.5 s it leaves when it is let go. While the menu is open it is Back, so to stop a recording then, press it twice.
- **It cannot record yet, like the small picture, and here a place in memory is missing too.** `dvr_encoder_big` is its place in the code: always 1080x720, where 100 % is, so that a file keeps its size when the scale changes.
  The two others cannot be used: they expect the small frame, and the place they work in is inside the bigger one.
- **Memory:** [I] scaled from the two sizes that we know, 1080x720 needs about 2.43 MB to work in. After the records, beside the frame, 2.16 MB are left, results included. 864x576 (80 %) would need about 1.56 MB and fit.
  Open: record at most 80 %, or find more memory. To decide once the compressor is known to work at all.
- [C, host] `make dvr-view-test`, scenes "bigger", with a made-up encoder.

### Memory for the compressor

It needs 1,298,432 bytes to work in with PAL, and 1,083,392 with NTSC. With PAL only 28,672 were left beside that for the result, and a key picture is larger.

So the buffer of the signal between core #0 and Linux is half as long: 16,384 records, 137 ms, not 273. The other half is free for the results.

| Physical address | Bytes | What |
|---|---|---|
| `0x0B6E0000` | 1,572,864 | records of core #0 |
| `0x0B860000` | 4 x 241,664 | results, in turns (`DVR_RESULT_PHYS`). 606,208 bytes stay free after them |
| `0x0B9E0000` | 663,552 | the frame that the display shows |
| `0x0BA82000` | 1,298,432 | the compressor's work (`DVR_WORK_PHYS`) |

- **[C, code]** The free half was the records' own until now, so nothing else of ours or of DJI's uses it. The build fails if the parts overlap.
- **What it costs:** Linux may stop for 134 ms before video is lost, not 271. In normal flight nothing changes, neither the picture nor the delay.
- **Install the viewer, `analog_dsp` and `analog_dsp.img` together.** An older image would write over the results. So the file begins with `XCI2` now, and the viewer and `analog_dsp` refuse
  an older one: the viewer then goes on without the DSPs and says so in the log.
  After changing the image the goggles must be switched off and on, as always.
- **[C, host]** In the DSPs' code only the address where the ring starts again is different. A test compares the size in the DSP's code with the one in `xc_feed.h`.
- **[?]** Nothing of it ran on the goggles. Nothing uses the new place yet, as there is no compressor.

### Which code is the record button?

**`0xC8` records and `0xC9` is Back**, since 2027-01-02; before, this branch had them the other way round. [I] The [60v2](https://github.com/voltzium/60v2) project pressed
each on its Goggles V2 and found this (`src/channels.h`). [C, simulator] DJI's menus take `0xC9` as Back and ignore `0xC8`. The names in the device tree, `cancel_key` for `0xC8` and
`func_key` for `0xC9`, mislead. [C, log] Both arrive on our goggles; [?] which is which was not tried there. To settle it: press each once and read `key 0x..` in
`/blackbox/analog_view.log`. With the DVR on, holding `0xC8` for 1.5 s still leaves, so that a mix-up cannot lock anybody in.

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
- **Memory:** 1,083,392 bytes to work in (PAL: more, see above), and room for the result. [I] Between our frame and the draw slots, `0x0BA82000` to `0x0BBC6000` are 1,327,104 bytes, which leaves 243,712
  for the result; at 4 Mbit/s a picture is about 17 KB, a key picture some times that. The results have another place now, see "Memory for the compressor". Only the R7 trials used an address in there (`0x0BAE2000`), and they are not part of the viewer.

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
4. **PC:** put the compressor in `dvr_encoder` and `dvr_encoder_pal`, and find room for the result of PAL. The rest is connected.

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
means that it is `0xC8`. If the view closes instead, it sends another code: `grep "key 0x" /blackbox/analog_view.log`. Then hold it for 2 s: the view must close.
