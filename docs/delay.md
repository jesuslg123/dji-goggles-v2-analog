# When Linux comes late: go on with the newest video

Branch `short-delay`, on top of `main`. **Nothing here has run on the goggles.**

The viewer reads the signal from a buffer of 273 ms that core #0 fills. In normal flight it reads almost at once, and nothing here changes. This is about a stop: Linux gives the core to something
else for some ms, and the video waits.

- **Before:** the viewer drew all that had waited, faster than real time. The delay went away, but slowly: the picture ran late and fast meanwhile.
- **Now:** when more than 20 ms wait, it leaves them out and goes on 1 ms behind the DSP. What happened during the stop is never shown.

The time left out goes to the decoder as a hole, so that it knows where in the picture it is. Nothing is drawn for the hole: the decoder would copy older rows into it, up to a field of them, and
those copies made the picture 8 to 14 ms late again.

Only when core #1 draws (`draw=dsp`). When Linux draws, all is as before.

## Measured on the PC

**[C, host]** `make draw-view-test`: the viewer's own loop in real time, with a made-up core #1 that takes 40 us per line. NTSC, one stop.

| Stop | Before: late at the first new line | Before: level again after | Now: late at the first new line |
|---|---|---|---|
| 10 ms | 10 ms | up to 9 ms | the same, there is no jump |
| 50 ms | 50 ms | 13 to 17 ms, by leaving two fields out; once 165 | 0 to 2 ms |
| 100 ms | 100 to 115 ms | 129 to 148 ms | 0.3 to 4 ms |
| 200 ms | 200 ms | 259 to 303 ms | 2 to 8 ms |

**[C, host]** `make xc-feed-test`, with exact times:

- After a jump each sample is in its place, also when the jump goes over pauses of the radio: 0 chunks of error in 66 jumps, half of the stops inside a pause.
- Rows of the older picture stay until all are drawn again: 18 to 31 ms on average with NTSC, 31 to 48 with PAL; at worst 44 and 59.
- Up to 50 ms the decoder keeps its lock. After 100 ms it loses it for a moment, and those times include that.

**[?]** On the goggles handing out the hole takes longer than on a PC. It should be a few ms for a stop of 100 [S].

## The limit

20 ms by default. Below, catching up takes less time than the rows of the hole stay old (two fields). To change it, no new installation: write the number of ms and open the view again.

`echo 10 > /blackbox/analog_view.late`

From 3 to 200. `0` never jumps, as before. Delete the file for 20.

A low limit has a price: each jump leaves a band of the older picture for about two fields, also in a recording, and may take a vertical sync away. Whether 5 ms is good depends on how often
Linux is 5 ms late, and nobody has measured that. So the viewer counts it now.

## The counter

At the end of `/blackbox/analog_view.stats`, since the view was opened: `late5=` `late10=` `late15=` `late20=` are the delays that reached 5, 10, 15 and 20 ms. One delay counts once in each.
`worst_ms=` is the longest, `jumps=` the jumps. The same goes to the log when the view closes.

## To try on the goggles

1. Fly or walk 10 minutes with the limit of 20 and read the stats, twice: does `late5` grow, and how fast? The delays while the view opens and at a channel change do not count for this.
2. If `late5` hardly grows: `echo 5`, and look at the picture while turning.
3. If it grows about once a second, the writing of the stats file is a suspect [S]: it happens in the same thread. Then move that away before lowering the limit.
4. CPU as before (45 to 48 %), `left_out=0`, `bad=0`.
