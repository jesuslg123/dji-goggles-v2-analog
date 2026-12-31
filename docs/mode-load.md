# What still runs behind the picture?

The idea: DJI's own AV IN opens a screen of its own, and the rest seems to stop. Our viewer only puts its picture on top of whatever was
there. Would it be better to do as AV IN does, so that the OSD of wtfos and other things stop using the CPU?

Short answer: the plugins cost almost nothing. DJI's program itself takes 7 to 8 %, and we do not know what for. So measure first.
**Nothing here has run on the goggles yet**, except where it says [C, hardware].

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown.

## What is known

DJI's AV IN, firmware 10.05.20.64:

- [C, disassembly of `libtp1801_gui.so`] It is not another program. `GlassVideoChnlUIManager` hides the window of one channel and shows that of the
  next, all inside `dji_gls_wm150`. Its window looks for changes every 0.2 s, that of the racing channel every 1 s.
- [C, strings of `dji_gls_wm150`] A channel manager stops one channel and starts the next: "stop wireless liveview", "start av_in_chnl". AV IN sets up the
  ADV7280, the chip of the video input. [I] So the digital video stops, and the hardware of the input starts.

The OSD, `msp-osd`, from its [public source](https://github.com/fpv-wtf/msp-osd); the version on the goggles may differ [?]:

- It is on when DJI goes to channel 3 (live video) and off for any other, AV IN too.
- Off does not mean stopped: it still draws an empty screen twice per second.
- Its plane has order 2 and ours 5, so our picture covers it [I].

CPU with the viewer open and a signal, the faster line search, 2026-12-28 [C, hardware]:

| Who | CPU |
|---|---|
| Everything | 45 to 48 % |
| Our viewer's thread | 26 to 27 % |
| The rest of DJI's program, plugins included | 7 to 8 % |
| Other programs seen | about 2 % |
| The system, and what was not told apart | about 10 % |

- With the viewer closed DJI's program takes 8 % as well [C, hardware].
- No other thread of it in the lists passed 0.3 %. The OSD has a thread of its own, so [I] it is not the OSD.
- [I] It is the main thread. `health.py` hid it, because it has the same number as the process; now it shows both.

**Stopping DJI's program is no way out.** Our viewer lives in it, it feeds the watchdog that restarts the goggles, and it owns the screen
([view/README.md](../analog/view/README.md)).

## Measure

`mode_load.py` only reads, about 35 s for each mode. It refuses to save if Analog is not as the mode says, or if the picture's counters stand
still. It cannot be sure of AV IN: it shows DJI's last changes of channel, if the log has them, and the person says what they see.

Needs the human's go-ahead that day. Nothing is installed, tuned or restarted. Leave the digital drone off, and nothing in the AV IN socket.

1. Turn the goggles off and on, and wait two minutes.
2. In DJI's normal screen, no menu open, wait 10 s:

   ```bash
   python3 -B .claude/skills/goggles-dev/mode_load.py menu
   ```

3. Choose DJI's AV IN, wait 10 s. Note what the screen shows: black, blue, a warning.

   ```bash
   python3 -B .claude/skills/goggles-dev/mode_load.py avin
   ```

4. Back to the normal screen, and `menu` again. If it differs from step 2 by more than 1 point, the differences below mean little.
5. The analog camera on. Open Analog, wait for the picture and 10 s more:

   ```bash
   python3 -B .claude/skills/goggles-dev/mode_load.py viewer
   ```

6. Leave Analog, and look that DJI's screen is as before. `mode_load.py table` shows all again.

## Decide

Look at "DJI's program" without our thread: the main thread and the other threads.

| Result | Then |
|---|---|
| `avin` is lower than `menu` by 2 points or more | worth trying to change DJI's channel when Analog opens |
| About the same | the change would only bring order. Look at what the main thread does; its wake-ups per second are a first hint |
| `avin` is higher | do not copy AV IN |

If it is worth trying, **a channel of DJI's without video** looks better than AV IN [I]: the digital video stops and the OSD hides itself, and the video input
stays off. Open [?]: which number it has, whether it shows a picture of its own over ours, and whether going back always works. It needs its own
trial, with a go-ahead.

One more reason besides CPU: in the live channel DJI's program starts the digital video again when the radio link comes up ("to restart liveview in racing
channel on sdr connected") [C, string]. [?] Whether that can happen while we are tuned to an analog channel.
