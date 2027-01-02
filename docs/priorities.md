# What to do next, in order

As of 2026-12-31. One list for the open pull requests, the tests on the goggles and the features to write. The steps, limits and measurements of each
are in [to-try-on-goggles.md](to-try-on-goggles.md), called "the list" here; its point numbers are kept there and do not follow this order.
The order is a recommendation: first what can lose the picture in flight, then its quality, then new features.

These notes are kept in `main`. They also speak of code that is still in pull requests, named here by their branch. The faster line search and drawing
(branch `core1-room` in older notes; points 11 and 13 of the list) are in `main` since 2026-12-31.

Every run on the goggles needs the human's go-ahead in that session. Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## Everything by priority

| | What | Kind | Why here | Where | The list |
|---|---|---|---|---|---|
| 1 | **Finish the checks of the faster line search and drawing:** look at the picture, signal coming back, channel change | test | it is in `main`, and the pull requests start from it | goggles | 11, 13 |
| 2 | **Gain at the start** | test | may decide the picture of a whole session [?]; nothing to install | goggles | 2 |
| 3 | **`field-length`:** fields one line too short (`votes=0/30`) | PR | the picture can stay with less vertical detail | goggles | 14, in its branch |
| 4 | **`weak-sync`:** vertical sync in noise | PR | keeps the picture usable at the edge of the range | goggles | - |
| 5 | **`short-delay`:** after a stop of Linux, go on with the newest video | PR | no late picture in flight; and its counter tells how often Linux is late, which nobody knows [?] | goggles | `docs/delay.md`, in its branch |
| 6 | **Record a weak signal and movement** | test | real cases to work on offline | goggles | 5 |
| 7 | **Distances, at 0 and +3 MHz** | test | is the signal still clipped, and is +3 right far away too | goggles | 1, 2 |
| 8 | **`relearn-5ms`, with the flashes at light changes** | PR, test | one test for both: cover and uncover the camera | goggles | 12 |
| 9 | **Set the gain ourselves (`0x605`)** | test | may help much, but has the most risk: radio stuck until switched off | goggles | 2 |
| 10 | **A session of over 30 minutes** | test | memory, CPU and heat, before relying on it in flight | goggles | 6 |
| 11 | **Comb lines in movement** | feature, on hold | the most visible fault left when moving | PC first | 7 |
| 12 | **`big-picture`: bigger picture**, 50 to 100 % with left and right, never deformed, **and `strip-menu`: its menu** | PR | very visible, and it takes the comb lines away too; first question: does the display take a plane of 1152x810 [?] | goggles | 10, and `docs/big-picture.md` in its branch |
| 13 | **`viewer-loop`:** fewer system calls | PR | small gain, not measured; can go with another test | goggles | - |
| 14 | **Delay from camera to screen** | test | our part is about 0.7 ms [C], the total is unknown [?] | goggles | 4 |
| 15 | **The new installer** | test | use it for the next lasting update | goggles | 3 |
| 16 | **DVR**, first with the record button | feature, in work | depends on whether Linux can reach the R7's compressor [?] | PC first | 9, [dvr.md](dvr.md) |
| 17 | **`pal`: PAL** | PR | only matters with a PAL camera; with one, move it up to 6 | goggles, PAL camera | 8 |
| 18 | **What the mod costs while it is not used** | test | expected to be under 0.5 % of the CPU [I]; only to be sure | goggles | 6 |
| 19 | **`mode-load`:** CPU of DJI's menu, AV IN and our viewer, side by side | test | what is the 7 to 8 % of DJI's program for, and can it go; about 10 minutes, only reads | goggles | `docs/mode-load.md`, in its branch |
| 20 | **`shorter-kernel`, then `antenna-sum` or `antenna-best`:** shorter FM kernel, both antennas | PR | room on core #0, and maybe a better weak signal; new DSP code, so RAM trials first | goggles | in their branches |

11 and 12 overlap: whoever wants the bigger picture can go straight to 12.

## Sessions with the goggles

1. **Nothing to install:** 1, 2, 6, 7, 18 (its first half), 19.
2. **With a new viewer:** 3, 4, 5, 8, 13. With a new DSP file too: 12.
3. **Then:** 10, 14, 15, 20, and 9 at the very end, because it may need a restart.

## Open pull requests

