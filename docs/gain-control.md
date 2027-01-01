# Our own gain control

Plan and algorithm, 2026-12-28. **Nothing here has run on the goggles.** The code exists and is [tried on a PC only](#what-exists-tried-on-a-pc-only). Firmware V01.07 of the Goggles V2, read on the PC:
`cp_X164a.bin` with TRACE32, `cp_RTOSa.bin` with llvm (hashes in [firmware-reference.md](firmware-reference.md)). Tags: **[C]** confirmed,
**[I]** inferred, **[S]** assumed, **[?]** unknown.

**Decided by the person on 2026-12-28:** the command `0x605` may be used, not only tried. If it costs no picture and is the safer way, it is the one we take. So it is
tried first (way B), and writing into the radio DSP's data memory (way A) only if B costs picture or does not work. This replaces the earlier order.
Each run on the goggles still needs the go-ahead in that session.

## Why

- [C, hardware] Parking DJI's link search ends the radio's pauses, but [the gain then stays where it was](xc4500-hook-surface.md#parking-the-search-also-freezes-the-gain).
- [C, code] The viewer parks at the first look of 60 rms or more, not at the best level, and lets go only under 10 rms for 10 ms or after 1 s without a picture.
- [C, hardware] Six starts in a row gave `power=` from 16 thousand to 2.6 million.
- [I] In flight the level falls about 20 dB for each ten times the distance, and nothing raises the gain. A start far away may clip on the way back.

With our own gain the search can stay parked from the start to the end.

## What the firmware does

The X1643 runs the gain. Addresses are its own; Linux sees its data memory at `0xF8000000` plus the same offset.

### DJI's rule

```text
wait counter not 0        -> do nothing
missing = 45 dB - power of the strongest antenna

fast, while it searches:  more than 18 dB too much -> 30 down
                          else                     -> the whole error at once
slow, while it follows:   6 or more missing        -> +3
                          3 to 5 missing           -> +1
                          -1 to +2                 -> nothing
                          3 to 5 too much          -> -3
                          more than 5 too much     -> -6
limits -45 to 60, the same gain for all antennas
```

- [C, disassembly] The structure, the target, the limits and the steps (`0x9E52`, `0xA3EA`, `0xA812`), except the two below.
- [I] The step of +3, and what happens at exactly 2 too much: two short compare instructions are not shown reliably by the disassembler.
- [C, 402 saved dumps] The target is 45 in every one, and the gain stays within -45 and 60.
- [?] The formula against the dumps: the stored errors come near it but do not all match. They may not be from the same moment as the stored powers.
- [I] One unit is 1 dB: the error in dB is added to the gain as it is.
- [C, disassembly] A wait counter (`0xAAD0`) stops the rule while it is not 0. One of DJI's gain routines (`0xA308`) sets it to at least 3. [I] It counts milliseconds.
- [C, disassembly] A reset of the control puts all four gains at 20 (`0xA0EA`).
- [I] The target is about `power=` 16 thousand in our units, the lowest of our six starts. So those may be DJI's normal point and not a fault.

**Why not let it run by itself.** [C, disassembly] It is only called when a power measurement of a reception arrives. [C, hardware] With the search parked the
gain stood still, [I] because nothing asks for those measurements then. To call it otherwise would need a change to the DSP's program. And it is made for
digital bursts: on analog video the level swings from 2 to 3,542 rms every 20 to 80 ms [C, hardware].

### Where the gain lives

[C, disassembly] DJI's rule changes the gain by writing four signed 16-bit words, one per antenna [I]. The code that prepares each reception in the state of our silent
tuning (`0x23FA0`) copies them into the radio's settings. No new tuning is part of that.

| Linux address | Content | Expected on R1 +3 MHz |
|---|---|---|
| `0xF800AD2A` | `nf` = MHz - 3186, u16 | 2475 |
| `0xF800AD2C` | bandwidth index, u16 | 4 |
| `0xF800AD2E` | silence mark, u16 | **1** |
| `0xF800AD38` to `AD3E` | the four gains, s16 | all the same |
| `0xF800AB48` to `AB4E` | state of the link, four u16 | [?] 1, 0, 2, 0 in 402 dumps of the search; our tuning asks for state 5, at once or through a queue. Phase 4 finds it |
| `0xF800AAD0` | wait counter, u32 | 0 |

[C] Our tools already read this range (`probe/hoploop.sh`). **None has ever written to it.** That Linux can write there, and that it is safe, is [?].

## The two ways to set it

| | A. Write the four words | B. Command `0x605` |
|---|---|---|
| Pause per change | [I] none: it is what DJI's rule does | [I] some milliseconds: it tunes again and sets the wait counter to 5 [C, disassembly] |
| Antennas | all four | the first two words [C, disassembly] |
| Risk | higher: a write into the memory of a running DSP; it could stop the radio or restart the goggles | lower: a path DJI made |
| Transmitting | [I] no: the words are only receive gains | [I] no after a silent tuning: the handler writes no transmit field and leaves the silence mark |
| Order | if B costs lines or does not work | **first** |

Details of the command: [to-try-on-goggles.md](to-try-on-goggles.md#setting-the-gain-ourselves).

## The algorithm

Works the same with A and B. It lives in the viewer, which already looks at the level every millisecond.

```text
START
  tune silently, leave the search 100 ms, check the silence mark and the other words
  park the search and keep it parked; 20 ms later:
  gain = 20

TO THE MIDDLE
  missing  = 10 x log10(630 thousand / power), in whole dB; negative if there is too much
  new gain = gain + missing, within the limits, the same for all antennas
  nothing is sent if the gain would not change

EVERY 10 ms: from 160 pairs of I and Q
  power   = mean square of I and Q
  clipped = share of pairs with I or Q at 3,900 or more

  within 20 ms of the start, a gain change or a channel change:
      throw the measurement away

  DOWN, if in 4 of the last 5 measurements power > 4 million or clipped >= 10 %:
      clipped >= 90 %  -> -20 dB
      clipped >= 10 %  -> -12 dB
      else             -> to the middle, from the mean of the last 5
      not sooner than 200 ms after the last change

  UP, if for a whole second no measurement reached 100 thousand:
      -> to the middle, at most +12 dB, from the highest of that second
      not sooner than 1 s after the last change

  else: leave it alone

GAIN LIMITS     -40 to 40, to be set by measuring
SIGNAL LOST     the same rule: up in steps to the limit, and wait there; the search stays parked
AFTER A CHANGE  empty the history: old measurements belong to the old gain
CHANNEL CHANGE  back to gain 20 and empty the history
END             let go of the search: DJI's rule takes over
```

| `power=` | rms | What it is |
|---|---|---|
| 8 million | 2,830 | clipping begins: amplitude 4,000 [C for the stop near 4,000, I for the power] |
| **4 million** | 2,000 | top of the good zone |
| **630 thousand** | 794 | middle: 8 dB to each edge |
| **100 thousand** | 316 | bottom of the good zone |
| 16 thousand | 126 | DJI's target [I] |

**Why like this**

- **The amplitude of FM is nearly constant**, so one measurement tells how many dB are missing. No trial and error.
- **A wide zone, 16 dB.** FM does not need an exact level, and with way B each change may cost some of the picture. DJI's dead zone is about 5 dB.
- **Hysteresis twice.** One edge to act and the middle to go to; and the edge must be passed for 40 ms (down) or a second (up). A peak of up to 20 ms, or a fade under a second, does nothing.
- **Down fast, up slowly**, as DJI does: clipping is seen at once, a low level can wait.
- **Big fixed steps when it clips.** A clipped level does not tell how much is too much. DJI takes 30 for that. Here 12 and 20 land inside the zone.
- **Throw away what comes just after a change**, as DJI's wait counter does. [S] The 20 ms are a first value: phases 5 and 6 measure how long the level takes to settle.

[C, arithmetic] For a pure carrier clipped at 4,000, in steps of 0.01 decades: every start from 4 million up to 30 dB more ends inside the zone, in two changes at most; and no
step up goes past the top. Noise, fades and a real signal are not in that sum.

Where each part comes from:

| Part | DJI's firmware [C, disassembly] | Ours |
|---|---|---|
| Error in dB, added to the gain at once | yes, in its fast mode | taken over |
| Target | 45 dB, about `power=` 16 thousand [I] | 630 thousand: FM has no high peaks to leave room for |
| Dead zone | about 5 dB | 16 dB, for few changes |
| Down | 3 or 6, or 30 when far too much | to the middle, or 12 or 20 when it clips |
| Up | 1 or 3 while it follows | to the middle, at most 12, after a whole second |
| Start | 20 | taken over |
| Wait after a change | a counter | taken over: 20 ms thrown away, history emptied, 200 ms or 1 s to the next change |
| Same gain for all antennas | yes | taken over |
| When it measures | when its search receives something | every 10 ms, with the search parked |
| Clipping | from the power; no count of clipped samples was seen [I] | counts the clipped samples too |

**If it does not obey.** Before each change, and every 100 ms, look at the words again. If the silence mark, the frequency or the state are others, if somebody else changed the
gain, or if after three changes in a row the level moved less than 2 dB within 150 ms, let go of the search and go back to today's rule (`xc_park.h`) until the viewer starts again. A change
does not count if the level was clipped or almost nothing: then nobody can tell.

**With way B:** if a change costs lines, ask for the change at the end of a field, so that part of the pause falls outside the picture.

## What exists, tried on a PC only

**Nothing of this has run on the goggles.** The trial tool knows both ways. The viewer knows only way A so far: B goes in once phase 5 has shown what it costs.

| File | What |
|---|---|
| `analog/include/xc_gain.h` | the rule: levels in, gain out |
| `analog/view/gain_radio.h` | reads the words, checks them, then writes only the four gains (A) or sends only `0x605` (B), with the frequency and bandwidth it has just seen |
| `analog/view/gain_live.h` | the whole course: tuned, parking, on, given up |
| `analog/view/gain_set.c` | the tool for phases 4 to 6: `look` only reads; `send` (B) and `set` (A) change the gain once, by 12 at most, and then watch for a second: when the gain is there, how long the wait counter runs, the lowest level, and the silence mark |
| `analog/view/analog_view.c` | uses it if `/blackbox/analog_view.gain` exists. That file holds the four state words, which only phase 4 will tell: so it cannot be on by accident |

Tests, all part of `make test`: `xc-gain-test` (every level in steps of 0.5 dB, times, peaks, fades, lost signal, new start), `gain-live-test` (made-up goggles; nothing but the
four words may ever change, each wrong word is refused, and the bytes of the command are compared), `gain-flight` (below). `make dsp-auto-test` runs the viewer with and without the switch.

[C, simulation] Six made-up flights of 2 minutes at five signal levels, `make gain-flight`:

| Gain | Clipped | Good zone | Too low | Changes per minute | Video lost, if a change costs 5 ms |
|---|---|---|---|---|---|
| fixed 0 | 0.0 % | 4.6 % | 95.2 % | 0 | 0 |
| fixed 20 | 5.3 % | 14.1 % | 79.3 % | 0 | 0 |
| fixed 40 | 22.2 % | 26.9 % | 47.2 % | 0 | 0 |
| **ours** | **0.1 %** | **42.2 %** | 56.9 % | **6.9** (17 at most) | 0.06 % |
| ideal, knows the future | 0.0 % | 52.8 % | 47.2 % | - | - |

- The rest of the time is too low even for the ideal gain: it ends at 40. **So the upper limit matters most**, and phase 7 must find it.
- DJI's rule, simplified, makes thousands of changes a minute in the same flights. It aims lower on purpose, so its time in our zone says nothing.
- [S] Distances, fading and levels are made up. This compares rules; it does not show pictures.

[C, emulator] Work on Linux, in instructions: a look (each ms) 390 instead of 190, a call between looks 22, and the dB of a change 459. It reads the DSP's memory 16 times per
look instead of 32, and that is the slow part on the goggles. [I] So no more CPU than today with a signal. Without one the search no longer pauses the radio, so the decoder
gets noise all the time and may take more.

## A second look, by another agent

2026-12-28, on a PC, against `d42b28a`. Checked here before anything was taken over.

**The zone may be too narrow.** [C, simulation; repeated here with another seed] Luma error of a PAL card after demodulating and decoding, in dB, more is better:

| `power=` | Noise comes before the gain | Noise comes after it (40 rms) |
|---|---|---|
| 400 | 35.1 | 6.0 |
| 16 thousand | 35.2 | 28.8 |
| 100 thousand | 35.3 | 33.9 |
| 630 thousand | 35.3 | 35.3 |
| 8 million, 11 % of the pairs at the stop | 35.3 | 35.1 |
| 32 million, all at the stop | 29.0 | 29.1 |

- [I] So 630 thousand is a good middle either way. Whether a low level hurts depends on where the noise comes from, and that is [?]: **phase 7 decides the lower edge.**
- [I] Some clipping does no harm; the edge at 10 % is careful.
- It used the kernel module's demodulator at 7.68 Msps, not the DSP's, and the noise is made up. No colour, no movement.

**Mended:**

- The tool and the viewer refuse `nf` 0 and a bandwidth other than 4; the viewer refuses state words over 65535.
- The tool refuses a change that it could not undo, as from 45 to 39.
- The third change without effect ends it at once, also at the limit of the gain.
- A viewer that slept counted the time as low level seen. Now only time that was measured counts, and after 100 ms of sleep the history starts anew. The patch offered
  emptied it after each 10 ms: then sleeps of 15 ms every 200 ms kept the gain from ever going up [C, test].
- A radio that obeys 60 ms late was called deaf. Now the level has 150 ms to move. [C, simulation] In its 90 flights with 60 ms of delay: 67 false alarms before, none now; none
  with 100 ms either.

**Still weak:** a radio that ignores everything is only noticed in 8 of those 90 flights (28 before), as the signal moves by itself. So never switch it on before phase 5 has shown that the
radio obeys.

**Not taken over:** going down sooner (more changes, no better), voting to go up, a wider zone before there are pictures. The phase error of its flights hardly differs between the
rules, 1.51 to 1.55 rad in the harsh ones, so it cannot choose between them.

## Plan

| Phase | What | Where | Done when |
|---|---|---|---|
| 1 **done** | `include/xc_gain.h`: the rule alone, integers only, no access to the radio | PC | tests: levels, clipping, peaks, short fades, lost signal, channel change |
| 2 **done** | A simulated flight: out and back, turns of the head, obstacles, interference. Fixed gain, DJI's rule and ours | PC | ours has the most time in the good zone, and few changes |
| 3 **done** | A small tool that reads the table above, and writes only the four gain words, only if every check below holds | PC, made-up goggles | refuses in each wrong case |
| 4 | Read only: is the table as expected, with the picture on R1? | goggles | mark 1, wait 0, gains equal, and the state words of our tuning written down here |
| 5 | **Way B**, `gain_set send`: the same gain; then 6 dB less; then back | goggles, go-ahead | see below |
| 6 | **Way A**, `gain_set set`, only if B costs lines or fails: the same three steps | goggles, go-ahead | the same; then take the one that costs less |
| 7 | Picture against gain: 2 s with `feed_record` at each of 0, 10, 20, 30 and 40, near and far, at 0 and +3 MHz | goggles | zone and limits set from pictures; is +3 MHz still needed |
| 8 | Into the viewer, behind a switch, off by default. **PC part done** | PC, then goggles | ten starts, a walk away and back, 30 minutes |

### The two tests, command by command

Each needs a go-ahead that day. Neither has been run.

**Before both.** Drone and goggles still, on the bench, picture on R1, the viewer as installed. Nothing has to be installed: the tool goes to `/tmp`, which is RAM.

```bash
sh analog/view/build.sh
adb push analog/view/dist/gain_set /tmp/gain_set
adb shell 'chmod 755 /tmp/gain_set; /tmp/gain_set look 10'
adb shell cat /blackbox/analog_view.stats
```

`look` only reads. Go on only if it says `silent 1`, `wait 0`, `parked 1`, `bandwidth 4`, the `nf` of the channel (2475 for R1 +3 MHz) and four equal gains from -40 to 40.
Write down the gain (here `G`), `nf` and the four numbers after `state` (here `S0 S1 S2 S3`). For the picture's own noise, read the stats, wait
10 s without touching anything, and read them again: how much do `relocks=` and `losses=` grow by themselves?

**Test 1: DJI's command `0x605`.**

```bash
adb shell '/tmp/gain_set send G 2475 S0 S1 S2 S3'
```

1. The same gain `G`, ten times, one each few seconds, with the stats before and after. The level does not change, so what `relocks=` and `losses=` grow
   beyond the 10 s without it is the cost of the command. The tool also prints how long the radio was busy and the lowest `power`. Ask the person what they saw.
2. `G` less 6: `power` should fall to a quarter. `look 10`: does the gain stay?
3. `G` again, and `look 5`.

**Test 2: writing the four gain words.** Only if test 1 costs picture or fails. Switch the goggles off and on first: `0x605` sets two of the four gains, and `set`
refuses when they are not all equal. Copy the tool again (`/tmp` is empty) and look again, as the numbers may be others.

```bash
adb shell '/tmp/gain_set set G 2475 S0 S1 S2 S3'
```

The same three steps with `set`. More risk: it writes into the memory of the running radio DSP, which could stop the radio or restart the goggles.

**Stop at once** and switch off if the tool says that the silence mark is not 1, or if the picture or the radio stops. No second try that day.

### Phase 5, step by step

Before: `make test` passes, the viewer runs with a picture and the search parked, drone and goggles stand still, and the person knows that the goggles may restart.

1. Read the table twice, a second apart. **Stop unless** the mark is 1, the state words those of phase 4, the wait 0, `nf` the one tuned, and the four gains equal and within the limits.
2. Set the **same** gain. Read the table and `power=` for 5 s. Nothing may change, and `relocks=` and `losses=` must not grow more than without it. **This alone shows the cost of B.** Repeat it ten times.
3. Set 6 dB less. `power=` should fall to a quarter. Watch for 10 s: does it stay, does the picture break, how many lines are lost?
4. Set the first value again.
5. Read the table a last time, and check that the goggles are healthy.

| Seen | Then |
|---|---|
| Level follows and stays, no lines lost | **this way it is**: go on to 7 |
| B works but costs lines | try A, and compare |
| The tool says that DJI's program keeps the command channel | nothing was sent. Do not stop that program; try A |
| Level follows, but DJI writes the old gain again | find out what writes it; try the other way |
| Words change, level does not | the radio does not read them while parked: the other way may still tune again |
| Words do not change | the command is ignored, or Linux cannot write there: try the other way |
| Picture or radio stops, restart, or the silence mark is not 1 | stop at once, switch off and on, no second try that day |

To undo: set the first value, or tune again, or switch the goggles off and on. It is all in RAM; nothing goes to flash.

### Rules that hold

- Receive only. No write to the silence mark, the state or anything but the four words. Never `0x602`, `0x607` or `0x60C`. [What `0x602` does](radio-rx-chain.md#what-0x602-does).
- `0x605` only for the gain, after a silent tuning, with the frequency and bandwidth already in force. AGENTS.md says so since 2026-12-28, as the person decided.
- [I] It should not transmit: the handler writes no transmit field and leaves the silence mark. Nobody has measured it, so `gain_set` watches the mark, and if it is no longer 1 the goggles are switched off.
- No program memory of any DSP.

## Open questions

- [?] Can we open `/dev/dmi_msg_amt_cmd` while DJI's program has it open? Its sister `local_cmd` answers busy.
- [?] What does B cost? It sets the wait counter to 5 [C, disassembly]; that it tunes again, and how long the video is gone, is inferred.
- [?] Is it enough that B sets only the first two of four gains?
- [?] Is the copy of the words still made while the search is parked? Everything depends on it, for A and for B.
- [?] Can the search be parked right after tuning, or does the radio need a round of it first?
- [?] Does the clipping happen before or after the stages that this gain controls? If before, less gain does not cure it.
- [?] Which gains give the best picture, near and far? A low gain may bring noise of its own.
- [?] Which antenna do we demodulate?

## Still to look at on the goggles

Nothing here is measured yet [?]. In the order of the phases; write the answer down beside each one.

| Phase | To look at | How |
|---|---|---|
| 4 | The four state words of our tuning. Are they the same while DJI searches and while parked? The viewer compares them in both | `gain_set look 10`, with the search on and parked |
| 4 | Is the wait counter 0 while parked, or does it stop at another value? Then nothing would ever be written | same |
| 5 | Does the command channel open, does the radio obey, and does the gain stay? | `gain_set send GAIN NF S0 S1 S2 S3`; `look` before and after |
| 5 | Lines lost at a change: none, as hoped, or about 5 ms? | `relocks=` and `losses=` in `analog_view.stats` (`lost=` is Linux coming late, not the radio), and a recording across the change |
| 5 | How long the level takes to follow, and to settle. We throw away 20 ms [S] and allow 150 ms before we call the radio deaf [S] | the same recording |
| 6 | Can Linux write there? | `gain_set set`, the same steps |
| 6 | Can the radio take two new gains and two old ones, between our two writes? | level and picture at many small changes; no reading from Linux can show it |
| 5 | Steps larger than 12. The viewer goes to 20 at the start, from wherever DJI left it, down to -45 | only after the small steps work |
| 7 | The upper and the lower limit. 40 and -40 are assumed, and in the simulation the upper one matters most | recordings at several gains, far away too |
| 7 | The good zone, 100 thousand to 4 million: only from arithmetic | the same recordings |
| 7 | The +3 MHz: still needed without clipping? | `R1 0` against `R1 3` at the same gain |
| 8 | Are 100 ms of search after tuning enough, or too much? | ten starts and channel changes: `gain:` in the log |
| 8 | CPU with a signal, and without one: the search no longer pauses the radio, so it may rise from 57 % [I] to 60 to 65 % | as in the measurements of the faster line search |
| 8 | Changes per minute while walking, and whether one can be seen | `gains=` in `analog_view.stats` |
| 8 | Does it ever give up by mistake? | `given up` in the log |
| 8 | Does everything return to normal after leaving Analog: DJI's search, its gain and the digital picture? | leave, `gain_set look 5`, then the digital link |

To switch it on in phase 8: write the four state words into `/blackbox/analog_view.gain`. To switch it off: delete that file. Both count from the next time Analog is opened.

If the CPU without a signal is too high: after some seconds without a picture, decode only now and then until it comes back. Not written yet.