None of these is merged, and none has run on the goggles. All start from `main`, except `big-picture`, which stands on `pal`, `strip-menu`, which stands on
`big-picture`, and `dvr`, which stands on `strip-menu`. `relearn-5ms`, `viewer-loop`, `weak-sync` and `field-length` are independent of each other; `antenna-best`, `antenna-sum` and `shorter-kernel` change the same loop,
and of the first two only one should be merged: `antenna-sum` goes first, `antenna-best` is plan B. GitHub makes a package of each ([how](../analog/view/wtfos/README.md)).

| Branch | What it does | Measured | Missing |
|---|---|---|---|
| `field-length` | corrects a field length learnt one line too short | [C, host] runs that stay bad: 0 instead of 8 of 240 | stand between drone and goggles, then still: `votes=` back to `0/60` |
| `weak-sync` | finds the vertical sync in noise | [C, host] lines in their row 59 to 71 % instead of 3 to 11, at noise 3000 | far away or behind walls, before and after |
| `relearn-5ms` | learns the levels again sooner after a jump up | [C, host] 5.3 ms without lock instead of 25.2 | cover and uncover the camera, change channel |
| `pal` | core #1 draws PAL too, in colour | [C, host] colour error 7.5 of 128 at 25 dB, NTSC 3.1; brightness as before | a PAL camera: colour, CPU, tuning |
| `big-picture` | the picture at 50 to 100 % of 1080x720, off by default. Goes on top of `pal` | [C, host] same bytes as the C reference; at most 50.8 of 63.6 us per line, 43.4 now | everything on the goggles; the recorder (`dvr`) uses the same memory |
| `strip-menu` | a menu for band, channel and size above the bigger picture, a question before leaving, and a place for the recording state and `AUTO REC`. Of DJI's screen only the battery stays while the view is open. Goes on top of `big-picture` | [C, simulator] every button, with DJI's real interface | on the goggles: which of `0xC8` and `0xC9` is Back, is the text readable, and do DJI's icons and menus go and come back |
| `short-delay` | leaves out what waited over 20 ms, and counts the delays | [C, host] after a stop of 100 ms: 0.3 to 4 ms late instead of 100 | how often Linux is late; a limit of 5 ms |
| `viewer-loop` | fewer system calls per turn | the gain is not measured, probably small | CPU before and after, leaving and opening the view |
| `antenna-best` | takes the stronger of the two receive rings | [C, interpreter] 7.18 to 7.39 us per chunk on core #0, 6.98 before, of 8.33 | everything on the goggles |
| `antenna-sum` | adds both rings | [C, interpreter] 5.98 us per chunk | everything on the goggles |
| `shorter-kernel` | the same video in less time on core #0 | [C, interpreter] 5.36 us per chunk; no less CPU of Linux | everything on the goggles |
| `gain-control` (draft) | sets the radio's gain ourselves, off by default | [C, host] made-up flights only | whether `0x605` is obeyed and costs lines |
| `dvr` (draft) | records to the SD card, NTSC and PAL, starts by itself with the video if `AUTO REC` is on (off at first), and shows its state in the strip of `strip-menu`. Goes on top of `strip-menu` | [C, host] all but the compressor | whether Linux can reach the compressor; memory to record the bigger picture above 80 % [I] |
| `mode-load` | a tool that measures DJI's menu, AV IN and our viewer | [C, host] on made-up goggles | the measurement |

`votes=` is not the refresh rate: it counts the fields per second whose length could be measured. With `votes=0/30` the picture kept 60 fields/s [C, hardware].

## Does the faster line search weaken the signal?

No sign of it. The level was lower in most starts with its viewer, but `power=` is the level after the radio's gain, not the strength of the signal in the air.

- [C, code] It changes nothing in the tuning, the gain or `xc_park.h`, which decides when to hold the gain. `power=` is taken from the records before the decoder.
- [C, hardware] Six starts in a row with the same viewer gave from 16 thousand to 2.6 million.
- [I] So the likely cause is the gain in force at the moment we hold it. The viewer holds it at the first look that reaches 60 rms, not at the best one.
  That rule is older than this change.
- [?] Not proven: the old viewer was only started twice, and the person moved in between. Ten starts with each viewer would settle it (point 2 of the list).
- [?] Also unknown whether a low level looks worse. Too high a level clips.
