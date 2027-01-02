# XC4500 hook surface and live bring-up (2026-12-27)

## Live IQ design (2026-12-27)

How to feed the kernel with the radio's IQ without getting in the way of the
stock code. The DMA copy and a counter in the idle task have run on the
goggles, and so has the kernel, on a fixed
chunk and on live IQ. The model says it fits on average, at
about 85 % of the core **[I]**, if the data DMA copies at 200 MB/s or more. From
ordinary DDR it does 740 MB/s, and from the IQ ring **1,700 MB/s [C, hardware]**.

### 1. Run inside the idle task

A 1 ms tick cannot hold 0.7 ms of our work: it would delay the stock task by as
much. Our loop must have the lowest priority instead.

- **[C, binary]** The stock idle task ends in an empty loop: a NOP at `0x2582` and a
  branch back at `0x2584`. It holds no state there, so nothing is lost if it
  continues somewhere else.
- **[C, binary]** The scheduler is preemptive and stores the stack pointer of a
  suspended task in its control block at `+0x1C` (idle: `0x2F0`).
- **Plan.** Our hook on entry `0x11AB1480` runs once while the idle task is
  suspended. If the running task (`0x12AB0`) is `0x2F0`, the nesting count
  (`0x228`) is 1 and the saved address is `0x2582` or `0x2584`, it replaces that saved address
  with our loop in DDR. Otherwise it does nothing. It writes one word of data
  memory and no program memory.
- **[I]** From then on the stock task preempts us like it preempts idle.
- **To stop**, Linux sets a flag and the loop jumps back to `0x2582`.
- **The saved address is the word at DTCM `0x7BCAC`**, that is the saved stack
  pointer plus `0x5CC`. See the next section.

#### Reading the idle task (read-only, with the human's go-ahead)

- **[C, hardware]** Control block `0x2F0`: entry `0x2562`, stack
  `0x7AE38..0x7BDDC`, saved stack pointer `0x7B6E0` in all eight dumps. 2,216 bytes
  below it are free for that frame.
- **[C, hardware]** Only two words of the stack hold an address of the idle loop.
  `0x7BCAC` was `0x2582` or `0x2584` (9 of 60 samples). It was the only word that
  changed over the eight dumps. `0x7BCA4` was always `0x2582`.
- **[C, hardware]** In the stock event log, which records the interrupted address,
  74 of 384 entries were `0x2584` and the rest `0x2582`. **[I]** So `0x7BCAC` is the
  saved return address: the other word never changes. **[?]** What `0x7BCA4` is.
- **[I]** The part of the frame that holds vector registers is about 1,430 bytes.
  One unit needs 704 and two need 1,408, so the trap seems to save both units.
- Nothing was written. No reboot, entry `0x39D4`, 7 dji processes.

### 2. Copy the IQ with the core's data DMA

- **[C, binary]** The stock driver is at `0x11907182` (start) and `0x119071E4`
  (wait). It uses three core registers: `cpm 0x1C` external address, `0x20`
  internal address, `0x24` control. The start routine works like `memcpy`: target
  in `r0`, source in `r1`, bytes in `a0`.
- **[C, hardware]** Control is the byte count plus `0x1C000000` for external to
  DTCM, or `0x5C000000` for DTCM to external. Bit 29 is 0 when the DMA is at rest.
  **[I]** It is 1 during a copy, and the stock wait loops while it is set. An
  earlier version of this text had the direction and this bit reversed.
- **[C, binary]** There is one set of these registers, and three stock routines
  use it. Each waits for the previous copy before it starts its own.
- **[I]** From the idle task sharing is safe: with interrupts off, check that bit 29
  is 0, write the three registers, interrupts on. The stock code then waits for our copy,
  1 KB at most. From the 1 ms event it would not be safe, because it could cut in
  between the stock code's check and its start.
- **[C, host]** The kernel reads its last IQ word in packet 103 of 2,334. **[I]** So
  one IQ buffer is enough if the next copy starts there. Starting it before the
  call instead needs a second 1 KB buffer.
- **[C, hardware]** After a copy the address registers point past its end. At rest
  they showed the stock code's last copy, into DTCM from radio SRAM just below
  `0xFADCAD80`. **[I]** That is inside the range of the IQ ring, so this DMA can read
  it. The timing test below confirms it.

### 3. Follow the ring

- **[C]** The ring is three 1 ms slots of 122,880 bytes at `0xFAD76780`, that is 120
  chunks per slot. It pauses about 3 ms every 20 ms and restarts at slot 0.
- The loop stays two chunks behind the writer. It finds the writer by the first word
  of each chunk, which changes on every lap. See
  [the live loop](#live-loop).
- In a pause the loop only polls. It marks the next chunk for Linux.
- Output goes by DMA to shared DDR. Linux then only copies it to the viewer.

### 4. Interrupts

- First version: interrupts off while the kernel runs, on between chunks. The
  stock code waits at most one chunk, about 6 us **[I]**.
- **[C, host]** The kernel would also survive an interrupt at any packet: it never
  reads a register before its new value lands, and uses only registers that the
  stock trap restores. **[I]** The trap seems to save both vector units. Until a
  test confirms it, keep interrupts off.

### Time model

`xc_stream.py` runs the ring, the pauses, and stock bursts of 828 us at the
measured load. Five random runs of 2 s per row. The hand-over time and DMA speeds
are assumptions **[S]**, so all of this is **[I]**.

| Case | Core load | Lost chunks | Worst delay |
| --- | ---: | ---: | ---: |
| Design: 400 MB/s, 0.3 us hand-over | 84.7 % | 0 | 1.1 ms |
| Wait for whole slots | 84.7 % | 0 | 2.0 ms |
| DMA at 200 MB/s | 84.7 % | 0 | 1.1 ms |
| DMA at 150 MB/s | 103 % | 3.5 % | 4.4 ms |
| DMA at 123 MB/s | 120 % | 20 % | 5.1 ms |
| Hand-over of 1.5 us | 97 % | 0 | 3.7 ms |
| Stock load of 27 % | 90 % | 0 | 2.1 ms |

The DMA must stay clearly above 150 MB/s while the stock code uses it too.

**Correction.** The model spreads the stock bursts at random. On the goggles they come
in blocks of 11 ms, so real losses are higher. See [the live loop](#live-loop).

### DMA timing test

`xc_dma_stub.py` builds the hooks for tests 2 and 3 below. `xc_duty.c` times them.

- **The stub** checks that the tick interrupted the idle task (`0x12AB0` =
  `0x2F0`, nesting 1). If so it waits for the DMA, raises the busy flag, makes 1 to
  4 copies with the two stock routines, clears the flag and counts the tick. If
  not, it only counts a skipped tick. It ends in the stock handler.
- **Guards.** The generator accepts copies only from work DDR or the IQ ring to the
  free DTCM area, or from there to work DDR. It never writes radio memory. The unit
  of the size field is inferred **[I]**, so it leaves room for four times the size.
- **[C, TRACE32]** All instructions decode as intended. This caught a wrong
  condition code in the two branches, now checked against the stock bytes.
- **[C, host]** `test_xc_dma_stub.py` walks the stub: right copies when idle, none
  otherwise, balanced stack, and refused addresses.
- **Risk.** The stock wait routine has no time limit. If a copy never ends, the DSP
  stops there and the goggles need a power cycle.

#### Run from ordinary DDR

Run with the human's go-ahead, RAM only, code at `0x11ED0000..0x11ED2000` and
`0x11EE4000..0x11EE9000`, not used before in that boot. The IQ ring was not touched.

| Copy | Time per copy | Runs |
| --- | ---: | --- |
| DDR to DTCM, 1,024 bytes | **1.39 us** | 1.38, 1.40, 1.39 (4 per tick, 1.5 s) |
| DDR to DTCM, 256 bytes | 0.43 us | 0.43, 0.43 (4 per tick, 1.5 s) |
| DTCM to DDR, 256 bytes | 0.38 us | 0.38 (4 per tick, 1.5 s) |

- **[C, hardware]** Each run wrote exactly the requested bytes, equal to the
  source. So the size field counts bytes.
- **[I]** About 0.1 us of each copy is fixed cost, and the rest runs at 800 MB/s.
  An IQ chunk in and its q14 out need about 1.7 us of the 8.33 us.
- **[C, hardware]** The **first run copied the wrong way**. The stub passed the
  source first, so 256 bytes of our DDR work buffer were overwritten. The data check
  caught it before any larger copy. With the ring as source it would have written to
  radio memory. A test now fixes the argument order.
- No tick was skipped, no reboot, entry `0x39D4`, 7 dji processes, DTCM zeroed. The
  picture was not checked by eye **[?]**.

#### Run from the IQ ring

Same rules, with a separate go-ahead, code at `0x11EE9000..0x11EEC000`. TRACE32 showed
the ring only as the source of every copy. The radio was in its digital search, not
tuned to analog.

| Copy | Time per copy | Runs |
| --- | ---: | --- |
| Ring to DTCM, 1,024 bytes | **0.59 us** | 0.59, 0.60, 0.59 (4 per tick, 1.5 s) |
| Ring to DTCM, 256 bytes | 0.38 us | 0.38, 0.37 (4 per tick, 1.5 s) |

- **[C, hardware]** Each run wrote exactly the requested bytes. The content changed
  between runs. **[I]** It is IQ: values within +-421, and neighbouring samples
  correlate (0.48). The ring moves on, so it was not compared byte by byte.
- **[I]** One chunk in from the ring and its q14 out take about 1 us of the 8.33 us.
- No tick was skipped, no reboot, entry `0x39D4`, 7 dji processes, DTCM zeroed. The
  picture was not checked by eye **[?]**.
- **[?]** The speed while the radio streams IQ continuously, tuned to analog.

### Idle task test

`xc_idle_stub.py` builds the two pieces of test 4 below. **It works: our code ran in
the stock idle task for about 1.9 s, the stock task kept its share of the core, and
the idle task went back to its own loop [C, hardware].**

- **Hook.** On the 1 ms event it checks five things: Linux armed it, the idle task is
  the one running, nesting is 1, the saved stack pointer is `0x7B6E0`, and
  `0x7BCAC` holds `0x2582` or `0x2584`. If all hold, it writes the address of our loop
  to `0x7BCAC` and disarms itself. If not, it changes nothing and tries again at the
  next event. It always ends in the stock handler.
- **Loop.** It adds one to a counter in shared DDR. It uses no stack and no calls. It
  jumps back to `0x2582` when Linux sets a stop word, or **by itself at a fixed number
  of passes**, so it returns even if Linux stops answering.
- **[C, TRACE32]** All instructions decode as intended.
- **[C, host]** `test_xc_idle_stub.py` runs both in a small interpreter: one takeover
  only, nothing written in nine unexpected states, registers and stack restored, and
  both ways back.

#### Run on the goggles

Run with the human's go-ahead, RAM only, digital search, code at
`0x11EEC000..0x11EF0000`, not used before in that boot.

| | First run | Second run |
| --- | --- | --- |
| Passes | 1,000 | 2,310,133 |
| Ended by | its own limit | Linux, before the 3,000,000 limit |
| Changes to `0x7BCAC` by the hook | 1 | 1 |
| Later events that changed nothing | 52 | 42 |

- **[C, hardware]** The stock task `0x33C` used 28.4 % of the core during the second
  run, 28.7 % just before and 28.7 % just after. All 984 events in that second
  interrupted our loop, none the stock loop. So the stock code preempts ours.
- **[C, hardware]** The loop made 1.2 million passes per second in what was left.
- **[C, hardware]** After both runs `0x7BCAC` held an address of the stock loop
  again, the saved stack pointer was still `0x7B6E0`, and events found the stock loop.
- Afterwards: no reboot, entry `0x39D4`, 7 dji processes, load 22 to 29 %. The
  longest busy stretch was 828 us in three runs, and 300 us in one **[?]**. The
  picture was not checked by eye **[?]**.
- **[?]** The longest stock stretch during the takeover: `xc_load` reports it only
  when it can see the stock wait loop.
- **[?]** Runs longer than 2 s, and vector code there.

### Kernel in the idle task

`xc_idle_stub.py --kernel` adds one kernel call to each pass of the loop, for test 5
below. **It runs byte-exact there at 119,000 chunks per second [C, hardware]**, next to
the stock work. Live IQ needs 120,000 while the radio captures, about 102,000 on
average with its pauses.

- Each pass turns interrupts off, sets the eight modes and the pointers, calls the
  kernel and turns interrupts on. Then it counts the pass and checks the stop word.
- The kernel keeps nothing in registers between calls, so the stock code never has
  to save our vectors.
- It works on the same fixed chunk, in the same DTCM areas, as the
  [timed runs](#shorter-two-unit-kernel-2026-12-27). All 7,808 bytes must match again.
- **[C, host]** The tests check that every call has interrupts off, the right
  pointers and all modes, and that the loop never leaves with interrupts off.
- **[C, TRACE32]** All instructions of the loop decode as intended.

#### Run on the goggles

Run with the human's go-ahead, RAM only, digital search. Kernel at `0x11E60000`, hooks
and loops in `0x11E64000..0x11E6E000`, not used before in that boot.

| Passes | Loop at | Stock task | Chunks per second | Core time per pass |
| ---: | --- | ---: | ---: | ---: |
| 4 | `0x11E65000` | | | |
| 1,000 | `0x11E67000` | | | |
| 131,819 | `0x11E69000` | 29.6 % | 67,400 | 10.3 us |
| 230,358 | `0x11E6D000` | 29.5 % | **119,000** | **5.85 us** |

- **[C, hardware]** All 7,808 bytes match the simulator after each of the four runs.
- **[C, hardware]** The stock task kept its share: 25.1 % before, 29.5 % during, 28.2
  and 21.1 % after, inside its usual spread. It got 1,000 events per second, so
  interrupts off for one chunk lost none.
- **The code address matters.** The two long runs differ only in where the hook and
  the loop were loaded. **[I]** In the slow one the loop shared places of the 32 KB
  instruction cache with the kernel (`0x1000..0x1240` modulo `0x8000`), so they
  evicted each other on every pass. `check_cache()` now refuses that layout.
- Core time per pass is the share of the idle task divided by the rate. It includes
  the loop, its counter in DDR and the kernel.
- **[I]** With 21.5 % of stock load in receive-only mode and the pauses skipped, the
  kernel and loop bring the core to about 81 %. Copies and following the ring are
  not in that figure.
- Afterwards: no reboot, entry `0x39D4`, 7 dji processes, idle task back in its own
  loop, DTCM zeroed. The picture was not checked by eye **[?]**.

### Live loop

**It demodulates live radio IQ byte-exact, but loses 17 % of it [C, hardware]**: the
stock task takes most of 11 ms in a row, longer than the 3 ms ring can hold. See
[the run](#run-in-the-digital-search).

`xc_live_stub.py` builds the loop for test 6 below. For each chunk it waits for the
radio, copies 1 KB from the ring, runs the kernel and copies a record to shared DDR.

- **Following the ring.** The loop keeps the first word of all 360 chunks from the
  last lap. Chunk j is read when the first word of chunk j+2 has changed. Four more
  chunks are watched too, because a sample can repeat by chance.
- **Pauses.** After 150 polls in a row without a change, the loop goes back to chunk 0
  and waits there. The last two or three chunks before each pause are not used.
- **A record** has 128 bytes of video and a header: ring address, radio timer, a mark
  after a pause, and the chunk number. A longer form of 1,856 bytes also keeps the IQ
  and the kernel state, so the PC can replay each chunk and compare every byte.
- **Memory.** The first words live in DTCM `0x7AE40..0x7B3E0`. **[C, hardware]** That
  part of the idle task's stack was zero in all eight dumps, below the saved frame.
- **Registers.** The state lives in `a8` to `a15`. **[C, TRACE32]** The kernel uses no
  `a` register, and the stock DMA routines only `a0` and `a1`.
- **Timing between instructions.** The core has no interlocks. The generator keeps 4 to
  6 packets after a load or a move to an `a` register, and 3 or 4 after others. **[C,
  binary]** The stock code uses no less than 4 or 5, and 1 to 3. A separate test
  walks the image and checks every read.
- **[C, TRACE32]** All 294 instructions decode as intended.

**[C, host]** `test_xc_live_stub.py` runs the image in an interpreter with a simulated
radio: random start, pauses that begin anywhere in the ring, repeated samples, and
stock bursts of 828 us. The times are assumed **[S]**: 5.7 us for the kernel and
0.2 us per external load.

| Stock load | Result |
| --- | --- |
| 0 and 21.5 % | all chunks in order and complete, except the end before each pause |
| 27 % | in at least 8 of about 124 runs of 5,000 chunks the radio overtook the loop |

- **[I]** A chunk takes 6.97 us of the core, so 21.5 % of stock load and the pauses add
  up to about 93 %. While the radio captures it is over 100 %, and the loop catches up
  in the pauses. At 27 % that is not always enough. The time per chunk must go down
  before this can be the final design.
- Earlier versions failed in this simulator: they ran ahead of the radio after a pause
  or a late start, and one took a restart for the next chunk.

#### Run in the digital search

Run with the human's go-ahead, RAM only, radio as the stock code left it, code at
`0x11ED5000..0x11EF6000`, not used before in that boot. Times come from the radio timer
in each record, which counts down 3.247 times per us **[I]** (from `xc_load`).

| Run | Records | Result |
| --- | ---: | --- |
| Long records | 150 | in order; 60 of 60 replayed chunks match every byte |
| Video only | 2,000 | no chunk lost, one pause found |
| Video only | 30,000 in 364 ms | 17.4 % of the chunks lost, always in the same place |

- **[C, hardware]** This core reads the ring with ordinary loads. The IQ was real:
  150 different chunks, values within +-34.
- **[C, hardware]** The loop keeps up with the radio: 8.33 us per chunk when it waits
  for it, and 6.42 us when it catches up. The simulator had assumed 6.97 us.
- **[C, hardware]** In this mode the radio pauses 3.1 ms after 10.9, 11.9 or 22.9 ms. The
  pauses begin at chunk 230 or 350, not at the end of a slot. The loop found them all.
- **[C, hardware]** **The stock work is not spread out.** Every 41 ms it takes about
  836 us of each ms for 10 or 11 ms in a row, and almost nothing in between. That adds
  up to the usual 22 % average.
- **[C, hardware]** In each of those blocks our loop gets 26 chunks per ms and the radio
  writes 120. It lost exactly two laps of the ring (720 chunks) per block, and none in
  the other complete parts. The mark for Linux is not set then: only the timer shows it.
- **[I]** So the time model above and the simulator are too kind: they spread the
  bursts at random. The average load fits, but the ring is too short.
- **[I]** A bigger buffer in DDR would fix it if the copy fits in the 164 us that are left
  of each ms. At the measured speeds 120 chunks need about 72 us in from the ring and
  150 us out to DDR, so it does not fit with this DMA alone.
- Afterwards: no reboot, entry `0x39D4`, 7 dji processes, idle task in its own loop,
  DTCM zeroed, load 21 %. The picture was not checked by eye **[?]**.

#### Run tuned to analog

Same loops and rules, with a separate go-ahead. `analog_tune R1` (5658 MHz,
`SILENT_IND = 1`) for a few seconds each time, then `--restore`. The RF records showed
5658 MHz before and after each run.

| Run | Records | Result |
| --- | ---: | --- |
| Long records | 150 | in order; 60 of 60 replayed chunks match every byte |
| Video only | 30,000 in 357 ms | **17.3 % of the chunks lost**, the same pattern |

- **[C, hardware]** The pattern is the same as in the digital search, and fixed to the
  radio's. Every 41 ms: 11.9 ms of IQ, a pause of 3.1 ms, 22.9 ms of IQ, a pause of 3.1 ms.
- **[C, hardware]** In the long part, 10 bursts of 836 us start 2.05 ms after the radio
  restarts, one per ms, and end at 11.9 ms. The loop lost exactly two laps there, in all
  eight blocks, and nothing in the other parts.
- **[I]** So 21 % of average stock load hides 84 % during 10 ms. No kernel speed fixes
  that: with a 3 ms ring, the missing piece is a buffer.
- Afterwards: digital mode restored (`SILENT_IND = 0`), no reboot, entry `0x39D4`, 7 dji
  processes, DTCM zeroed. IQ was within +-526. It is not known if a video transmitter was
  on **[?]**, and the picture was not checked by eye **[?]**.

#### Ways to keep the lost 17 %

**Update:** the loss and the radio pauses come from a link search that
[can be parked](#parking-the-search). The options below are from before that.

**Decision (2026-12-27): go on with the loss for now.** See
[the next section](#from-the-dsp-to-the-viewer) for what it does to the
picture.

1. **Let another master fill a DDR buffer** during the 10 ms, about 1.2 MB per block, and
   let the DSP catch up from there. The system's AXI-DMA has read the ring before (see
   [neonlightzz-comparison.md](neonlightzz-comparison.md)). It was dropped because it saved
   little CPU on Linux, which is not the problem here. The bursts come at a fixed place, so
   it only has to run then. **[C, hardware]** It copies the ring exactly, at up to
   134 MB/s (`74212e4`). The radio writes 123 MB/s, so it just fits. **[I]** Reading from DDR costs about 0.8 us more per chunk, and
   the average load would be near 95 % of the core. That is tight. Changes no stock code.
2. **Shorten the stock work while tuned to analog.** It may be of no use there, and
   it is a search for a digital link: see [the next section](#what-the-stock-work-is). It
   changes stock behaviour, so it needs the human's decision.

### What the stock work is

**It is DJI's search for a digital link, driven by a state in data memory [C, hardware].**
`xc_msgs.c` lists the messages of task `0x33C` from Linux, read-only. Nothing was loaded on
the DSP. Tuned to R1 (`SILENT_IND = 1`), 3 s, 1,966 messages:

- **[C, hardware]** Every message is `0xC44C`, one per ms while the radio captures. It
  carries the address of the third of the IQ ring that was just written, for two antennas.
- **[C, binary]** Its handler is `0xEC88`, then `0xEAFC` and `0xA15A`. That one picks the
  code from a state from 0 to 13, the upper half of the word at DTCM `0x142A0`. The lower
  half counts messages in that state.

| State | Messages | Time each | What happens |
| ---: | --- | --- | --- |
| 4 | about 21 in a row | 8 us, the last ones 75 us | collects blocks |
| 5 | 10 in a row | **815 us** | the search, then back to 4 |

- **[C, hardware]** The search ran 73 times in 3 s, every 41 ms on average. These are the 10
  bursts that hide the ring from our loop.
- **[C, hardware]** The two radio pauses of each cycle also fall at fixed counts of state 4,
  after about 9 and 20 messages. **[I]** So the same search may ask for them. **[?]** Whether
  they go away without it.
- **[C, binary]** States 1, 2, 3 and 11 do no work. **State 2 also never changes by itself**:
  its next-state code, `0x9A88`, only returns.
- In the digital search the reader saw state 4 stay at count 18 with 286 us per message.
  **[?]** Why.

Afterwards: digital mode restored, no reboot, 7 dji processes. Linux was away during a third
of the messages, so the times above come from the others.

#### Parking the search

**With the search parked, the bursts and the radio pauses both stop [C, hardware].** Run
with the human's go-ahead, tuned to R1 (`SILENT_IND = 1`), no video transmitter. `mempoke`
wrote `0x00020000` to DTCM `0x142A0`. That is one data word: no program memory, no code
loaded. Then `xc_msgs` listed 3 s of messages.

| | Search on | Parked |
| --- | ---: | ---: |
| Time per message | 8 us, and 815 us during 10 of about every 31 | 11 us, 16 us at most |
| Longest time without a break in the messages | 21 ms | **305 ms** |
| Ring restarts seen | 17 in 598 ms | **0 in 571 ms** |

- **How breaks are told from samples that Linux missed.** Each message has a counter and the
  address of a ring third. If the time, the counter and the third advance together, the
  radio did not restart. A pause whose length fits that by chance is not seen: with the
  search on, only one of the two pauses of each cycle is. The first two stretches, 105 and
  305 ms, have no break of any kind.
- **[C, hardware]** **It did not stay parked.** After 571 ms the state was 4 again, and the
  search and its pauses came back. The ring did not restart at that moment.
- **What restarts it is a flag in the radio's message.** **[C, binary]** `0xA15A` looks at it
  before the state: if the byte at content offset `0x27` is 1, it calls `0x9A90` and clears
  the state, whatever the state was. **[C, hardware]** In four captures all 6 messages with
  the flag restarted the search, and nothing else did. On R1 two came 1,641 ms apart.
  **[I]** One step before the flag seen later in the parked run is 0 to 3 ms before the
  search came back, in messages that Linux missed.
- **[I]** So no value of the state holds for good: it has to be written again after each
  flag, about every 1.6 s.
- **[C, hardware]** The radio stayed at 5658 MHz, there was no reboot, and the search ran as
  before. Digital mode was restored, with 7 dji processes. The screen was not checked by eye
  **[?]**.
- **[I]** Parked, the radio writes 120,000 chunks per second without a stop. At 6.42 us each
  our loop needs 77 % of the core and the stock work about 1 %, so nothing should be lost.
  **[?]** Not measured with the loop.

**`xc_live_stub.py --stream --park` keeps it parked [C, hardware].** How it worked in
this run (since changed: see "Parking only at a good level"):

- With each chunk, and with interrupts off, the loop reads the state. If it is 4, it writes
  state 2 and adds one to a counter at `0x0BBDF160`. It leaves every other state alone: a
  search under way ends first, at most 10 ms.
- When the loop ends it writes `0x00040000`, only if it had parked the search and the state
  is still 2.
- The watchdog counted radio pauses, and parked there are none. It now counts laps of the
  ring too, and ends the loop 850 counts, about 2.6 s, after Linux stops clearing it.
  `--park` needs `--stream`, so it always has this watchdog.
- In the simulation, with the measured message times and two resets by the stock code, no
  chunk was lost. The same run without `--park` loses more than 10 %. The model assumes that
  the radio does not pause while parked.

#### Run with the search parked

**No chunk was lost: the DSP demodulated the radio's whole signal [C, hardware].** Run with
the human's go-ahead, RAM only, tuned to R1 (`SILENT_IND = 1`), no video transmitter. Kernel
at `0x11E60000`, hook at `0x11EF9000`, loop at `0x11EF6000`. The last 32,768 records were
read back and compared with the earlier run without `--park`:

| Last 32,768 records | Search on | Parked |
| --- | ---: | ---: |
| Time they cover | 386 ms | 273 ms |
| Chunks per second, of 120,000 | 84,819 | **119,889** |
| Radio restarts | 19 | **0** |
| Longest wait for a chunk | 3,112 us | 40 us |
| One lap of the ring | 2.4 to 10.8 ms | 3.00 ms, every time |

- The 0.1 % missing to 120,000 is within the precision of the timer rate **[I]**: chunk
  addresses follow each other without a gap in all 32,768 records.
- **[I]** The whole run, about 2.55 s and 305,868 records, had one radio pause, at its start.
  That is 849 laps of 360 chunks and 228 more, and the radio pauses after chunk 227.
- **[C, hardware]** The loop parked the search 3 times: once to start, and after each restart.
- **[C, hardware]** It ended by its own watchdog, at 850 counts, just before Linux asked. It
  started the search again itself: the state was 5 right after, without help from Linux.
- Afterwards: entry restored, digital mode restored, both DTCM areas zeroed, 7 dji processes,
  no reboot. The screen was not checked by eye **[?]**.
- **[?]** Not tested: more than 2.6 s, and the viewer reading it live.

**The same run with a camera gives a picture with no gaps [C, hardware].** Same code and
rules, an AIR65 transmitting on R1. It wrote 306,000 records, exactly 850 laps of the ring.
The last 32,768 were decoded on the PC as NTSC:

| | [First picture](#first-real-picture) | Parked |
| --- | ---: | ---: |
| Time decoded, without gaps | 273 of 386 ms | 273 of 273 ms |
| Lines guessed by the decoder | 271 of 5,327 | **0 of 3,866** |
| Times it locked again | 19 | **0** |
| Lines with colour | 3,548 | **all 3,866** |

The black and shifted lines are gone. The search was parked 3 times, and afterwards all was
as in the run above. The diagonal colour stripes are still there, so the gaps do not cause
them.

**The stripes came from our decoder, and are fixed [C, this recording and a synthetic
test].** Colour demodulation also makes a tone at twice the subcarrier, 7.16 MHz. At 7.68 Msps
it folds to 0.52 MHz, and the colour filter let half of it through. The decoder now takes it
out with a 3-tap notch, and measures the colour burst over whole periods of the tone, which
had also shifted the colours.

| | Before | After |
| --- | ---: | ---: |
| Stripes on the flat part of the recording, levels | 124 | **0.6** |
| Synthetic colour bars at 7.68 Msps, worst ripple | 115 | **4** |
| The same, bars with the right colour | 2 of 8 | **8 of 8** |

- It is used only where the tone folds below a tenth of the video rate: NTSC at 7.68 Msps and
  PAL at 9.6 Msps. The other rates are not changed.
- The cost is less colour detail across the line. It cannot be avoided at this rate: the tone
  and fine colour detail share the same frequencies. Brightness detail is the same.
- Decoding takes the same time on the PC. **[?]** Not measured on the goggles' Cortex-A7.

Next, with the human's go-ahead: [the viewer live](#prepared-the-viewer-live).

### From the DSP to the viewer

**The DSP demodulates a real FPV camera, and the picture is good [C, hardware].** The viewer
has not run with it yet. See [the run](#first-real-picture).

- **DSP.** `xc_live_stub.py --stream` has no limit of chunks. It writes records of
  96 bytes, 64 of 8-bit video at 7.68 Msps and a header, round a ring of 32,768 records
  (273 ms) at `0x0B6E0000`, and the number of records at `0x0BBDF14C`. (In the branch `dvr`: 16,384, 137 ms.)
- **It ends by itself.** The loop counts the radio's pauses at `0x0BBDF15C` and leaves at
  128 (now 850 laps and pauses), about 2.6 s. The viewer clears that word all the time, so the DSP stops if the
  viewer dies.
- **Linux.** `include/xc_feed.h` turns the records into a time-continuous stream and
  fills what is missing with the gap sample. Inside a part the ring address gives the
  exact place. The radio timer gives the lost laps and the length of the pauses.
- **Viewer.** The source `dsp` in `/blackbox/analog_view.mailbox` reads the records. It
  builds with the NDK. It does not start the DSP loop.
- **[C, host]** `test_xc_feed.c` uses the measured pattern of pauses and bursts. Every
  chunk comes out at its exact time, also after two lost laps.
- **[C, host]** The records of the tuned run give 357.1 ms of stream, as the radio timer
  says. 30 % of it is gaps: about 17 % of the IQ lost, and the radio's own pauses. The
  signal is noise, with no line rate in it. **[I]** No video transmitter was on there.

Simulated picture, 300 ms, with the real decoder **[C, host]**:

| Signal | Pauses only | Pauses and lost laps |
| --- | ---: | ---: |
| NTSC, five positions of the video against the gaps | 16 or 17 fields | the same |
| PAL, four of the five positions | 13 or 14 fields | the same |
| PAL, the worst position | 13 fields | 7 fields |

- The lock is never lost. In the worst position the gap hides every other vertical sync.
  **[I]** PAL drifts through that position, because its frame is 40 ms and the pattern
  repeats every 41 ms. Expect short moments at half rate.
- **[?]** The CPU time of the viewer with this source. **[I]** It reads about 10 MB/s of
  uncached memory. DDR gave 54 MB/s that way, so 15 to 20 % of the A7.

#### First real picture

Run with the human's go-ahead, RAM only, `analog_tune R1` (5658 MHz, `SILENT_IND = 1`), an
AIR65 transmitting on R1, code at `0x11EDE000` and `0x11EE1000`, not used before in that
boot. The records were decoded on the PC with `xc_feed_offline` and `fm_offline`.

- **[C, hardware]** The stream wrote 219,504 records. The last 32,768 were saved, all in a
  row: 386 ms of video, 29.3 % of it gaps.
- **[C, hardware]** The decoder locks as NTSC with colour: 22 fields where 23 fit, no lock
  losses. The camera picture is clear and its on-screen text can be read.
- What can be seen of the gaps: one or two wrong lines per field, and black bands only until
  the first fields fill the frame. There are also diagonal colour stripes on fine detail.
- **[C, hardware]** The watchdog works: nobody cleared `0x0BBDF15C`, and the loop left at 128.
- **[C, hardware]** The stock task kept 20.4 % of the core, with 804 events per second.
- Afterwards: digital mode restored, no reboot, entry `0x39D4`, 7 dji processes, idle task
  in its own loop, DTCM zeroed. The goggles' own screen was not checked by eye **[?]**.

#### Prepared: the viewer live

Step A has been run ([below](#step-a-the-decoder-alone-on-the-goggles)). Step B has not **[?]**. `probe/xc_live_run.sh MODE HOOK SECONDS` runs on the
goggles, for at most 60 s. It starts a reader, then the loop with `--park`, writes the CPU
counters, and undoes everything on every way out. A lost `adb` connection does not stop it.

| Step | Reader | What it changes | How to go back |
| --- | --- | --- | --- |
| A | `stream_consumer --dsp`, no screen | RAM, and copies of the files in `/data/local/tmp` | the script does it |
| B | the viewer, on the screen | one file on the user partition, and **two reboots** | put the old file back and reboot |

- Step A comes first: it gives the CPU time of the decoder and a run longer than 2.6 s
  without installing anything.
- **[C]** Step B cannot be RAM only. The library is loaded when DJI's UI starts, and the UI
  must not be restarted by hand. The installed library (2026-12-14) does not know the `dsp`
  source. No firmware partition is written.
- **[I]** The risk of step B is a library that makes the UI fail at boot. The old and new
  files ask for the same two system libraries. If `adb` still answers, putting the old file
  back undoes it.
- A reboot clears the DSP code, so it has to be loaded and checked again.
- The reader starts before the loop, because the loop ends after 2.6 s without one. When the
  reader leaves, it also tells the loop to stop.
- New in the viewer: it reads `/blackbox/analog_view.mailbox` at every start instead of only
  at boot, and `/blackbox/analog_view.off` does the same as the Back key.
- **[C, host]** `test_xc_live_run.py` runs the script against fake goggles: both modes, an
  old library, a loop that does not start or ends early, a search left parked, a tuning
  error, a wrong entry, and a termination signal. In all but the wrong entry, where nothing is
  touched, the entry, the search, the radio and the control files end as they were.

What to look at: the rate (7.68 MS/s), overruns 0, CPU below 100 %, and pictures that differ
from each other.

#### Step A: the decoder alone, on the goggles

**The DSP keeps up. Linux does not [C, hardware].** Run on 2026-12-27 with the human's go-ahead,
RAM only, same boot, R1, receive only, planned for 20 s.

- **The loop ran 22.7 s**, against 2.55 s before, and wrote **2,727,432 records: 120,046 a
  second**, the full rate. It stopped when told to. It parked the search 17 times.
- **The decoder lost 1,165,955 of those records, 43 %.** It fell a whole ring (273 ms) behind
  38 times, about every 0.6 s, and jumped forward each time.
- It used **79 % of the core** (18.0 s of 22.7 s) and the whole system 96 %. Nothing was drawn, so the
  viewer needs more than this.
- **[I]** Keeping up would take between 88 and 139 % of the core. The lower figure counts the
  filled gaps as dear as real video, the higher one as free.
- The `rate` that the program prints (about 7 MS/s) includes the filled gaps, so it hides
  the loss. Read `overruns` and `skipped`.
- The 20 pictures kept differ from each other, and the four looked at show the camera and its OSD
  clearly, with small dark and white specks along some edges. **[?]** How the time splits between reading
  the uncached records and decoding them.
- At the end the entry, the search, the radio and the DTCM areas were as before, with no reboot.
- The script wrongly reported "LOOP STOPPED": its passes took longer than 1 s on the loaded
  core, and the reader finished first. It now goes by the clock.

Step B would show this same loss, so it waits.

#### Where the CPU time goes

**Drawing the picture is the dear part [C, hardware].** `probe/xc_cost.c` timed each part on
the records left by step A, with the DSP loop stopped. Two runs agree within 1 %. One record is
64 samples, and at 120,000 a second 8.33 us is the whole core.

| Part | us per record | Share of the core |
| --- | ---: | ---: |
| Reader as it is, from the uncached ring | 2.94 | 35 % |
| Decoder: sync and colour burst, no drawing | 1.50 | 18 % |
| Decoder: drawing, in colour | 5.11 | 61 % |
| **All** | **9.55** | **115 %** |

- The rest of the system uses about 17 %, so about 83 % is free. That explains the loss.
- The reader is slow because it reads word by word. A plain copy of the same uncached bytes takes
  1.52 us, and the reader on normal memory 0.63. **[I]** Copying first would cost about 26 %
  instead of 35 %. Mapping without `O_SYNC` or reading with NEON makes no difference.
- From cached memory the copy takes 0.15 us. **[?]** That needs a kernel module that
  invalidates the cache.
- **[I]** Drawing every second field and copying first would take about 74 %, before showing
  the picture. That leaves little room, so the drawing itself has to become cheaper too.
- **[?]** How the drawing splits between brightness, the stripe filter and colour, and the
  cost of handing the picture to the display.

#### Cheaper drawing and reading

**The whole reader went from 115 % to 68 % of the core [C, hardware].** Same records and same
program (`xc_cost.c`) as before, two runs within 1 %, RAM only, radio and DSP untouched.

| Part | Before, us | Now, us | Share now |
| --- | ---: | ---: | ---: |
| Reader, from the uncached ring | 2.94 | 1.62 | 19 % |
| Decoder: sync and colour burst | 1.50 | 1.49 | 18 % |
| Decoder: drawing, in colour | 5.11 | 2.56 | 31 % |
| **All** | **9.55** | **5.67** | **68 %** |

- **[I]** With about 83 % free, some 15 % is left. **[?]** Whether that is enough live, and
  what handing the picture to the display costs.
- The uncached copy alone takes 1.52 us, so the reader has little left to gain without shorter
  records or a cached copy.

What changed:

- `src/cvbs_fast_neon.h` draws the colour lines with 8 and 16-bit arithmetic. The old code did
  most of it with 32 bits, and looked the sine up sample by sample. Now two phasors turn eight
  samples at a time, the 8x4 box is five averages of two samples, and levels are brought to
  8 bits before the picture is stretched to 720 columns.
- Lines without colour keep the old code: with the subcarrier still in, they swing past the 8-bit
  range and the picture would change. So does anything above about 11.7 Msps.
- The reader takes 16 bytes at a time from the uncached ring instead of 4, with the same output.
- **[C, host]** On the AIR65 recording the pictures differ from the old ones by 0.7 to 0.8 levels
  of 255 rms, of which 0.4 to 0.5 is the mean (the old code rounded down). At most 0.15 % of
  the brightness samples differ by more than 4 levels, and no colour sample by more than 2. The lines
  drawn and the relocks are the same.
- **[C, host]** `test_fast_render.c` compares both on synthetic PAL and NTSC video at four
  rates and four signal sizes.

#### Step A again: Linux keeps up

**The goggles decode the live camera with nothing lost [C, hardware].** Run on 2026-12-27 with the
human's go-ahead: R1, AIR65, receive only, RAM only, same boot, 22.9 s.

| | First run | Now |
| --- | ---: | ---: |
| Records from the DSP | 2,727,432 | 2,752,942 |
| Overruns | 38 | **0** |
| Records lost | 43 % | **0** |
| Fields per second | about 53, part of them from filled gaps | **60** |
| Decoder, share of the core | 79 % | 70 % |
| Whole system | 96 % | 94 % |

- The reader was at most 57 ms behind, in the first seconds, and 2 to 17 ms after that.
- **The picture still jumped once every 2.9 s. That was a rounding error of ours.** The reader
  took the radio timer as 27.055 counts per chunk. It is 27 + 1/12 (3.25 MHz): 27.0833 in the
  recording of the parked run. Without pauses to start again from, the error grew until it looked
  like a missing lap, and 360 empty chunks went in. The error predicts 8.1 of them; there were 8,
  each with a relock but the last.
- Fixed in `xc_feed.h` with the exact ratio. **[C, host]** The new long-run test gives 21 false
  laps a minute with the old value and none with the new one. **[?]** Not run on the goggles yet.
- The 24 pictures kept differ from each other, and the four looked at are clear. Bright reflections have
  black specks, and flat areas a faint diagonal pattern. **[?]** Why.
- **[I]** Only about 6 % of the core is left, before showing the picture. **[?]** Whether the
  viewer still keeps up; it can skip fields when it does not.
- The entry, the search, the radio and the DTCM areas ended as before, with no reboot.

#### Step B, first try: the viewer draws, without a picture

**The screen shows the viewer's window, flat, with no video [C, hardware].** Run on 2026-12-27 with
the human's go-ahead: new viewer installed, one reboot, R1, receive only, about 22 s.

- The goggles started normally with the new viewer, and it went to standby.
- The DSP loop kept the full rate again: 3,173,059 records. But nearly every sample was -128,
  the value the kernel gives when the IQ is almost zero. The decoder never locked. A film of the screen
  and the pictures kept by the viewer show the same flat grey.
- In the last 273 ms, 94 records in a row (0.8 ms) do hold camera video, with its line syncs. So
  the transmitter was on, and the radio gave a usable level only now and then.
- **[C, hardware]** Read from Linux afterwards, tuned to R1 with no DSP loop, the IQ level went up and
  down between 7 and 3,287 rms within tenths of a second.
- Parking the search had frozen the gain at a level that is too low: see the next section.
- **[C, hardware]** The display refused 630 of 859 pictures (`push_frame` returned -1001), and the
  core was 100 % busy. **[?]** Why. With no signal the decoder runs free, which is its dearest case.
- DDR keeps its content over a reboot, with a few bits changed: 2 bytes of our old kernel. The
  code has to be compared and loaded again every time.
- Everything ended as before: entry, search, radio, control files, DTCM areas. The new
  viewer stays installed.

#### Parking the search also freezes the gain

**With the search parked, the radio stays at the level it had at that moment, even a useless one
[C, hardware].** Two runs of 10 s with the human's go-ahead, R1, camera on, receive only, without
the DSP loop. `probe/xc_level.c` read 2 KB of IQ from Linux about 1,200 times a second and parked
the search as the loop does, with the same data word.

| Run 1 | Lowest to highest usual rms | Looks under 5 rms |
| --- | --- | ---: |
| Search on, 3 s | 2 to 3,542, changes every 20 to 80 ms | 1.6 % |
| Parked at 632 rms, 5 s | about 30 to 630, slow changes | 0 |
| Search on again, 2 s | wide swings again | 0.2 % |

In run 2 the search was parked seven times, each time just after a look under 6 rms:

| Parked at | What followed, for 0.35 to 1.1 s |
| --- | --- |
| 2 to 3 rms, 3 times | stayed at 2 to 4 rms |
| 4 to 7 rms, 3 times | stayed at 4 to 9 rms |
| 5 rms, once | 179 rms or more within 50 to 100 ms, then steady |

- **[C, host simulation]** With captured IQ scaled down, the kernel gives video from 5 rms up and
  only -128 at 3 rms and below. At 4 rms it goes silent after a few chunks. After a silent stretch it
  recovers within two chunks.
- **[I]** This explains the run without a picture: the search was parked in a low moment. The runs
  before it were parked at a good level by chance. The level was not recorded in any of them.
- **[I]** The one time that the level rose, the gain change was probably already on its way.
- **[?]** Which level is best for the picture, and how long a good level lasts: 5 s is the longest
  seen here. The camera did not move.

#### Parking only at a good level

**The picture stayed for the whole run, 23 s, with one parking [C, hardware].** Written and run on
2026-12-27, with the human's go-ahead for the run: R1, camera on, receive only, RAM only, decoder
without the screen, code at `0x11EF2000` and `0x11EFA000`.

| | Parked blindly, earlier run | This run |
| --- | ---: | ---: |
| Records from the DSP | 2,752,942 | 2,754,177 |
| Radio pauses | 0 | 0 |
| Laps counted as missing | 8 | 1, in the first second |
| Relocks | 7 | 5, all between 9 and 11 s |
| Decoder, share of the core | 70 % | 71 % |

- Linux asked for parking once and never let go. The loop wrote the state 18 times, because the
  stock code started the search again. **[?]** So the path that lets go has not run on the goggles.
- **[C, hardware]** The false missing laps are gone. The one left is in the first second. **[I]** It is a
  real loss, from a search before the parking.
- **[C, hardware]** The level, printed once a second, went from 41 to 654 rms with the gain frozen.
  The two lowest, 41 and 46 rms, are at 9 and 11 s, around the relocks. Of the 23 pictures kept, one a
  second, the ninth is noisy with displaced lines; the others show the camera and its text clearly.
- **[I]** So the picture suffers well before the 10 rms at which the rule lets go. **[?]** Whether a
  higher limit is better: a new search costs pauses too.
- The run script said "loop stopped" at the end: its reader had finished first and told the loop to
  end. Entry, search, radio and DTCM areas ended as before, 7 dji processes, no reboot.

How it works:


- **Who decides.** Linux (`include/xc_park.h`, used by the viewer and by `stream_consumer --dsp`).
  The loop only obeys a new word, `HOLD` at `0x0BBDF164`: 1 parks the search, anything else lets it
  run. The loop looks once a lap, 3 ms, and no longer at every chunk: the stock code needs 21 ms from
  its flag to the next search. Without a Linux that knows the word, nothing is parked.
- **The level.** Each record now carries two IQ samples of its chunk, in header bytes that were
  unused. Every ms or more Linux takes the mean power of 16 of them from the newest records, not from
  the ones it is decoding, which can be 30 ms old.
- **The rule.** Park at 60 rms or more. Let go after 10 ms under 10 rms, or after 1 s without a locked
  picture; in the second case the search then gets 100 ms before the next try.
- **[C, traces of `xc_level`]** Why 60: with the search on, 93 % and 65 % of the looks of the two runs
  were above it, with at most 46 ms between two of them. 7 ms later, 0.8 % and 1.7 % were under 10 rms.
  Such a wrong moment costs about 20 ms, because the rule lets go again.
- **[C, host]** `test_xc_live_stub.py` runs the loop: it parks and lets go when told, loses nothing while
  parked, and leaves a rest that is not ours alone. The interpreter gives 6.98 us per chunk, 0.016 more
  than the loop that ran on the goggles. TRACE32 decodes all instructions as intended.
- **[C, host simulation]** `test_xc_park.c`, with a gain that jumps as measured: parked blindly, 14 of
  400 runs stay silent. With the rule none does, also with slow fades. The simulated radio is a guess in
  one point: how the level changes while parked.
- **[?]** Whether a good level lasts longer than 23 s, whether a level that is too high also spoils the
  picture, and how visible each new search is.

#### On the screen: the picture is right, but the display takes 2 of them a second

Run on 2026-12-27 with the human's go-ahead: viewer with `xc_park.h` installed, one reboot, R1, receive
only, 27 s of video.

- **[C, hardware]** Decoding with the screen on loses nothing: 3,240,113 records, no missing chunk, no
  overrun, no relock in the lines printed, colour locked, one parking and no letting go. About 35 fields a
  second were drawn for the screen; the others were skipped to keep up. The core was 100 % busy.
- The eight pictures that the viewer kept show the camera and its text clearly, with wrong tones
  in the brightest area.
- **[C, hardware]** The display took 101 of 952 pictures: about 55 at the start, then 2 per report. The
  others got -1001. **[?]** What the human saw was not recorded here.

What -1001 means:

- **[C, binary]** `libduml_hal.so`: each push is a request to the display processor that waits for its
  answer. -1001 is returned when the request fails or the answer is an error.
- **[C, binary]** `cp_RTOSa.bin`: every plane has a fixed number of slots. `0x100A4EE0` refuses a frame
  when all are in use. A slot is freed only at `0x100A50B8`, called by one task (`0x100BB6F8`) that
  returns at most one frame per plane each time it wakes, and calls the owner's callback for it.
- First guess: our decoder, at nice -12 on a full core, starves DJI's threads. Called refuted at first; **open again**, see
  "Why answers are late".

Second run, same day and conditions, 24 s, with the decoder thread put to nice 0 in the middle:

| | Decoder at -12 | Decoder at 0 |
| --- | ---: | ---: |
| Pictures taken by the display | 171 of 542, nearly all in the first seconds | 3 of 216 |
| Decoder thread, share of the core | 64 % | 46 % |
| Presenter thread | 11 % | not in the list |
| `disp_hal_proces` (collects returned frames) | 3.0 % | 2.8 % |
| Core idle | 0 % | 4 % |
| Video | nothing lost | overruns, 155,749 chunks missing at the end |

- **[C, hardware]** So a lower priority does not clear the jam, and the decoder needs its -12. It does **not** show that priority did
  not start it: 171 pictures were taken and 371 refused before the change, so the jam was already there.
- **[C, binary]** Push and "give me a returned frame" share one answer channel. Each caller looks only at
  the first answer (`duss_hal_icc_peek`), and takes it only if it carries the address of its own request.
  A push looks 11 times, sleeping 1000 units in between, and then frees its request and returns -1001. The
  other caller waits without limit.
- **[I]** So one push that gives up too early leaves an answer that nobody takes, and it blocks the
  channel for both. No frame comes back, the slots fill up, and pushes keep failing. An answer is
  taken again only when a new request happens to get the old address. This fits a good start that then
  stalls, but it is not shown.
- Smallest test: time every push. A refusal for full slots comes back at once; giving up takes 11 sleeps.
  That needs a new viewer file and a reboot.

### Tests on the goggles, in order

Each needs the human's go-ahead. RAM only, receive only, fresh DDR addresses, and
the entry restored to `0x39D4` after each one. Stop at the first surprise.

1. **Find the saved address.** Done: `0x7BCAC`.
2. **Time the DMA** from ordinary DDR. Done: 740 MB/s.
3. **Time it from the IQ ring.** Done: 1,700 MB/s.
4. **Take over idle** with a counter. Done: the stock task keeps its share.
5. **Run the kernel there** on a fixed chunk. Done: exact, 119,000 chunks per second.
6. **Live IQ**: copy from the ring, demodulate, and write the output to shared DDR.
   Done in the digital search: exact, but 17 % lost while the stock task is busy.
7. **The same tuned** with `SILENT_IND = 1`. Done: same result.
8. **The stream** with a video transmitter on, decoded on the PC. Done: a clear picture.
9. **The same with the search parked.** Done: no gaps.
10. **The viewer** with that stream. The decoder alone keeps up. On the screen: a window, but no signal yet.
11. **The decoder, parking only at a good level.** Done: 23 s of picture.
12. **The same on the screen.** Decoding is complete; the display takes 2 pictures a second.

Test 5 starts with a fixed synthetic chunk and interrupts off while the kernel runs, so
the output can be compared byte by byte. Live IQ comes after that.

## Shorter two-unit kernel (2026-12-27)

`xc_native_short.py` generates the same kernel in **2,280 packets instead of
2,977** (q14 variant: 2,334 instead of 3,042). The q14 variant **runs byte-exact on
the goggles in about 5.9 us per chunk [C, hardware]**, 71 % of the 8.33 us budget;
the previous kernel took 7.1. **[I]** With the 21.5 % of the stock code the total is
about 92 %, without skipping the radio pauses. It ran on a fixed synthetic chunk,
not on live IQ.

### Run on the goggles

Run with the human's go-ahead, RAM only, in the same boot as the earlier runs.
Code at `0x11EC0000` (kernel) and `0x11EC4000`, `0x11EC6000` (stubs), not used
before in that boot. The scratch and table areas stayed zero and kept an `0xA5`
fill for 20 s before the first run, and were zeroed at the end.

| Calls per tick | Time per call | Runs |
| ---: | ---: | --- |
| 1 | 6.3 us | 6.02 (1 s), 6.57 (2 s) |
| 4 | **5.9 us** | 5.88, 6.00, 5.77 (2 s each) |

- **[C, hardware]** All **7,808 bytes** (table, IQ, scratch, state, video, q14) match
  the simulator after each of the five runs. The state is updated in place, so
  this also covers chaining. With a fixed chunk it settles after two calls.
- **[C, hardware]** The entry read back as `0x39D4` after every run and there was no
  reboot. The picture was not checked by eye **[?]**.
- The time is above the 5.4 us that 2.32 ns per packet predicted. **[?]** Why. It
  includes the stub's pointer setup, about 0.2 us per call **[I]**.
- **[C, hardware]** The first call of a tick now costs only about 0.4 us more,
  against 3 us with the previous kernel. **[?]** Why.

### What changed

- The arithmetic, buffers, state and instruction forms are those of
  `xc_native_dual.py`. Only the order and the registers differ.
- The old generator picked registers first and then scheduled, so 1,100 packets
  waited for a register. The new one names every result, drops copies and
  repeated work, turns shifted constants into table rows, and picks order and
  registers in one pass.
- A search over random priorities finds the order. The best seeds are in
  `SEEDS`, so the build is repeatable. `--search N` looks for better ones.

| Block | Packets before | Packets now |
| --- | ---: | ---: |
| Entry | 139 | 106 |
| Loop, one pass | 489 | 380 |
| Postprocessing | 855 | 635 |

- **[C, host]** The loop cannot get much shorter this way. Its longest dependency
  chain is 280 packets, mostly the 13 division steps of the angle. Unrolling it
  two or four times gave no gain.

### Checks

- **[C, host]** In the packet simulator video, q14 and chained state match the
  one-unit kernel over 2,760 random chunks and the streams in
  `test_xc_native_short.py`.
- **[C, host]** No distance between two instructions is shorter than in the three
  images that were exact on the goggles. Pairs never seen there keep seven packets.
- **[C, TRACE32]** All packets of both variants decode, with the intended
  registers and pointers.

### Memory layout

The table grew from 2,752 to 3,264 bytes, so the buffers swapped places. Both
areas are the ones already checked as unused. **Correction:** `0x77000` is inside a stock task's
[stack](#our-buffer-on-core-0-lies-in-a-stock-tasks-stack) **[C, hardware]**.

| DTCM | Content |
| --- | --- |
| `0x25580..0x25FE0` | scratch |
| `0x77000..0x78420` | table, IQ, state (in place), video, q14 |

`xc_bench_stub.py --short-work 0x25580` builds the stub for it.

### Can the stock code be stopped instead?

Not recommended, and with this kernel not needed.

- **[C, binary]** The task that takes the 21 % (`0x220F8`) is a message loop. It
  takes messages from a queue, picks a handler by message number, and posts
  replies. Failed checks in it call `0x11901E64`, which looks like the error
  routine **[I]**.
- **[I]** If it stopped, its queue would fill and the radio side would lose its
  answers. **[?]** Whether IQ would keep flowing, or the DSP would report an
  error and reboot the radio.
- **[C, binary]** Core #1 has the same kind of RTOS and idle task (entry `0x23EC`).
  **[I]** It is the better way to more time than stopping core #0's work, but no
  safe way to run our code there is known yet.

## Measuring the stock DSP load (2026-12-27)

The kernel leaves about 15 % of core #0. This measurement tells whether the
stock work fits in that. **It does not: with the analog receive-only tuning the
stock code uses 21.5 %.** The total only gets below 100 % if the kernel skips the
radio pauses.

### Result with the analog receive-only tuning

R1, 5658 MHz, `SILENT_IND=1`, no VTX noted, `analog_dma` loaded and no viewer.
Runs of 2 s, before, during and after the tuning:

| Radio | Core busy | Events per second |
| --- | --- | --- |
| Digital search, before | 26.0, 23.7, 22.3 % | 906, 848, 822 |
| Tuned to R1 | 21.6, 21.8, 21.4, 21.3, 21.7 % | 805, 806, 806, 805, 804 |
| Digital search, after | 23.4, 22.4, 24.3 % | 844, 822, 877 |

- **[C]** Tuned, the load is 21.5 % on average and steady. The last two tuned runs
  sampled every 0.2 ms and agree with the others.
- **[C]** The same task `0x33C` takes 20.9 % of the 21.6 %, so it is not only
  digital search work. The longest busy stretch is still 828 us.
- **[C]** The RF records showed 5658 MHz in all four dumps taken while tuned.
  Before and after they hopped between 5745, 5766 and 5839 MHz.
- `analog_tune --restore` put the radio back. No reboot, entry `0x11AB1480` still
  `0x39D4`, 7 dji processes. The picture was not checked by eye.

What it means for the kernel, at 7.1 us per 8.33 us chunk:

- **[I]** On every chunk it needs 85 %, so the total is about 107 %. To fit, a
  chunk must take less than 6.5 us.
- **[I]** The radio writes no IQ for about 3 ms in every 20 ms. Skipping those
  chunks lowers the kernel to about 73 % and the total to about 94 %. That leaves
  6 % for copying IQ, output and the cold start of each call. **[?]** Whether
  that is enough.
- **[I]** Either way it needs a queue: the stock task holds the core for up to
  0.83 ms, and work left over must wait for the next radio pause.

### Result on the goggles, tuning left as found

Nine runs of 2 s each, read-only, nothing loaded on the DSP:

| Time between samples | Core busy |
| --- | --- |
| 1.1 us | 25.5, 26.9, 27.1, 21.8, 26.2 % |
| 61 us | 23.6, 26.0 % |
| 240 us | 27.4, 24.6 % |

- **[C]** The core is busy 21.8 to 27.4 % of the time, 25.4 % on average.
  Sampling 200 times less often gives the same range, so the sampling does not
  cause the load.
- **[C]** Handling events takes 0.8 %. The rest is one task, control block
  `0x33C`, entry `0x220F8`: [the search for a digital link](#what-the-stock-work-is).
- **[C]** The longest busy stretch was 828 us in most runs and 917 us once. The
  longest free stretch was 0.99 ms.
- **[C]** The idle task is control block `0x2F0`, entry `0x2562`. It was running
  in 1,035 of the 1,041 events that voted in the first three runs.
- **[C]** Only event `0x4F` was logged. In a dump of the log most entries are
  about 3,250 radio timer ticks apart, and the timer counts down at 3.25 MHz.
  **[I]** So it is a 1 ms tick. **[?]** Why the average is only 820 to 930
  events per second.
- **[?]** The tuning state was not recorded. **[I]** It was the digital search, as
  found later in the same boot.
- Afterwards: no reboot, entry `0x11AB1480` still `0x39D4`, 7 dji processes. The
  picture was not checked by eye.

### What the firmware exposes

Read from `cp_X450a.bin` (SHA-256 `3ff5b01e3c94a04da4ce9346b54d31b570ce6579e51a07b54f8eae6960a53835`)
in TRACE32. It is the only variant whose dispatch table is at `0x11AB1340` and
which registers `0x39D4` as the handler of event `0x4F`, as on the goggles.

- **[C, binary]** Core #0 runs a preemptive RTOS. Interrupt entry `0x2A44` posts
  an event and raises a software trap. One of three trap levels then calls the
  handler from the table. The entry we hook, `0x11AB1480`, is event `0x4F`.
- **[C, binary]** DTCM `0x228` (16 bits) counts nested traps. DTCM `0x12AB0`
  holds the control block of the running task.
- **[C, binary]** Every handled event is logged at `0x11AB172C`: a 7-bit index,
  then 128 entries with trap level, event id, radio timer and the interrupted
  address. This is the DDR page we already read.
- **[C, binary]** Task `0x2562` ends in a branch to itself at `0x2582`. It is the
  idle task, with priority byte `0x7F` in the task table.

### Method

`xc_load.c` samples the two DTCM words from Linux and reads the event log. The
core is free when no trap is nested and the idle task runs. The tool finds the
idle task itself: it is the one running when events interrupt the wait loop. It
prints no load figure if that is unclear.

- It **writes nothing and runs no code on the DSP**. No hook, no DDR code.
- It reads through `/dev/mem` only: DTCM pages `0xF8800000` and `0xF8812000`, and
  DDR page `0x11AB1000`. The whole DTCM has been dumped from Linux before.
- It does not see interrupt entries before the trap, so the result is slightly
  low. **[S]** They are short; the event rate gives a bound.
- Linux sampling adds DTCM reads. A second argument pauses between samples, to
  check that they do not change the result.
- `./build/xc_load --selftest` checks the arithmetic on a synthetic load.

### Steps (need the human's go-ahead)

1. Check that the entry holds `0x39D4` and note uptime. Done.
2. Run `xc_load 2000` three times with the goggles as they are. Done.
3. Tune with `analog_tune` (`SILENT_IND=1`) and run it three times more. Done.
4. Check uptime and restore the previous tuning. Done.

## Load of the second XC4500 (2026-12-27)

**Core #1 does nothing while the goggles receive analog video.** Measured with `xc_load --core1`, read
only, nothing loaded on the DSP, in a boot with the viewer installed but on standby.

| Radio | Runs | Idle task running | Events handled |
| --- | --- | --- | --- |
| Digital search, before | 2 s at 1.2 us per sample, 2 s at 230 us | 100.00 % | 0 |
| R1, `SILENT_IND=1` | the same | 100.00 % | 0 |
| Digital search, after | the same | 100.00 % | 0 |

Core #0 measured 21.2 % busy in the same R1 session, as before.

- **[C, binary]** Core #1 has the same RTOS layout: nesting count at DTCM `0x228`, running task at
  `0xA968`, event table at `0x11FB1908` and event log at `0x11FB1CF4`. The idle task has entry `0x23EC`
  and ends in a branch to itself at `0x240C`.
- **[C, hardware]** The running task was control block `0x2F0`, which holds entry `0x23EC`: the idle task.
- **[C, hardware]** The core is not stopped: the counter at DTCM `0xCE2C` went on at about 1 kHz.
- That 1 kHz work passes outside the event traps, so this method does not see it. **[S]** It is short.
  **[?]** Its exact cost, and the load with a digital link up, which was not tried.
- **[?]** Whether both cores at full load slow each other down through shared memory.

A possible way in:

- **[C, hardware]** The log held 16 events from about 760 s of uptime, then 20 after the test. All
  of them interrupted the idle loop. The ids seen are `0x21`, `0x1E` and `0x51`.
- **[C, hardware]** Tuning sends event `0x21` (shown by the run below). In this test, by the radio timer, one falls on each of the two tuning commands of
  this test. A third came about 7 s later, cause unknown **[?]**.
- **[C, hardware]** Its handler address is a word in DDR, `0x11FB1990`, which holds `0x62A8`.
- **[I]** So a hook there, chained to `0x62A8`, would run once when Linux tunes. The earlier test that
  patched the entries for 250 ms each saw nothing because these events are rare.
- A handler that does not return would block this core's messages. The first test should
  only count and return.

### First code on the second core: it runs

Run on 2026-12-27 with the human's go-ahead, RAM only, receive only:

- **[C, hardware]** The counter went 0, 1, 2, 3, 4: one step for each of the four tuning commands. The event log
  gained four entries in that time, all `0x21`.
- **[C, hardware]** So core #1 runs our code from `0x11EFE000`, writes shared DDR at `0x0BBDF180`, and takes a
  new handler address from its DDR table without a reboot.
- **[C, hardware]** Stock work went on: the 1 kHz counter kept moving, and afterwards the entry held `0x62A8`, the core
  was in its idle task, core #0 measured 20.4 % busy, 7 dji processes ran and there was no reboot.
- The launcher first said "not clear": it read the log one entry too early. The log index names the newest
  entry. `xc_load` leaves that one for the next pass on purpose.
- The code is still in DDR but nothing points to it. `0x11EFE000` is used up for this boot: core #1 may have it
  in its cache.
- **[?]** Not shown: code that runs for long or often, vector code, or access to the screen's memory. The
  digital link was not tried.

The preparation, as written before the run:


`xc_core1_stub.py` builds nine instructions: add one to `0x0BBDF180`, then jump to `0x62A8`. The
registers it uses are saved on the stack and restored. `xc_core1_run.sh` puts it in the entry, tunes to R1
and back twice, and undoes everything.

What supports it:

- **[C, TRACE32]** The nine instructions decode as intended. Our interpreter ends at `0x62A8` with the same
  registers and stack. TRACE32 here only decodes: it does not step this core, so the code has not run
  in a CEVA simulator.
- **[C, hardware]** The same counting sequence ran on core #0, with another address and another handler.
- **[C, binary]** Both cores set up their program cache and their memory regions with the same code, apart
  from addresses. **[I]** So core #1 can also run code from `0x11E50000..0x11F00000`.
- **[C, binary]** Stock code of core #1 writes `0x0B6DA004`, in the same shared memory as the counter.

Risks:

- **[I]** If core #1 cannot run code from there, it stops or raises an error, and the goggles may reboot. That
  undoes everything: only RAM changes. No flash, no program memory (PTCM), no transmission.
- **[?]** The core might keep an old copy of the entry in a data cache. Then the counter stays at zero.

Steps, about 15 s, **need the human's go-ahead**:

1. Check the entry (`0x62A8`), that core #1 is idle and its 1 kHz counter moves, that the counter word is zero and that
   `0x11EFE000` has not been used. Load the hook there and read it back.
2. Change the entry, tune to R1 receive only, restore. Twice.
3. Put `0x62A8` back, also on any error or signal. Check it, the 1 kHz counter and the DJI processes.

It works if the counter equals the number of `0x21` events that the log gained, and is not zero.

To undo by hand: `mempoke 11FB1990 62A8`, or reboot.

## A picture that no Linux code copies (2026-12-27)

Run on 2026-12-27 with the human's go-ahead: new viewer installed, one reboot, 10 s, receive only.

- **[C, hardware]** Core #1 painted the band: all 49,152 bytes were right, and the row above and the row below had not
  changed. It ran once, for one tuning command.
- **[C, hardware]** The display processor accepted the frame with the shared-memory address (`rc=0`, address
  replaced) in 724 us.
- **[C, seen by the human]** The band was seen on the screen. The frame was pushed once, before the band was painted, so
  **the display reads that memory itself, again and again, and shows what the DSP writes there.**
- **[C, hardware]** Second run, same boot, code at `0x11EFD000`, 20 s: same result, band exact, frame accepted in 501 us.
- **[I]** So a picture drawn by a DSP needs no copy, and no push to change. Drawing in the frame on show can tear;
  two or three frames in turn avoid that at the cost of one push each.
- **[?]** The delay from the DSP's write to the light, and how fast core #1 can draw a real picture.
- Afterwards: entry `0x62A8`, core #1 idle and its 1 kHz counter moving, 7 dji processes, no reboot, viewer on standby.

The preparation, as written before the run:


If a DSP draws the picture and the screen reads it where it was drawn, Linux only has to send a message.

**The screen's own buffers are the wrong place to write.** The viewer's buffers were at `0x18825000` and `0x18C99000`, inside
the RAM that Linux manages **[C, hardware]**. A wrong address there damages Linux, and **[?]** whether the memory
protection lets a DSP write there is unknown. So the test turns it round: **the screen reads from the
memory that the DSPs already share with Linux.**

- **[C, binary]** For each picture `libduml_hal.so` sends the display processor a physical address and a size. It gets the
  address from `duss_hal_mem_get_phys_addr`, through a symbol that a preloaded library can replace.
- **[C, binary]** The queue in `cp_RTOSa.bin` (`0x100BC104`, `0x100A4EE0`) does not look at the address.
  **[?]** Whether something later does.
- **[I]** The display can read that memory: the same processor decodes DJI's digital video for the screen, in
  memory reserved for the radio side. Not shown for this area.

What was built:

- The viewer's source `panel` draws a dark frame with the text "SHARED MEMORY" at `0x0B9E0000` (663,552 bytes: after the
  record ring, before the older control page), and pushes it **once** with that address.
- `xc_core1_stub.py --paint` fills rows 256 to 319 of that frame from core #1, then counts and jumps to the stock handler.
  It is a fixed loop of 12,288 word stores. **[I]** A few milliseconds; the core does nothing else.
- `xc_panel_run.sh` runs both and undoes them. If the display does not take the frame, no DSP code runs.
- The viewer also logs how long pushes take, taken and refused. The next video run can then tell full slots
  from a push that gave up.

**It works if** the screen shows the dark frame and, about 3 s later, a lighter band across the middle. Linux
never draws that band. A readback checks every byte of the band and one row on each side.

Risks:

- **[?]** If the display cannot read that memory, the screen may stay black or show noise, or the goggles may
  reboot. A reboot undoes all but the installed viewer file.
- The viewer file stays after a reboot. The previous one was rebuilt and is byte-identical to the installed one, so it
  can be put back. The new viewer does nothing until its menu entry or start file is used.
- Flash firmware, program memory (PTCM) and transmission are not touched. No DSP write goes to Linux's RAM.

Steps, **need the human's go-ahead**: install the viewer, reboot, check that `0x11EFC000` is fresh and the frame area is
quiet, run for 10 s with the human looking at the screen, check health.

- **[C, host]** Decoded with TRACE32; run in our interpreter, which wrote only the band; script and launcher run
  against fake goggles.

## The refused pictures: the push gives up waiting (2026-12-27)

About 20 s of video on R1, DSP feed, the viewer that times each push. Same boot as the band test, receive only.

| Pushes | Count | Mean | Longest |
|---|---|---|---|
| taken | 104 | 714 us | 8,432 us |
| refused (`-1001`) | 862 | 11,667 us | 24,448 us |

- **[C, hardware]** All 862 refusals took over 8 ms; none came back at once. The first 101 pictures were taken with 100 refusals
  already counted at the first statistics line; from 104 on, none was taken until the stop.
- **[I]** So the refusal is not the display processor answering "slots full", which should come back about as fast as an
  accepted push. The time fits a push that sleeps, looks for its answer, and gives up. This rests on the time and on
  the code read before; the answer channel itself was not looked at.
- **[I]** Why it stays stuck: an answer that nobody claims stays first in the channel shared by the push and by the thread
  that takes back shown pictures. **[?]** Not shown on hardware, nor which request leaves the first one.
- **[?]** Whether the display processor took some of the pictures whose push gave up.
- The feed was not the limit: 59 to 61 fields/s, nothing lost, no overruns, still locked. Linux was 100 % busy.
- Afterwards: radio and entries restored, 7 dji processes, no reboot, viewer on standby.

## A viewer that waits for its answers (2026-12-27)

Run on 2026-12-27 with the human's go-ahead: viewer installed, one reboot, about 22 s of video on R1, DSP feed, receive only.

| | Before | With the longer wait |
|---|---|---|
| Pushes taken | 104 | **973** |
| Pushes refused | 862 | **0** |
| Mean time of a taken push | 714 us | 914 us |
| Longest | 8,432 us | 75,231 us |

- **[C, hardware]** Pushes were taken until the end, about 45 pictures/s. Eight pictures kept one second apart all differ.
- **[C, hardware]** The longest wait for an answer was 74 ms, so 11 ms was too short. No answer had to be removed and no
  request gave up.
- **[I]** This fits the stuck-answer idea: with no early give-up there is no abandoned answer. An abandoned answer
  itself was not seen, and the removal code has not been needed on the goggles.
- **[?]** Why some answers take up to 74 ms. Linux was 100 % busy, so the waiting thread or DJI's could simply be late.
- Not all fields were shown: about 60 fields/s came in, and 973 of 1,537 were drawn. The last log has 1,836 chunks missing
  in 3 pauses, against 1 during the run; **[?]** when in the stop they were lost.
- Afterwards: DJI's 7 processes, entries stock, radio restored, no reboot. The human's view of the picture was not in when
  this was written.

The preparation, as written before the run:


What the code says:

- **[C, binary]** Every display request goes through one function of `libduml_hal.so` (`0x2D024`). Pushes, plane and blending
  changes give up after 11 looks at the queue, a few others after 1001; "give me a returned frame" never does. All free the
  message afterwards, even if its answer has still to come.
- **[C, binary]** `icc_chnl_v2.ko`: peek and receive both take the first packet for our client and skip those of other clients.
  So the queue belongs to this process, and removing its first answer does not touch another process.
- **[C, binary]** The send and the peek are called through symbols that the viewer can replace, as it already does for others.

What was built (`analog/view/icc_wait.h`), active only in analog mode, for all threads of the process:

- **Wait longer:** each of the 11 looks lasts up to 20 ms while the first answer is not the caller's. A push now gives up after
  about 220 ms instead of 11.
- **Remove what nobody waits for:** if the first answer belongs to no thread's latest request, five looks in a row, it is taken
  out. If a thread could not be followed, nothing is removed.
- The log says how long the longest wait was, how many answers were removed, and whether a request gave up with an empty
  queue or with somebody else's answer first.

- **[C, host]** `test_icc_wait` runs the library's request loop on a simulated queue. With one answer 40 ms late, the plain
  calls take 6 of 20 pushes and no frame comes back again. Wrapped: 20 of 20. With an answer later than the longer wait: 19 of
  20, one removed. No data race found by the thread checker. A simulation of our reading of the code, not proof about the goggles.

Risks:

- DJI's own requests in the same process wait longer too, in analog mode. The interface could react late, up to about 220 ms per
  request, where it failed before.
- The two calls are wrapped from the start of DJI's process, though they pass unchanged outside analog mode. A fault there
  could stop DJI's interface at boot. The way back is the previous viewer file, over `adb`, and a reboot.
- **[?]** If the display processor does not answer at all, this does not help, and the log will say "none".

Steps, **need the human's go-ahead**: install the viewer, reboot, check health on standby, 20 s of video on R1, read the log.
Success: pushes keep being taken until the end. Otherwise put the previous file back.

## Why answers are late: a suspect, and how to test it (2026-12-27)

Waiting up to 220 ms keeps the queue from jamming, but it is a safety net, not a cure: the mean push takes 0.9 ms, yet one waited
74 ms, more than four fields. In FPV that is a visible hitch.

- **[C, hardware]** In the run with saved thread times, `disp_hal_proces`, DJI's thread that asks for returned frames, ran at nice 0 beside our
  decoder at -12 (64 % of the core) and presenter at -14 (11 %), with the core full.
- **[C, binary]** It takes its answers from the same queue as our pushes, and each looks only at the first answer. While its
  answer is first and it does not get the core, the answer to our push waits behind.
- **[I]** So our high priority may delay our own pictures: a priority inversion. This is the main suspect.
- **[C, binary]** In the part read of the display processor's push (`0x100BC104`, `0x100A4EE0`) there is a short lock and no wait
  for the screen. **[?]** The handler around it, and how long its own task waits to run, were not read.

Test, **needs the human's go-ahead**, with nothing to install and no reboot: four video runs of 12 s, with that thread at nice 0, -15,
-15 and 0. The kernel's `schedstat`, if this kernel has it, gives how long each thread waited for the core. The viewer's log gives the mean
and the longest push.

- If the raised runs have clearly shorter longest waits, the suspect is right. The viewer can then stop depending on that thread,
  by handing each answer to its owner whatever the order, and the 220 ms become a limit that is not reached.
- If not, the display processor or our own thread is late, and the next step is to time those.

Risk: DJI's thread gets ahead of ours for some seconds, and the picture could stutter. The change is in RAM, undone on any exit of the
script, and gone after a reboot.

- **[C, host]** The script was rehearsed on fake `/proc` files: it restores the priority after a normal end and after a kill.

## Moving the drawing off Linux: line jobs (2026-12-27)

The aim: Linux decides, core #1 draws, and Linux only tells the display about each picture. This is the
first piece. Drawing a line has [DSP code](#one-line-drawn-by-the-dsp-2026-12-27), which drew one fixed line right
on [core #1](#core-1-draws-a-line-2026-12-27). On the goggles only the benchmark below has run.

The cut goes between deciding and drawing:

| Part | Work | Where |
| --- | --- | --- |
| Sync, lines, fields, levels, burst phase | few numbers per line, many branches | Linux for now |
| One line: luma and chroma apart, scale to 720, mix and filter colour, write NV12 | the same arithmetic for each sample | core #1 |
| Tell the display | once per picture | Linux |

- `cvbs_decoder_set_jobs()` makes the decoder hand out one 64-byte job per line instead of drawing it.
  Without it the decoder draws as before. The viewer does not use it yet.
- `include/cvbs_line_job.h` is the contract: time of the first sample, row, scale, levels, filters,
  subcarrier phase, and flags (copy the other row, colour, comb, also write the other row).
- `src/cvbs_line_draw.c` draws a job in plain integers, one value at a time. The DSP code has to match it.
- **[C, host]** `test_line_jobs` compares it with the NEON code now in the viewer: 96 cases, PAL and NTSC, 7.68
  to 10.24 Msps, interlaced or not, with and without radio pauses, four signal levels. Every row gives the same bytes.
  Four small faults put in on purpose were all found. Jobs are only given the samples that they may read.
- **[C, host]** `make test` passes before and after.
- A signal too weak for the 8 and 16-bit code has no job: the decoder draws that line itself, and counts it in
  `lines_not_jobs`. In the test that was at most 4 lines per case, at the start. The DSP path must leave those rows out.

What is known about the room on core #1:

- **[I]** A line lasts 63.5 us, about 28,600 packets at 2.22 ns. The clock was measured on core #0 and is
  assumed the same here.
- Drawing a colour line takes about 21,200 of those packets **[C, host]**.
- **[?]** Nor is the cost of memory. A line reads about 0.8 KB of records and writes 1.4 KB, or 2.2 KB when
  it fills two rows. Reading DDR directly was too slow on core #0, which uses DMA.
- **[?]** Nor how to keep a loop running on core #1. Its hook runs once per tuning command. Core #0 runs
  ours in its idle task, and core #1 has the same RTOS layout.

### What it would save, and how to find out

`bench_line_jobs` decodes made-up NTSC video at 7.68 Msps three ways and prints CPU time. It opens no device: no
radio, no DSP, no screen. Run on 2026-12-27 with the human's go-ahead, three times, at the lowest priority, viewer on
standby. CPU time per second of video:

| Decoder | Goggles, three runs | Mac |
| --- | --- | --- |
| Draws every line | 493.8, 494.4, 493.8 ms | 17.0 ms |
| Writes jobs | 237.0, 236.5, 237.0 ms | 11.1 ms |
| Follows the sync only | 224.1, 224.0, 223.7 ms | 10.6 ms |

- **[C, hardware]** Drawing is 52 % of this decoder's time on the goggles: 257 ms per second, or 26 % of the core.
- **[C, hardware]** Writing the jobs costs about 13 ms per second more than sync alone. That includes the levels and the burst.
- **[I]** The live decoder thread took 64 % of the core, so without the drawing it would take about 38 %. The live
  figure also has the reading of the DSP's records from uncached memory, which this benchmark leaves out. It wrote its
  jobs to cached memory; real jobs would go to uncached memory, at a cost not measured **[?]**.
- **[I]** So the drawing goes first: it is the larger half and has few branches. The sync search is next, about 22 % of
  the core, and moving it would also remove the reading of the records.
- **[C, hardware]** Afterwards: file deleted, 7 DJI processes as before, no reboot.

To repeat it: build with `view/build.sh`, copy `dist/bench_line_jobs` to `/data/local/tmp`, run it with
`nice -n 19`, delete it. One run takes about 2 s.

## One line drawn by the DSP (2026-12-27)

`probe/xc_line_draw.py` makes the code that draws a whole line, luma and colour. It has run on the goggles once, on a
fixed line: see [the result](#core-1-draws-a-line-2026-12-27).

- **[C, host]** In the packet simulator it gives the same bytes as `cvbs_line_draw.c`: the lines of `test_xc_line_draw.py`
  and 600 more in one random run, each using the colour of the line before. They include noise, full-scale steps and
  clipping, with random black level, gains, phase and position. A damaged constant shows up in the pixels.
- **[C, TRACE32]** All instructions of the six routines decode at the expected places.

| Routine | Work | Packets | Code |
| --- | --- | ---: | ---: |
| `split` | 8 to 16 bits, luma and chroma apart | 2,757 | 1,470 B |
| `luma` | peaking, levels, 720 pixels | 4,717 | 4,760 B |
| `mix` | subcarrier phase, chroma times sine and cosine | 4,062 | 2,108 B |
| `box` | low-pass, five means of two | 3,104 | 1,576 B |
| `tint` | notch, gain, bytes | 2,580 | 3,100 B |
| `color` | 360 pairs, mean with the line before, limits | 3,939 | 5,570 B |
| Together | | **21,159** | 18,584 B |

- **[I]** At 2.22 ns per packet that is 47 us, **74 % of the 63.5 us of a line**, with all data in the core's own memory
  (DTCM). The calls, the loader, the copy to the frame and the rest of core #1's work must fit in the other 26 %.
- Only instruction forms that ran on the goggles are used, and no two dependent ones are closer than in code that gave
  right results there. Several loops in one routine, and a loop as long as the one in `color`, now ran right too **[C, hardware]**.
- The simulator now packs the operands of `vmpy` as the hardware form says. The FM kernel's tests still pass.

How it works:

- Unit 0 draws luma pixels 0 to 367 and unit 1 from 368 on. The pixels of unit 1 past 720 are thrown away.
- There is no minimum or maximum instruction in the known set, so each clip is a mask made from the sign.
- The place of the first pixel moves by less than one sample, so three neighbours per pixel are always enough.
- **[I]** The program cache is thought to hold 32 KB. A first version, with the scaling as straight code, needed 34 KB and
  would have been fetched from DDR again for every line. 128 pixels take 71.9 samples, almost nine rows of eight, so the
  scaling is now a loop of three passes that changes only its constants.

The decoder changed too. The subcarrier's phase was turned step by step along the line, and its rounding added up. Now it is
computed afresh at sample 192 (`CVBS_JOB_RESEED`), so that both units can work at once. The NEON renderer and
`cvbs_line_draw.c` do the same and still agree byte for byte. **[C, host]** `make test` passes before and after.
**[?]** The viewer with this change has not run on the goggles; it must look the same.

Limits:

- *(Since then PAL is drawn by this same code, with colour: [pal.md](pal.md).)* NTSC at 7.68 Msps, and lines with colour only. PAL at that rate and lines without colour need the plain luma
  (`luma_plain()`), not written. Another rate or standard is another image.
- A sample of -128 must be sent as -127, as `xc_feed.h` does today on Linux.
- It needs 15,040 bytes of buffers and 25,984 of tables in DTCM. Core #1 has a range of
  [57,600 bytes](#free-dtcm-of-core-1-and-a-risk-on-core-0-2026-12-27) that nothing seems to use.
- The caller must give the sines and cosines of the start phases. The job has the phase only.

The loader, the copy to the frame, the queue and the loop are in [the drawing loop](#the-drawing-loop-of-core-1-2026-12-27).

## Free DTCM of core #1, and a risk on core #0 (2026-12-27)

Read from `cp_X451a.bin` and `cp_X450a.bin`, all code decoded with TRACE32, then
[read on the goggles](#read-on-the-goggles).

The stock memory manager has a table of the ranges it hands out: core #1 at `0x11FB2E08`, core #0 at `0x11AB2840`. Each
row has start, end, size in words and a flag. After it comes the size of the area for task stacks.

| Core #1 DTCM | Use | Source |
| --- | --- | --- |
| `0x00000..0x00780`, `0x0A000..0x26000` | the image's own data | **[C, binary]** |
| `0x02000..0x0A000`, `0x26000..0x2F100`, `0x30F00..0x31F00` | handed out by the manager | **[C, binary]** |
| **`0x31F00..0x40000`** | **nothing found: 57,600 bytes** | **[I]**, see the reading below |
| `0x40000..0x60000`, `0x60000..0x74000` | handed out by the manager | **[C, binary]** |
| `0x74000..0x7C500` | task stacks | **[I]** |
| `0x7C800..0x7D000`, `0x7D000..0x7F000` | two more stacks; the start-up code fills the ends of the second with a pattern | **[C, binary]** |
| `0x7F000..0x80000` | words that the code and a small table name | **[C, binary]** |

Why `0x31F00..0x40000` looks free:

- **[C, binary]** No instruction names an address there. In the data, `0x3A500` and `0x3AB01` are rows of a table that is
  searched by single bytes, and `0x3C000` is in a list of doubling numbers.
- **[C, binary]** The tables of the other three images of core #1 (`b`, `c`, `d`) do not hand it out either.
- **[C, binary]** The R7, X1643, M0 and core #0 images of the same set hold no 32-bit number between `0xF9031F00` and
  `0xF9040000`, where the other processors would see it.
- **[?]** An address computed at run time, or a DMA set up by another processor, would not show in this search.

The line drawing needs 41,024 bytes. **Proposed place: `0x32000..0x3C040`**, which leaves about 16 KB.

### Our buffer on core #0 lies in a stock task's stack

- **[C, binary]** Core #0's stack area starts at `0x76000` and has `0x5DE0` bytes, so it ends at `0x7BDE0`. Its task list asks
  for four DTCM stacks, in this order: 1,000, 2,000, 2,000 and 1,000 words.
- **[I]** Placed from the end down, with 8 more bytes each, they start at `0x7AE38`, `0x78EF0`, `0x76FA8` and `0x76000`. The
  last is exactly the start of the area, and the first is the idle stack **[C, hardware]** read on the goggles.
- **[I]** So `0x77000..0x78420`, our table and buffers, is the lower part of the stack of the task with entry `0x22B3E`. It
  seemed free because that task never went so deep while we watched: `0x76FC0..0x78800` was zero in one dump.
- **[I]** The stack grows down from `0x78EF0`, so the task has 2,768 bytes before it meets our buffer, and used at most
  1,776 in that dump. If it goes deeper, both sides break: wrong video, or a crash of core #0 and a reboot.
- No failure so far is known to come from this. **[?]** How deep the task goes in other modes.
- No single free range of core #0 is large enough for the 5,152 bytes. The gaps found are `0x2BF40..0x2C400` (1,216),
  `0x3FC00..0x40000` (1,024) and `0x7BDE0..0x7C800` (2,592). Moving the buffer means splitting it.
- **[?]** Core #1's area has room for 8,500 words of stacks, but its list asks for 10,500 in DTCM. So one task may not be
  created, or gets its stack elsewhere. This does not touch the proposed place unless that stack is put there.

### Read on the goggles

With the human's go-ahead, read-only, through `/dev/mem`. Viewer on standby, 46 minutes after boot. The viewer had
received on R1 in the same boot.

- **[C, hardware]** Linux can read core #1's DTCM at `0xF9032000..0xF9040000`.
- **[C, hardware]** Those 57,344 bytes were the same in seven readings over 56 s.
- **[C, hardware]** They look like random noise: every bit is one half of the time, no row of 16 bytes repeats, and no
  distance from 1 byte to 16 KB shows a pattern. There is not one zero word.
- **[I]** That is what memory holds after power-on. So nobody has written there since boot, neither the stock code nor the
  viewer. This is stronger than an area that only stays still.
- **[?]** The other radio modes that were not used in this boot. `0x31F00..0x32000` was not read.
- **[C, hardware]** The stock pattern `0x12345678` is at `0x76000`, `0x76FB0`, `0x78EF4` and `0x7AE38` on core #0, at or
  just above the four computed stack starts. So the map of the stacks is right, and `0x77000..0x78420` **is** inside a stock
  stack.

Depth of core #0's stacks, 28 readings in the same minute. The lowest word that is not zero shows the deepest use since boot:

| Task | Stack | Lowest word used | Used |
| --- | --- | --- | --- |
| `0x21FD4` | `0x76000..0x76FA8` | `0x768C8` | 1,760 of 4,008 bytes |
| `0x22B3E`, holds our buffer | `0x76FA8..0x78EF0` | `0x7880C` | 1,764 of 8,008 |
| `0x220F8` | `0x78EF0..0x7AE38` | `0x7A140` | 3,320 of 8,008 |

- **[C, hardware]** Between that lowest word and the end of our buffer, `0x78420`, 1,004 bytes were zero.
- **[I]** So the two have not met in this boot. A deeper call would need 57 % more stack than the deepest one seen. A word
  that was pushed as zero would not show.
- **[C, hardware]** Afterwards: no reboot, 7 dji processes. Nothing was written, tuned or loaded.

## Core #1 draws a line (2026-12-27)

**It works: every byte is right, and a line takes about 47 us of the 63.5 us it lasts.** Run once with the human's
go-ahead, viewer on standby, 56 minutes after boot.

- **[C, hardware]** One tuning command, one run. The whole buffer of 41,024 bytes, rows in work included, is the one the
  simulator gave. So luma and colour are those of `cvbs_line_draw.c`.
- **[C, hardware]** The noise around the data did not change: no stray store.
- **[C, hardware]** Core #1 runs our code from DDR with its data in its own memory, and Linux can write that memory.

| Routine | Packets | First pass | Second pass |
| --- | ---: | ---: | ---: |
| `split` | 2,757 | 12.9 us | 7.1 us |
| `luma` | 4,717 | 27.7 us | 11.4 us |
| `mix` | 4,062 | 16.9 us | 9.8 us |
| `box` | 3,104 | 13.2 us | 7.7 us |
| `tint` | 2,580 | 17.5 us | 6.5 us |
| `color` | 3,939 | 28.9 us | 9.5 us |
| Together | 21,159 | 117.2 us | **52.0 us** |

- **[C, hardware]** The first pass takes 65 us more. **[I]** That is the code coming from DDR. The second pass shows that all of
  it stays in the cache.
- **[I]** The second pass fits 0.75 us per routine plus 2.245 ns per packet, within 0.14 us. So the drawing takes 47.5 us, 75 %
  of a line, and core #1 has the same clock as core #0. The fixed part is the call and mostly the reading of the radio
  timer, which the real loop does not need.
- **[C, hardware]** Afterwards: entry `0x62A8`, core #1 idle and counting, noise put back, radio restored, 7 dji processes, no
  reboot.
- One run, one line, one count of 0.31 us per reading. **[?]** Real lines, line after line, and what else core #1 does while the
  viewer receives.
- The code stays in DDR at `0x11E90000` but nothing points to it. That place is used up for this boot.

### The test

`probe/xc_line_stub.py` builds one piece of 22,576 bytes for DDR `0x11E90000`: a hook for event `0x21` with the six
routines behind it. The hook:

1. saves the registers and sets the modes, with the same instructions as the hooks of core #0;
2. runs the six routines twice, and writes the radio timer (3.25 MHz, 0.31 us per count) before and after each;
3. restores the registers, counts in `0x0BBDF180` and jumps to the stock handler `0x62A8`.

The first pass also fetches the code from DDR. The second shows the time with the code in the cache. All of it fits the
32 KB that the cache is thought to have.

| Core #1 DTCM | Content |
| --- | --- |
| `0x33000..0x36AC0` | inputs, rows in work, results |
| `0x36AC0..0x3D040` | constants |
| `0x3D080..0x3D0B4` | 13 timer words |
| the rest of `0x32000..0x40000` | power-on noise, left as it is to show a stray store |

The input is a fixed line of noise, with more than 100 different values in both luma and colour. In the simulator the hook gives the same luma and
colour as `cvbs_line_draw.c` **[C, host]**. The colour is averaged with the line before, so one pass gives other bytes than
two. More passes change nothing, so it does not matter if the event comes twice.

`probe/xc_line_run.sh` checks the entry and that the core is alive, sets the entry, tunes R1 once, puts the entry back and
restores the radio. It also undoes that when it fails or is stopped. **[C, host]** Its tests run against fake goggles.

- **To undo:** entry `0x11FB1990` back to `0x62A8`, the noise back in place, the radio restored, the counter to zero. A
  reboot clears the rest.
- **What could have gone wrong:** a wrong instruction could stop core #1, and the goggles would then need a reboot. **[I]** The hook
  keeps the event waiting for about 0.1 ms, less than the band that core #1 painted before.
- **[?]** The room on the trap's stack: 2 KB, the same as on core #0, where the same save has worked. It was enough here.
- It writes no program memory and no flash, and tunes receive-only. Each run needs the human's go-ahead.

## The drawing loop of core #1 (2026-12-27)

**It ran on the goggles with 64 fixed slots, all bytes right: [the result](#64-slots-drawn-by-core-1). Not with live video yet.**
`probe/xc_draw_loop.py` builds it and `include/xc_draw.h` is Linux's side. (Numbers here are of the code that ran on the goggles.
The code has changed since: point 11 of `to-try-on-goggles.md`.)

Linux decides about a line, fills a slot of 768 bytes and raises a counter. Core #1 does the rest:

| Step | Time | |
| --- | ---: | --- |
| Slot to DTCM by DMA | about 1 us | it lands as the front of the drawing buffer, so nothing is moved again |
| `expand`: each number to a whole row | 0.3 us | 134 packets |
| The six drawing routines | 47.5 us | the bytes that ran on the goggles |
| `joined`, for luma and for colour: pixels in order | 0.9 us | 398 packets; one by one it would be about 8 us |
| Two or three rows to the frame by DMA | 2 to 3 us | then the counter of finished slots |
| **Slot written to rows in the frame** | **54.1 to 55.1 us of 63.6 us** | **[I]** simulator, with the packet and DMA times of core #0 |

- **[C, host]** Slots from the real decoder, on made-up NTSC video: two stretches of 24 slots, one with radio pauses and copied
  rows, give the same frame as `cvbs_job_draw()` in every row. Nothing is written outside the buffer, the frame and the words.
- **[C, host]** The decoder made no job that `xc_draw_pack()` refused, over 1,308 jobs. It refuses PAL *(not since [pal.md](pal.md))*, other sample rates, and
  rows outside the frames.
- **[C, host]** `make test`, before and after, and `make xc-native-join-test` pass. TRACE32 decodes every instruction of the hook
  and of the loop, and all calls and branches go where they should.
- The new routines use only instruction forms, distances and alignments that already ran right.

### Memory

| Place | Content |
| --- | --- |
| DDR `0x0B9E0000`, 3 x 663,552 bytes | frames that the display reads, 768 bytes per row |
| DDR `0x0BBC6000`, 64 x 768 bytes | slots, 4 ms of video |
| DDR `0x0BBD2000`, 512 bytes | radio timer at the start and end of each slot |
| DDR `0x0BBDF180..0x0BBDF1A4` | nine words: see `xc_draw.h` |
| DTCM `0x33000..0x3DCC0` | buffer, constants, finished rows; in the range that nobody uses |
| DDR code, 23,424 bytes | loop and routines in one piece. With the stock DMA routines it fits the 32 KB cache |

### Safety

- **[C, binary]** Core #1 has the stock DMA routines of core #0 with the same instructions, at `0x11E0369A` (start) and
  `0x11E036FC` (wait).
- The loop takes over the idle task, as on core #0, so any stock task goes first. Interrupts are off for one routine at most,
  about 11 us, and the modes are set again before each. Nothing that matters stays in registers.
- A slot with a wrong number or sum is skipped and counted. **The sum finds damage, not a wrong address from Linux:** those are
  checked only in `xc_draw_pack()`.
- The loop ends when Linux says so, or some seconds after Linux stops clearing its idle count **[I]**. It then goes back to the
  stock idle loop.

### What is different from the picture of today

- A line without colour goes the same way with nothing taken out. Its luma gets a little peaking that it does not have now.
- A line too weak for a job is drawn by the decoder in its own frame. The viewer must copy such rows to the shared frame.
- PAL needs constants of its own. *(No: [pal.md](pal.md) shows as much of the line as NTSC, so they are the same.)*

### Before it can run

1. Done: [the idle task of core #1](#the-idle-task-of-core-1) was read.
2. Done: [64 fixed slots](#64-slots-drawn-by-core-1).
3. The viewer: fill slots, choose the frame, tell the display.

**[?]** The cost for Linux of filling 12 MB/s of slots in uncached memory. **[?]** How the 1 kHz work of core #1, and core #0 at full
load, change the 55 us.

### The idle task of core #1

Read on 2026-12-27 with the human's go-ahead: 20 readings in 45 s, viewer on standby, 13 minutes after a new start. Nothing was
written, loaded or tuned.

| | Core #0 | Core #1 | Below the top, both |
| --- | --- | --- | ---: |
| Idle stack | `0x7AE38..0x7BDDC` | `0x7B558..0x7C4FC` | |
| Saved stack pointer, at `0x30C` | `0x7B6E0` | **`0x7BE00`** | `0x6FC` |
| Return address, in the frame | `0x7BCAC` | **`0x7C3CC`** | `0x130` |
| A second word that holds the idle loop | `0x7BCA4` | `0x7C3C4` | `0x138` |

- **[C, hardware]** Both words held `0x240C`, the idle loop, in all 20 readings. No other word of the stack area holds an address of
  the idle task. The running task was the idle task and the nesting count 0.
- **[C, hardware]** Between readings 11 and 12 a stock task ran: its stack and two counts changed. The idle frame stayed the same.
- **[I]** So `0x7C3CC` is the return address: it lies where core #0 has it, and there changing it worked. The hook checks it before it
  writes, and changes nothing if it does not hold the idle loop.
- **[C, hardware]** The 2,216 bytes of the idle stack below the frame are zero: never used in this boot.
- 7 dji processes before and after, no reboot.

### 64 slots drawn by core #1

**It works: 54 lines and 10 copied rows, every byte right, 51.2 us per line of 63.6 us.** Run once on 2026-12-27 with the human's
go-ahead, viewer on standby, 23 minutes after a cold start.

- **[C, hardware]** The hook ran once and found the idle task as expected. The loop drew the 64 slots, none refused, ended by itself,
  and the core went back to the stock idle loop. So `0x7C3CC` is the return address.
- **[C, hardware]** The whole frame of 663,552 bytes and the whole buffer of 44,224 bytes are those of the simulator. The memory
  around the buffer did not change.

| | Slots | First | Then: least, mean, most |
| --- | ---: | ---: | --- |
| Lines | 54 | 115.1 us | 50.8, **51.2**, 52.6 us |
| Copied rows | 10 | 5.8 us | 2.2, 2.4, 2.8 us |

- **[C, hardware]** The 64 slots took 2,890.5 us together. These times are of the radio timer, from finding a slot to its rows being in
  the frame.
- **[I]** The first line is slow because the code comes from DDR. The rest is 3 to 4 us faster than the simulator, whose DMA
  time was too careful.
- **[I]** At 81 % of a line, core #1 keeps up with NTSC with some room. Lines outside the picture need no slot.
- **[C, hardware]** Afterwards: entry `0x62A8`, idle task running, old content of the buffer back, radio restored, 7 dji processes, no
  reboot.
- **[?]** The time while core #0 demodulates and the display reads the frame. **[?]** Long runs.

After a cold start the code window `0x11E50000..0x11F00000` holds nearly only `0xFF`, not the content of the earlier snapshots
**[C, hardware]**. Those came from warm restarts. A blank area is fresh too.

What the test did:

- Linux loads the hook (`0x11E98000`), the loop (`0x11E9C000`), its data (`0x33000..0x3DCC0`), one frame at `0x0B9E0000` and 64
  slots: 54 lines and 10 copied rows, from the decoder and made-up video. Everything is read back before the start.
- `probe/xc_draw_run.sh` clears the nine words, sets 64 slots written **and STOP**, sets the entry and tunes R1 once. So the loop
  draws what is there and goes back to the stock loop by itself, after about 3 ms **[I]**. The script then puts the entry back and
  restores the radio, also when it fails or is stopped.
- **[C, host]** The whole test in the simulator: every shown pixel is that of `cvbs_job_draw()`, 172 rows change. The script passes
  against fake goggles: normal run, bad start, failed tuning, stopped core, refusing hook, and a kill.
- It passes if the frame and the whole buffer are byte for byte those of the simulator, the noise around the buffer is untouched,
  and the lines after the first take less than 63.6 us.
- The display does not show the frame in this test.
- **To undo:** entry `0x11FB1990` back to `0x62A8`, ARM to 0, the old content of the buffer back in place. A reboot clears the rest.
- **What could have gone wrong:** the first change of core #1's return address, and the first DMA of our own there. If either was wrong,
  core #1 could stop and the goggles need a reboot. It writes no program memory and no flash, and tunes receive-only.

## Two-unit kernel (fifth session, 2026-12-27)

`xc_native_dual.py` generates a kernel that uses both vector units. It needs
**2,977 packets per chunk instead of 5,651**, and **runs byte-exact on
the goggles in 7.1 us per chunk [C, hardware]**, 85 % of the 8.33 us budget. That
is the time of the q14 variant (3,042 packets) with four calls per tick and data
in DTCM. It ran on a fixed synthetic chunk, not on live IQ.

### First run on the goggles

Run with the human's go-ahead, RAM only. One call per tick for 1 s, then
stopped at the first mismatch. The entry read back as `0x39D4`, both DTCM areas
were zeroed, and there was no reboot. The picture was not checked by eye **[?]**.

- **[C, hardware]** DTCM `0x25580..0x26060` (table) and `0x77000..0x78480`
  (buffers) stayed zero for 16 s and kept an `0xA5` fill for 32 s. There is live
  data on both sides of the table area.
- **[C, hardware]** Output differed in 1,055 of 5,248 bytes. The interleaved IQ
  rows and the first loop pass were right in both units. Later passes were not.
- **[C, hardware]** `SQ.bkrep` branches back **two packets after its endpoint**,
  so those two packets run on every pass. Ours were the tail's first pointer
  updates, which moved `r1` and `r3` on each pass. With this rule
  `xc_simulate.py` reproduces **all 5,248 bytes** of the dump. The simulated
  buffer repeats every 234 calls and matches at call 97, so also at call 1,033.
  The counter read 988 ticks inside the measured window. The public N3 SDK notes
  give the same loop rule.
- **[C, host]** Earlier kernels had harmless copies in those two packets. The
  generators now always put two NOPs there, and `trace()`, the packet counts and
  the simulator share one loop model (`xc_packets.flow`).
- **[C, hardware]** This also settles the open point below: storing a row two
  packets after loading it works, because the IQ rows were copied correctly.
- The call took 10.0 us, one call per tick. See the next run.

### Second run: fixed kernel

Same rules and same boot, code at `0x11EB0000`, which had not been used since
boot. Both DTCM areas passed the zero and `0xA5` watch again. They were zeroed
at the end, the entry read back as `0x39D4` after every run, and there was no
reboot. The picture was not checked by eye **[?]**.

- **[C, hardware]** All **5,248 bytes** of the buffer match the simulator after
  each of the four runs: video, q14, state and scratch.

  | Calls per tick | Time per call | Runs |
  | ---: | ---: | --- |
  | 1 | 9.7 us | 9.72 (1 s) |
  | 4 | **7.1 us** | 7.11, 7.25, 6.86 (2 s each) |

- **[I]** At four calls that is 2.32 ns per packet, like the one-unit reordered
  kernel (2.30).
- **[I]** The first call of a tick costs about 3 us more. A cold instruction
  cache would do that. **[?]** Not proven, and the runs spread by 5 %. A stream
  needs over 100 chunks per tick, so this cost should mostly disappear.
- **[I]** About 1.2 us per chunk, 15 % of the core, is left for the stock work.
  **[?]** Whether that is enough is not known.

### How the two units behave

`xc_simulate.py` now models both units. It reproduces **all 4,416 bytes** of
the buffer dumped after the failed run of the fourth session, including the
bytes unit 1 wrote past the outputs. Other unit 1 offsets (0, 16 and 48 bytes)
and a selector shared by both units do not match.

- **[C, hardware]** With the mode words we set, unit 1 loads and stores
  32 bytes after unit 0. This also holds for the 8 and 16 byte stores.
- **[C, hardware]** Each unit permutes with its own selector in `vi8`.
- **[C, TRACE32]** The permute in front of `vmpy` takes its selector from `vo0`
  (`cfgo0`), not from `vi8`. `phase_setup` only loads that selector. **[I]** One
  load before the loop is enough.
- **[C, TRACE32]** A store's post-increment shares two bits with its source
  register. `vi4` and `vi8` can only advance by 0 or 32 bytes modulo 256. The
  generator rejects anything else and the scratch layout follows from it.

### Design

- Unit 0 takes IQ samples 0-127 and unit 1 takes 128-255. The loop runs four
  passes instead of eight. The IQ rows are first interleaved in scratch memory
  with overlapping stores.
- Unit 1 gets its filter history by filtering the 16 samples before its half.
- Postprocessing runs in the same two halves. Three values cross units through
  memory: the energy sum, unit 0's last vector, and its last valid angle. Lanes
  with no earlier valid angle in unit 1 are marked and filled afterwards.
- State is one 512-byte buffer and can be updated in place. Video is 64 bytes
  with no spill. The optional q14 output is not in time order: use `q14_order()`.

### Checks

- **[C, host]** In the packet simulator, video, q14 and chained state match the
  one-unit kernel: 2,160 random chunks with dropouts, steps, silence and full
  scale, plus the fixed streams in `test_xc_native_dual.py`. The input used on
  the goggles gives the same video and q14 bytes that silicon gave.
- **[C, host]** No dependency is shorter than one that ran correctly on the
  goggles, except storing a row two packets after its load. The first run above
  covers that one.
- **[C, TRACE32]** All packets decode, and every load and store has the
  intended register, pointer and increment.

### Next

1. Done: the stock code needs 21.5 % of core #0 in receive-only mode, see
   [Measuring the stock DSP load](#measuring-the-stock-dsp-load-2026-12-27).
   The kernel must get below 6.5 us per chunk or skip the radio pauses. The
   [shorter kernel](#shorter-two-unit-kernel-2026-12-27) takes 5.9 us.
2. Bring live IQ into DTCM. The kernel must not read DDR itself: that alone
   costs over 50 us per chunk.
   Designed: see [Live IQ design](#live-iq-design-2026-12-27).
3. Done: the shorter kernel, 5.9 us on the goggles. Issuing several instructions
   per packet is the next option **[?]**.
4. A live stream needs 120 chunks per ms. More than eight calls per tick are
   untested with this kernel. An earlier test
   with 16 calls and data in DDR rebooted the goggles.

## Timing test on the goggles (fourth session, 2026-12-27)

Run with the human's go-ahead. RAM only, no program memory, no transmit path.
The entry `0x11AB1480` read back as `0x39D4` after every run, and the goggles
did not reboot. The picture and the menu were not checked by eye **[?]**.

**Summary.** External data was the main cost: moving the same kernel's data to
DTCM cut a chunk from 75 us to 15-18 us. That is still about twice the 8.33 us
budget. The first reordered kernel gave wrong results. The fixed one is correct
on the goggles and takes 13.0 us. The core runs at about 450 MHz, so the packet
count is now the limit.

- **[C, hardware]** Core #0 registers, read by the DSP: PCR (`cpm 0x00`) =
  `0x0000000D`, so the instruction cache is **enabled with prefetch**. DCFG
  (`cpm 0x30`) = `0x0014A6B3`, the N3 value. **[I]** It decodes to a 32 KB
  instruction cache.
- **[C, hardware]** DTCM `0x77000..0x78140` stayed zero for 20 s and kept an
  `0xA5` fill for 30 s. These windows are shorter than the planned 60 s, and
  the goggles were idle. It was zeroed at the end.
- **[C, hardware]** Cost per chunk, from the busy flag over 1 s per row.
  History, packed, q14 and intermediate outputs matched the host byte for byte
  in all six runs with calls.

  | Calls per tick | Data in DDR | Data in DTCM |
  | ---: | ---: | ---: |
  | 1 | 75.3 us | 17.7 us |
  | 2 | 75.1 us | 15.3 us |
  | 4 | 74.8 us | 17.9 us |

- **[I]** The ~57 us difference over 426 loads and stores is about 135 ns per
  external access.
- **[?]** Each DTCM time was measured once, and they spread by 15 %. They are
  about twice the 8.0 us model. One and four calls cost the same, so a cold
  cache alone does not explain it. The clock does: see the second run.

### Why the reordered kernel failed

- **[C, hardware]** The first reordered image (7,528 bytes, 5,603 packets) gave
  wrong output in all four buffers. Inputs and code read back intact. Testing
  stopped there, so its 4-call run was skipped. Its time (18.8 us, one call) is
  not a valid result.
- **[C, host]** `xc_simulate.py` runs an image packet by packet and returns the
  old register value when a read comes too early. With `vand`/`vxor` ->
  `vshift` = 2 it reproduces **all 768 output bytes the goggles wrote**. No
  other single latency change tried does.
- **[I]** So a shift one packet after a logic result reads the old value. The
  table said 1, from probes that used other consumers. The scheduled image was
  right by luck: its shortest such distance is 4. The data cannot separate 2, 3
  and 4, so `required()` now uses 4. The scheduled image does not change.
- **[C, host]** The fixed image has 5,635 packets and 7,536 bytes, and matches
  the padded image in both `trace()` and `xc_simulate.py`.
- `trace()` missed this because it shares the scheduler's latency table. It
  finds ordering errors, not wrong latencies.

### Second run: fixed kernel and DSP clock (same day)

Same rules and same boot, fresh DDR code addresses. The entry read back as
`0x39D4` after every run, no reboot, DTCM zeroed at the end.

- **[C, hardware]** The fixed reordered kernel (7,536 bytes) gives byte-exact
  history, packed, q14 and intermediate outputs, at 1 and 4 calls per tick.
- **[C, hardware]** Times with DTCM data, mean of the 4-call runs (2 or 3 s
  each). `xc_clock.py` makes the loops.

  | Code | Packets | Time per call | Runs | ns per packet |
  | --- | ---: | ---: | --- | ---: |
  | NOP loop, 128 passes | 33,024 | 73.1 us | 73.7, 72.5 | 2.21 |
  | NOP loop, 32 passes | 8,256 | 18.0 us | 18.1, 18.0 | 2.18 |
  | 6-byte `vand` loop | 8,448 | 19.0 us | 19.1, 19.0 | 2.25 |
  | 32-byte DTCM load loop | 8,448 | 19.1 us | 19.1, 19.1 | 2.26 |
  | scheduled kernel | 6,770 | 18.1 us | 18.1, 18.2 | 2.68 |
  | fixed reordered kernel | 5,635 | **13.0 us** | 12.9, 12.8, 13.2 | 2.30 |

- **[C, hardware]** The two NOP loops differ by 24,768 packets and 55.1 us, or
  2.22 ns per packet. **[I]** At one packet per cycle, the core runs at about
  **450 MHz**, half the N3 speed used by the older models here.
- **[I]** Neither fetch nor DTCM loads limit the kernel now. Six-byte packets
  and back-to-back loads run within 2 % of NOPs. The reordered kernel is within
  4 % of one packet per cycle, so **only the packet count matters**. The
  scheduled kernel is 20 % above it, cause unknown **[?]**.
- **[I]** The budget of 8.33 us is about **3,750 packets** per chunk, with
  nothing left for the stock work. The kernel is at 5,635.
- **[?]** The clock was read with the goggles idle. It is not known whether the
  firmware raises it under load.

### Next

1. Done offline in the fifth session: build the two-unit kernel. At 2.22 ns per packet, the body alone (about
   3,600 packets) gives 8.0 us, too tight. With the postprocessing split too
   (about 2,800) it gives 6.2 us, 75 % of the core **[I]**.
2. Check whether LS, VA and VB instructions can share a packet on V2. Almost
   all remaining cost is packets, so this now matters more than before.
3. Measure how much of core #0 the stock work uses in receive-only mode. That
   sets how much of the 8.33 us is available **[?]**.

## Where the time goes (third session, 2026-12-27, offline)

No hardware was touched in this session. Sources: `cp_X450a.bin` and
`cp_X451a.bin` disassembled with TRACE32, the TRACE32 XC4xxx register file
(`percxc4xxx.per`), and the dumps and harness of the second session.

The fourth session above ran the test planned here. Counts for the reordered
image below are those of the first version, which failed on silicon.

**Summary.** The "DDR instruction fetch" explanation below is not supported.
The firmware turns on an instruction cache, and the benchmark kept all of its
*data* in external DDR. The next step is a RAM-only timing test with the data
in DTCM. It needs no program memory write.

### Instruction cache

- **[C, binary]** Both cores enable a program cache with prefetch at boot.
  The boot path calls `0x22F6A` on core #0 (from `0x31A`) and `0x16B2A` on core
  #1. On core #0 it does this:

  | Step | Code | Meaning in the TRACE32 register file |
  | --- | --- | --- |
  | 1 | `cpm[0x00] \|= 3` | PCR.CAC_MOD = disabled |
  | 2 | `cpm[0x10] \|= 0x40000000`, poll bit 30 | PDTC.CAC_INV, invalidate the cache |
  | 3 | wait 2,000 passes | |
  | 4 | `cpm[0x00] = (cpm[0x00] & 0xD) \| 5` | CAC_MOD = enabled, CAC_PFE = prefetch on |

- **[C, hardware]** The second session saw rewritten DDR code keep its old
  behaviour until reboot. A cache that keeps lines explains that. **[I]**
- **[I]** Size: `cpm 0x30` (DCFG) has a CAC_SZE field. The N3 value
  `0x0014A6B3` decodes to a 32 KB cache, 256 KB of program memory and a 16 KB
  L1 data cache. The V2 value has not been read **[?]**. The 8,480-byte image
  fits in 32 KB.
- **[?]** Not known: the PCR value at run time, and how much of the cache the
  stock code evicts between ticks.

So there is nothing to enable: if PCR reads back as set at boot, DDR code
already runs from cache after its first pass.

### What the earlier numbers do and do not show

- **[C]** The 38 ns per line figure was measured on a Goggles N3, not on V2.
- **[C]** 70-140 us per chunk was never measured. It was inferred from "8 calls
  per tick work, 16 reboot". Eight calls in a tick of at most 1.25 ms bound the
  cost to **less than about 156 us**. The reboot gives no lower bound, because
  the free time in a tick is unknown.
- **[C]** `bench_calls.py` placed IQ, table, scratch and outputs at
  `0x0B6E0000`, in external DDR. Each chunk makes 379 loads of 32 or more
  bytes, and 315 of them read the constant table.
- **[I]** With an assumed 150 ns per external load, those loads alone cost 57 us
  per chunk. That also fits "8 works, 16 fails", so the old data cannot tell
  data stalls from fetch stalls. The test below can.

### Counts per 256-sample chunk

**[C, host]** from `python3 -B analog/probe/xc_budget.py`. Budget: 8.33 us.

| Image | Bytes | Lines, cold | Lines per chunk, no cache | Packets | NOP |
| --- | ---: | ---: | ---: | ---: | ---: |
| padded | 21,370 | 1,336 | 3,562 | 23,885 | 20,468 |
| scheduled (ran on V2) | 8,476 | 530 | 1,427 | 6,770 | 3,353 |
| reordered (new) | 7,528 | 471 | 1,276 | 5,603 | 2,186 |

**[I]** Model at 0.85 packets/ns, the N3 speed. V2 was later measured at 0.45,
so the packet share of these times is about twice as long there.

| Image | Local data, cached code | DDR data (150 ns), cached code | DDR data, no cache (38 ns/line) |
| --- | ---: | ---: | ---: |
| scheduled | 8.0 us | 64.8 us | 119.0 us |
| reordered | 6.6 us | 63.4 us | 111.9 us |

Two consequences:

- **Program memory would not fix this kernel.** The scheduled image needs
  about 96 % of the core even with perfect fetch and perfect data.
- Without a cache, no code reduction within reach is enough: at 38 ns, 8.33 us
  pays for 219 lines (3.5 KB) per chunk, and the reordered image needs 1,276.

### New: reordered kernel

- **[C, host]** `xc_native_reorder.py` moves instructions into the latency gaps:
  17 % fewer packets and 11 % fewer bytes than the scheduled image, with the
  same instructions and registers. Table loads get new post-increments.
  TRACE32 decodes the image with the same mnemonics and no undefined packets.
- **[C, host]** `trace()` in the same file is a separate symbolic model. It
  replays all eight passes with the measured latencies and checks every read,
  overwrite and store. The padded, scheduled and reordered images give the same
  47 stores and final pointers. The first two are the images that matched the
  host model on silicon.
- **[C, hardware]** It failed on silicon because one latency was wrong. See the
  fourth session.
- **[C, host]** Register renaming could reach about 5,000 packets at best, so it
  is not the next step.

### Both vector units already run

- **[C, hardware]** Stores write past the 32, 16 or 8 bytes the kernel
  accounts for. In the saved device dump, 32 bytes changed after the scratch
  buffer (`0xE60`), after the packed output (`0xF00`) and after q14 (`0x10C0`).
- **[I]** This is the second vector unit, as the N3 notes describe for
  `vstdw{8dw}` with `stride0 = 0x0C`. The kernel computes on 16 lanes and uses 8.
- **[C]** In the old test layout the packed output spilled into the first row
  of the `r5` state, so repeated calls did not start from the intended state.
  Any layout needs 32 spare bytes after `r2`, `r4`, `r6` and `r7`.
  `xc_bench_stub.py` adds them.
- **[I]** Giving each unit its own group would need four body passes instead of
  eight: about 3,600 packets, or 4.2 us at the N3 speed. Splitting the
  postprocessing as well would give about 2,800 packets, or 3.3 us. This is the
  best route to real time with room for the stock work. It first needs the
  meaning of `stride0` for groups 128 bytes apart **[?]**. The fifth
  session avoids that question by interleaving the rows.

### Other options checked

| Option | Result |
| --- | --- |
| Enable a cache | Already enabled by the stock boot code [C, binary] |
| DTCM for table, scratch and I/O | Best next step. Linux writes to it stick [C, hardware] |
| Radio SRAM for code | Possible in principle, no free area known [?]. Not needed if the cache works |
| Reuse stock program memory code | An opcode scan of core #0 finds almost no standalone vector multiplies and no FM discriminator [I]. The scan misses packed forms. Not worth pursuing |
| Parallel packets (LS, VA and VB together) | Could remove more packets, but no such packet has been validated on V2 [?] |

### Program memory: the core can write it

**The core's own program DMA copied 64 bytes to program memory, they ran from there, and
the goggles kept running [C, hardware].** The human lifted the rule against it on 2026-12-27.

- **The older reboot.** One word at `0xF92066B0`, offset `0x66B0` of core #1, was written
  through the R7 and restored 2 s later. The goggles rebooted about 20 s after it. That is
  one event on the other core, inside live code. The cause is unknown **[?]**.
- **Method.** `xc_pmem_stub.py` runs once in the borrowed idle task. It writes the source
  to `cpm 0x08`, the target to `0x0C` and the size to `0x10`, as the stock loader does.
- **Target.** `0x24000`. The stock program ends at `0x231C0`, and the tool refuses anything
  below `0x24000` or past `0x30000`. **[C, binary]** The stock code of core #0 uses `cpm 0x10`
  only to clear the cache at boot.
- **[C, hardware]** 80 bytes were asked for. The control register read busy with 64, then
  32, then 0 bytes left. The addresses ended at `+0x40`, so **the last 16 bytes are not
  copied**: ask for 16 more than needed.
- **[C, hardware]** **The copy is correct and runs.** Six minutes later, with a separate
  go-ahead, a second loop (`--call`) called `0x24000` once. The routine wrote its mark,
  `0x504D454D`, and returned. The idle task went back to its own loop.
- **[C, hardware]** No reboot in the next 5.6 minutes, in the digital search. The stock load
  was 24 %, as before, with 7 dji processes, entry `0x39D4` and the idle task in its own
  loop. The screen was not checked by eye **[?]**.
- **Revert.** A reboot loads the stock program again.
- **[?]** Changing stock code that is in use. That is a different risk from filling empty
  memory, and it was not tried.

### Hardware test plan (run in the fourth session)

Goal: tell data stalls from fetch stalls, and measure the real cost. RAM only,
receive only, no program memory. It needs the human's go-ahead.

Files are in `analog/build/xc-bench/` (ignored by git). Kernels come from
`xc_native_image.py`, stubs from `xc_bench_stub.py`, and `xc_duty.c` is the
Linux timer. The test vectors are synthetic.

| Address | Content |
| --- | --- |
| `0x11E50000` | scheduled kernel, already proven on V2 |
| `0x11E58000` | reordered kernel |
| `0x11E70000` | register-read stub |
| `0x11E71000`, `72000`, `73000`, `74000` | stubs, DDR data, 0 / 1 / 2 / 4 calls |
| `0x11E75000`, `76000`, `77000`, `78000` | stubs, DTCM data, 0 / 1 / 2 / 4 calls |
| `0x11E79000`, `7A000` | stubs, DTCM data, reordered kernel, 1 / 4 calls |
| `0x0B6E0000` | buffer in DDR |
| `0x77000` (Linux `0xF8877000`) | buffer in core #0 DTCM, 4,416 bytes |
| `0x0BBDF140` | busy flag, tick count, then eight register values |

1. **Start clean.** Reboot, so that no code address is in the cache. Check that
   `0x11AB1480` holds `0x39D4`. Use `/dev/mem`, never `/dev/fmem`, for DTCM.
2. **Read the registers.** Load the stub, point the entry at it for 50 ms and
   restore `0x39D4`. Expect PCR bits 1..0 = 1 (cache on) and bit 2 = 1
   (prefetch). Decode the cache size from DCFG bits 14..12. If the cache is
   off, stop and review.
3. **Check the DTCM area.** `0x76FC0..0x78800` was zero in one dump and no
   constant in the image points there **[I]**. It may be the unused end of a
   task stack. Dump it three times over 60 s: it must stay zero. Fill
   `0x77000..0x78140` with `0xA5`, wait 60 s and check that nothing changed. If
   it did, restore zeros and repeat at `0x25580` (4,784 bytes).
4. **Time the scheduled kernel with DDR data**, 0, 1, 2 then 4 calls. For each:
   load the buffer, set the entry, run `xc_duty CALLS 1000`, restore `0x39D4`,
   check uptime. The 0-call run gives the wrapper cost.
5. **Repeat with DTCM data.** Compare q14, packed and history with the host
   files each time.
6. **Run the reordered kernel** with DTCM data, 1 then 4 calls. First check that
   the outputs match byte for byte, then the time.
7. **Finish.** Restore `0x39D4`, zero the DTCM area, check uptime and that the
   picture and menu work.

Use the slope between 1 and 4 calls as the cost per chunk. The intercept holds
the wrapper and the cold pass.

| DDR slope | DTCM slope | Conclusion |
| --- | --- | --- |
| tens of us | near 8 us | Data was the limit. Build the two-unit kernel |
| tens of us | tens of us | Fetch or clock is the limit. Re-read PCR and review |
| near 8 us | near 8 us | The old estimate was wrong. Go to live IQ |

Stop at the first reboot, output mismatch or entry that does not read back as
`0x39D4`. Never use more than 8 calls per tick; the generator refuses it.

### After that

1. Probe `stride0` values and build the two-unit kernel.
2. Bring IQ in with the data DMA (123 MB/s). The stock code uses the same
   engine, so sharing it needs a check **[?]**.
3. Batch about 120 chunks per 1 ms tick, or find a better scheduling point. A
   batch of 120 at 6.6 us keeps the core busy 79 % of the time inside one
   interrupt, which the stock work may not allow. At 3.3 us it is 40 %.

## Live hardware status (second session, 2026-12-27)

All tests below were RAM-only and reversible; no flash, no PTCM writes and no
radio transmit paths were used.

- **[C, hardware] Direct DTCM/DDR access through `/dev/mem` works.**
  `mmap(/dev/mem, PROT_READ|PROT_WRITE, MAP_SHARED)` reads and writes both
  XC4500 DTCMs (`0xF8800000..`, `0xF9000000..`), their DDR windows and shared
  non-secure DDR (`0x0BBDFxxx`). Writes stick on readback. This is the `/dev/mem`
  mapping; reading DTCM through `/dev/fmem` still reboots the goggles. PTCM
  (`0xF8A00000`, `0xF9200000`) remains untouched.

- **[C, hardware] XC4500 #0 has a safe periodic execution hook.**
  Its event handler table is at `0x11AB1340` (magic `0xA1B2`), entries at
  `0x11AB1344`; entry `0x11AB1480` originally holds `0x39D4`. Replacing it with
  a fresh DDR trampoline that saves `r3`/`a0`, increments a shared-DDR counter
  at `0x0BBDF100`, restores the registers and branches to `0x39D4` ran without
  disrupting the goggles. The counter advanced at about **0.88-0.92 kHz**
  (`CLOCK_MONOTONIC` samples inside Android: 921 Hz over 1 s, 889 Hz over 2 s,
  881 Hz over 3 s). Restoring `0x11AB1480=0x39D4` left the system healthy.

- **[C, hardware] Instruction-cache caveat.** Rewriting code at a DDR address
  that has already executed does not take effect until reboot; fresh code must
  be placed at a never-executed DDR address (or the core rebooted). The hook
  stubs were therefore placed at fresh addresses for every trial.

- **[C, hardware] XC4500 #1 1 kHz tick is not one of its dispatch-table
  handlers.** The DTCM word `0xF900CE2C` increments at ~1 kHz (`999.4-1004.6 Hz
  measured with `/dev/mem`). The 16 non-default entries in its table
  (`0x11FB1908` magic, entries `0x11FB190C`) were patched one at a time to
  chained counter stubs for 250 ms each; none incremented the counter and the
  1 kHz tick kept running (999.4 Hz afterward). The wake path of XC4500 #1 is
  still unknown **[?]**.

- **[C, hardware] Full-size kernel execution was reached, but the output is
  not yet correct.** The 7,570-byte joined Watch /4 kernel
  (`analog/probe/xc_native_join.py`, 1,632-byte selector/literal table) was
  loaded into unused DDR at fresh address `0x11E08000` and called from the #0
  hook with all vector/scalar state saved around the call. The goggles stayed
  alive and pointers advanced, but the output buffers were wrong. Two causes
  were isolated:

  1. **[C, hardware] `SQ.bkrep` count semantics.** The generated header with
     `SQ.bkrep #8` ran **nine** passes on silicon (the immediate count excludes
     nothing; hardware runs count+1). Regenerating with `--additional`
     (count=7) produced the expected eight passes (`r0` advanced by 1024 bytes,
     `r1` by 544, `r3` by 864).
  2. **[C, hardware] Several offline vector encodings are not hardware-valid.**
     The offline generators emit extended 3-cell forms (`opcode 0xFEE5 ...`
     with `0x38E0|B`) that TRACE32 decodes as the right mnemonic but that do
     not produce the expected result on silicon. Minimal hardware probes:
     `VB.vand{8op} vi0,vi0,vi4` with the generated form
     `FEE5 881C 38E0` wrote zeros, while the firmware-style compact 2-cell form
     `BFE5 881C` produced an exact copy of the 64-byte input; `LS0.vlddw`,
     `LS0.vstdw`, `VB.vmovi`, `VB.vfill`, `VB.vlbf` and scalar hooks were
     individually confirmed to work. The firmware uses `BFE4/BFE5/BFE6` with
     operand fields in the second cell for `B<8`, and `FFE4/FFE5/FFE6` plus
     extension `3808` for `B>=8`; shifts use `BFD9` (`vshift`) and `BFDA`
     (`vshiftw`). The `VA` forms were isolated in the follow-up probes below.

### Hardware-valid joined kernel (follow-up probes, 2026-12-27)

All probes remained RAM-only: no flash or PTCM writes, no radio transmit
paths, and the dispatch entry was restored to `0x39D4` after every trial.

- **[C, hardware] The full joined Watch /4 kernel matches the host model
  byte-for-byte on XC4500 #0.** The image is 21,370 code bytes, padded to 16
  bytes with NOPs = 21,376 bytes in hardware fetch order, plus a 1,664-byte
  table (1,632 bytes selectors/literals + one 32-byte config row). With the
  kernel in fresh DDR at `0x11EA8000`, synthetic 1-chunk IQ at `0x0B6E0000`
  and non-overlapping wrapper/buffers, the history, packed int8, q14 and
  intermediate outputs all matched the host model exactly. Reproduce the
  image and table with
  `python3 -B analog/probe/xc_native_image.py OUT_DIR`.

- **[C, hardware] Hardware-valid vector forms.** `VA.vpermutew` uses the
  compact 2-cell form `AF77 xxxx`; `VA.vmpyx` uses the existing 3-cell
  `D6A8..38E0` form; `VA.vmpy` needs a self-permute of each operand with
  `cfgi8` (`AF77 (reg<<11)|0x0600|reg`) before `EE04..38E?`, with six NOP
  packets between those three instructions. The old direct `VA.vmpy` form
  computed the wrong lanes / was overwritten in place. All encoders in
  `analog/probe` now emit the hardware-valid compact forms, and
  `xc_native_image.py` produces bytes identical to the tested prototype.

- **[C, hardware] `SQ.bkrep` runs count+1 passes.** The chunk generator now
  emits count=7 for eight passes unconditionally (the old `--additional`
  switch was removed).

- **[I] No-interlock padding.** The validated prototype inserts six NOP
  packets (`3CA0`) after every vector packet, which is why the image is
  21 KB. A dependency-aware schedule using the `VECTOR.md` latency table
  (VB->VB 3, vxor->VB 2, load->VB 1, VB->store 1, `vmpyx`->VB 5,
  `vmpyx`->store 4, vmovi->vshift 3; `VA.vmpy` latency still unmeasured)
  should shrink and speed it up, but that schedule has not been revalidated
  on silicon yet.

- **[?] `phase_setup` is still unexplained.** It emits two `LS0.vlddw` loads
  into `vo0` at `r1+1632` then `r1-1632`, immediately before phase
  arithmetic; the joined table carries a 32-byte row
  `0xECA86420, 0, ...` at offset 1632 (`0x660`) for that read. The kernel
  output matched with it present; whether it is truly needed is untested.

- **[C, hardware / I] Hook rate vs streaming budget.** The #0 hook fires at
  about 0.88-0.92 kHz. One 256-sample IQ chunk is 8.33 us at 30.72 Msps, so a
  live stream needs about 120,000 chunks/s; one chunk per hook call is about
  133x short. A continuous or batched execution path is still required.

### Measured latencies and scheduler (same day, RAM-only probes)

The blanket six-NOP padding was hiding the real pipeline latencies. Minimal
RAM-only probes (fresh code addresses, hook restored to `0x39D4` after each
call) measured the first packet distance at which a consumer sees the new
value on this V2 XC4500 #0:

| Producer -> consumer | Distance (packets) |
| --- | ---: |
| `LS0.vlddw` -> VB / `vpermutew` (data) / `vmpyx` | 1 |
| `LS0.vlddw` into `vi8` (config) -> `vpermutew` | 5 |
| VB logic (`vand`, `vxor`) -> VB, except shifts | 1 |
| VB logic -> `vshift` | 2 to 4, use 4 (fourth session) |
| VB logic -> `vpermutew` / `vmpyx` | 2 |
| VB logic -> store | 2 |
| VB arithmetic (`vadd16`, `vsub16`, `vadd32`, `vsub32`, `vshift`, `vshiftw`) -> VB / `vpermutew` / `vmpyx` | 3 |
| VB arithmetic -> store | 1 |
| `vpermutew` -> VB / VA consumer | 5 |
| `vmpy` -> VB / VA consumer | 5 |
| `vmpyx` -> VB / VA consumer | 5 |
| `vmovi` -> `vshift` / `vshiftw` | 3 |

These V2 distances were confirmed with two-register consumers in the actual
kernel. Single-register probes (`vand vi6,vi6`) had suggested shorter
distances for `vpermutew`/`vmpy`; silicon A/B tests of the full kernel showed
that two-register consumers need distance 5. For `vmpyx`/`vmpy` -> store the
scheduler keeps the conservative distance 4.

- **[C, host tests] Latency-aware scheduler.** `analog/probe/xc_native_schedule.py`
  tracks register producers/consumers and inserts only the required NOP
  packets while preserving the loop endpoint, header displacement and loop-tail
  rule. `python3 -B analog/probe/xc_native_image.py OUT --scheduled` emits the
  scheduled image. For the joined kernel it drops the fetch image from 21,376
  to 8,480 bytes and the static dynamic packet count per chunk from 23,884 to
  6,769 (8 passes included). Host tests and `audit()` pass.

- **[C, hardware] The scheduled image matches the host model on silicon.**
  After a reboot (fresh DDR at `0x11EE2000`), the repo-generated scheduled
  image matched history, packed int8, q14 and intermediate outputs
  byte-for-byte. The hook was restored to `0x39D4`.

### Throughput result and architecture consequence

- **[C, hardware] Per-chunk cost is far above real-time.** A benchmark wrapper
  called the scheduled kernel M times per hook invocation and a counter
  trampoline measured hook rate over 1 s. M = 1, 2, 4 and 8 kept the hook at
  about 0.8-1.0 kHz and the goggles healthy; M = 16 stopped hook/interrupt
  service and rebooted the goggles (RAM-only, recovered automatically). The
  budget is 8.33 us for 256 IQ samples at 30.72 Msps. *(Corrected in the third
  session: this only shows a cost below about 156 us per chunk. The 70-140 us
  first written here was an estimate.)*

- **Superseded: "the limit is instruction fetch from external DDR".** That
  estimate used an N3 fetch time and assumed no cache. See
  [Where the time goes](#where-the-time-goes-third-session-2026-12-27-offline).

### The viewer hands its lines to core #1 (PC only, 2026-12-27)

`view/analog_view.c`, source `dsp`: if the loop of core #1 is ready when the viewer attaches, the decoder's
lines go out as slots (`xc_draw_put()`), and Linux draws none of them. Lines too weak for a job are still drawn
by the decoder and copied.

- **One frame, not three in turn.** The frame at `0x0B9E0000` is pushed once and each line is drawn where it
  is shown. [C] The display reads that memory again without a new push (panel test). [I] This saves the copy,
  the push per field and its late answers, and each field only fills every other row, so frames in turn would need
  every line twice. [?] Tearing: a line may change while the display reads it.
- **Back to drawing on Linux**, until the viewer is started again: no progress in two looks 50 ms apart,
  the loop ended, a line that the DSP code is not made for, or a push that fails (PAL too, until [pal.md](pal.md)). If the loop is
  not ready within 0.5 s, the viewer disarms it.
- **Flow control:** with more than 32 slots waiting the viewer leaves the records where they are, and it reads at
  most 2 ms at once. So the 64 slots never fill up.
- `probe/xc_live_run.sh viewer HOOK SECONDS HOOK2` starts both loops: core #1 is armed first and starts
  when the viewer tunes the radio; its entry is restored before core #0 starts.

How it was checked: `make draw-view-test` runs the viewer's own loop in real time against two made-up DSPs and
a made-up display. [C] on the PC: about 23,000 to 24,000 slots in 1.7 s, all rows, none lost; takes over after a hang, an
early end, a late start, a refused push and PAL, without losing records. It does not draw the slots:
`probe/test_xc_draw_loop.py` does that, now with the 480 rows in the middle of the frame. `test_xc_live_run.py`
runs the script against fake goggles.

**First run on the goggles (2026-12-27, viewer md5 `e98e69cb…`, NTSC camera on R1):** [C]

- 270,542 lines and 1,127 fields drawn by core #1 beside core #0 at work: none wrong, none left out, none drawn
  by Linux. The video ran at its full rate (7.68 Msps) without missing records.
- A line takes 50.5 us, at most 51.6 in the samples of 32 lines (63.6 available): the load of core #0 does not slow it.
- 7 fields skipped by the last reading; the viewer before, in a run of the same length, skipped 381.
- One push in all, 692 us. The picture in the shared frame is right. It changed at each reading.
- Both loops ended, both entries and data areas were put back, 7 DJI processes, no reboot.
- Coloured patches on bright, strongly coloured places are in the received video: the last 273 ms of records, drawn on
  the PC by the old NEON code and by `cvbs_job_draw()`, show them too and are the same in every byte.
  [?] Whether the camera, the radio or the demodulator makes them.
- CPU busy 98 %, but this says nothing about the work left: the thread was ahead of the video and polled the
  records 21,000 times per second. It now rests 500 us after a short read: see the second run.

**Second run, with the rest (2026-12-27, viewer md5 `4eb76096…`, about 100 s after the start of the goggles):** [C]

- 198,060 lines and 825 fields: none lost, none wrong, **no field skipped**, 60.0 fields/s, 50.4 to 50.6 us per line,
  at most 51.6 in the samples.
- CPU busy 81 % over 12.2 s, with the measuring scripts in it. By thread over 7.3 s: the viewer's decoder thread
  **49.2 %**, the rest of the DJI process 5.7 %, no other process over 5 %. [I] Most of what is left of the 81 % is
  the scripts, whose short processes are not in the list. The estimate for the thread was 38 %.
- 24,481 pulls in about 14 s, instead of 399,076 in 19 s. Everything put back, 7 DJI processes, no reboot.

**What the 49 % is made of.** `test/bench_draw_feed.c` replays on the goggles the 268 ms that a run leaves in shared
memory, with the DSP loops at rest, and takes the CPU time of each part. [C], two runs within 0.2 points:

| Part | CPU |
|---|---|
| Read the records from uncached memory | 20.2 % |
| Find the lines (sync, sample copy) | 17.0 % |
| Levels, colour phase, the job | 1.6 % |
| Make the slot and write it | 3.1 % |
| The loop around, 1,750 turns per second | 3.2 % |

The sum is 45 %, live it was 49 %. Writing the slots to shared memory costs no more than to ordinary memory.

Reading was slow because each access to that memory waits by itself: a record took four vectors and four words, 1,565 ns.
One `vldmia` of 80 bytes takes 437 ns. `xc_feed_load()` does that now: [C] 6.3 % instead of 20.2 % in the same benchmark,
and all 2,058,688 samples equal to a plain read. The decoder thread came down from 49 % to 35 % live.

**The line search with much less work (2026-12-27, on the PC; on the goggles the day after).** The decoder ran its sync filter on each of the 7.68
million samples per second, though only those near a pulse matter. `cvbs_decoder_process()` now takes runs of samples:

- A block of 16 or 64 samples with none below the threshold holds no edge: one look at its least value is enough. The filter's
  value after such a run is found from the last 64 samples, started from its least and its greatest possible value. When both meet, the result is
  proven exact; if not, it starts earlier.
- Edges that change nothing stay in the fast loop: a pulse too short for the sync, or a fall away from the place where a line may start. Noise
  is full of them.
- Pauses of the radio go by in one piece.
- The colour phase uses the longer sine table and a 32-bit square root.

Instructions per line, of the 32-bit ARM code in an emulator (`qemu-system-arm`, Cortex-A7), with the job made but not the slot [C, emulator]:

| Signal | Before | Now |
|---|---:|---:|
| Recording at +3 MHz, near | 11,498 | **4,571** |
| Recording of R1, 0 MHz | 12,061 | **5,146** |
| The first with pauses of 3 ms every 20 | 14,057 | 4,473 |
| The first with strong noise added | 30,641 | 8,774 |
| Noise only, no signal | **52,909** | **17,827** |

- [C, host and emulator] Nothing changes in the result. `test_sync_runs` compares the whole decoder, every byte, after every call with a copy
  that takes one sample at a time: 140 made-up cases (PAL and NTSC, 5.12 to 15.36 Msps, noise, pauses, jumps of level, lost signal,
  video near the threshold). The old code gives the same too on 220 million samples of four recordings, in live mode.
  Of 23 faults put in on purpose, all are found.
- Outside live mode (`low_latency` 0, not used on the goggles) all samples now take the plain rules. The NEON code
  skipped the extremes there, so it could differ from the plain one.
- [I] The two parts "find the lines" and "levels, colour phase, the job" were 18.6 % of the CPU. In proportion to the instructions they would be
  7 to 8 %, the viewer's thread about 24 % instead of 34, and the whole CPU about 39 % instead of 50. NEON instructions and memory take more
  than one cycle, so only the goggles could tell. **[C, hardware, 2026-12-28] 45 to 48 % instead of 51 to 52, the viewer's thread 26 to 27 %
  instead of 34; without signal 57 % instead of 95** ([readings](to-try-on-goggles.md#the-line-search-on-the-goggles)).
- [I] Without signal the old code needed 4.6 times the instructions of a good picture. That may be why the CPU was full there.

**After a reboot** the DSP code is gone, it is only in RAM. With `snap` in the source file Built-in AV takes the older path
through the kernel module; with `auto` it loads the code again.

**Starting it from the goggles.** With `auto` in the source file, Built-in AV starts both DSPs without a PC.
The viewer starts `view/analog_dsp.c`, a process of its own, with one image from `probe/xc_image.py`. [C] Its code pieces are
the same bytes that ran on the goggles.

- It writes nothing unless both handlers are DJI's, both cores are in their idle tasks, the data memory of core #0 is
  zero, that of core #1 is quiet, and the code goes to blank memory or on top of an older copy of itself.
- Core #1 starts at the viewer's tuning. Core #0 starts when the viewer says that it reads.
- It puts everything back when the viewer's socket closes, so also when the viewer dies. Memory of a loop that does not end is left alone.
- If it refuses, or no record comes for 3 s at the start or 1 s later, the viewer goes on as with `snap`.

`make dsp-auto-test` runs the real viewer loop and the real loader against made-up goggles, whose memory is a file: normal
use, again without a reboot, a worn bit, each DSP not starting, core #0 stopping, core #1 not ending, the viewer dying, and five reasons to
refuse. [C] on the PC.

[C] On the goggles (2026-12-27, viewer with burst reads): after a cold start, Built-in AV from the menu started both cores by itself.
With over a million lines drawn: none wrong, none left out, 60.0 fields/s, 7 fields skipped in all, 50.4 us per line. **CPU busy 52.7 %**
over 10 s, without scripts running: decoder thread 35.1 %, the rest of the DJI process 7 %. The whole core was busy when Linux drew.
Leaving with the Back button and coming in again without a reboot works: both loops ended (4,112,868 of 4,112,868 lines in the first
session, about 4.8 minutes by its records) and started again. But the 44 KB of core #1's data memory were **not put back** in either exit: the loader
looked at the return address `0x7C3CC`, which stays as the hook wrote it until the next event, and that comes only when the radio is restored
afterwards. The loader now goes by ENDED, the last word the loop writes. [C] on the PC, with the made-up goggles doing the same.
[C] On the goggles the corrected loader reports both cores put back after an exit. [?] The bytes were not compared from outside.

[C] **Changing the channel with both loops at work:** R1, R8, R1, R2, R1 from the stick, in one session. Both loops went on, the picture came back
(seen by the user), 60.0 fields/s, no line wrong or left out. The records overran once and some video was lost: [I] the viewer's thread waits for the
tuning, and the records hold 273 ms.
[C] **The same session after 12 minutes** (11,371,237 lines at 60 fields/s): none wrong, none left out, no field skipped, no records lost since
the channel changes. CPU busy 49.7 % over 20 s. Over the last 9.9 minutes the DJI process went from 134,756 to 134,440 KB, with 58 threads and
90 open files each time. The drone was restarted once and the picture came back by itself.
[C] After 19 minutes, 18,015,529 lines: still none wrong or left out, no more records lost, 60 fields/s, CPU busy 53.7 %, 134,248 KB. The line
position was corrected 42 times in all and the signal was lost twice, once with the drone's restart. [?] Why the second time.
[?] Longer sessions, the temperature, and PAL.

**A recording to work on the picture** (`probe/feed_record.c`, only reads). [C] 19.9 s of an NTSC camera on R1 while the video ran at 60 fields/s:
2,391,773 records in a row, none lost, no pause of the radio, at most 1,530 of 32,768 records behind. Drawn on the PC it gives 10 corrections of the
line position, and the goggles counted 10 in that time. So those faults are in the recorded signal and can be worked on offline. SHA-256
of the recording, which is not in git: `f8b65d1365db39c450f23174a7b2b4c8b831afeec7b67e7d22c76b3f8176ac17`.
The records are already demodulated, at 7.68 Msps and 8 bits: they do not allow work on the demodulator. [C] Seen in the drawn fields: false colours
in fine detail and in flat areas, and ragged OSD letters.

**Where false colours come from: the radio's IQ is clipped.** With the drone near the goggles:

- [C] In 5 s of the recording, the IQ pairs saved in the records make a square, not a circle: I and Q stop near 4,000. The median
  amplitude is 3,950 on the axes and 5,360 on the diagonals, and the phase stays 6 times as often at the diagonals.
- [C] In flat parts of the picture there is a tone whose frequency follows the brightness: 2.85 MHz at raw level 1,344, 3.56 at 1,728, and then
  back down from 3.84 as it folds. That is 1.9 MHz per 1,000 units, 4 times the carrier's own 0.47. Clipping to a square gives just that: an error
  that repeats four times per turn. At the levels of the bright wall the tone falls on the colour subcarrier. There it stands 24 to 29 dB
  above the floor.
- [I] So these colours are not detail taken for colour, and a comb filter would hide only part of them. A weaker signal, as in flight, should
  have less of this [?].

**Tuning to the side should take it out, for no CPU.** [C, simulation] Video from the recording, without its colour, was modulated again, clipped to
give the same 6.4 to 1 phase histogram, filtered to 19 MHz and passed through our demodulator. Error near the colour band, in 8-bit steps:

| LO offset, MHz | -5 | -4 | -3 | -1 | 0 (now) | +1 | +3 | +4 | +5 | +7 |
|---|---|---|---|---|---|---|---|---|---|---|
| Error | 0.33 | 0.70 | 0.67 | 1.30 | **1.50** | 1.05 | **0.43** | 0.34 | 0.59 | 2.22 |

+3 leaves more room than +4 before the sync tips wrap (-13,710 and -15,816 of -16,384). The decoder locks to the shifted signals. The viewer already
takes an offset as a second word in `/blackbox/analog_view.ch` (`R1 3`), so there is no new code. [?] A VTX off its
frequency may want another value.

**On the goggles it works.** [C] 2026-12-27, drone near, still camera on a blue fan and a plain wall, 2.9 s at each tuning, `auto`, no record lost:

| LO offset | Clipped | Samples at 0 | 2.6-3.8 MHz in flat parts, of white | Corrections | Picture |
|---|---|---|---|---|---|
| 0, last | yes | 9.5 % | 10.1 % | 3 | false colours on the wall, broken fan and letters |
| **+3** | yes | 0.0 % | **5.7 %** | 0 | even wall, the fan one blue, its brand readable |
| -3 | yes | 1.9 % | 6.5 % | 0 | clean wall, green and blue bands on the fan |
| +4 | yes | 0.0 % | 6.8 % | 0 | not looked at; sync tips at -16,106, almost at the wrap |
| 0, first | **no** | 1.8 % | 6.7 % | 0 | clean wall, red and black patches on the fan |

The person wearing the goggles saw it at once and called the gain incredible. In the first recording the radio's gain was lower by itself
(amplitude 427, a circle) and not in the others, so the last one is the fair comparison. [I] Its patches show that 0 is
a bad place even without clipping: the carrier passes the radio's notch at 0. The fourth column also holds the
picture's own colour, so it cannot go to 0. [?] Far away.

The viewer now tunes +3 by itself for the DSP's records (`auto`, `dsp`), on every channel; -3 only above 5921 MHz, where +3 would
pass the radio's highest LO. A second word in the channel file still decides (`R1 0`). `snap` and the kernel module stay at 0: at
5.12 Msps the video wraps at 2.56 MHz. [C, made-up goggles] `dsp-auto-test` checks what `analog_tune` is asked for.

**A weak signal** is not clipped, so there the offset could only do harm. [C, simulation] The same chain without clipping and with noise in the
19 MHz channel; error of the whole video in 8-bit steps, against the same without noise:

| Carrier to noise | 0 MHz | +3 | -3 | +4 | -4 | -5 |
|---|---|---|---|---|---|---|
| 20 dB | 0.96 | 0.77 | 0.77 | 1.00 | 1.20 | 2.06 |
| 12 dB | 1.72 | 1.74 | 1.76 | 5.50 | 2.25 | 2.82 |
| 8 dB | 2.72 | 2.88 | 2.80 | 11.35 | 3.19 | 4.11 |
| 6 dB | 3.56 | 4.05 | 3.71 | 14.57 | 4.08 | 5.07 |

So 3 MHz costs next to nothing down to 8 dB, and +4 is out: its sync tips are too near the wrap. White noise only: no fading, reflections or
neighbouring channels, and without the video's colour.

**Broken OSD letters and grain have the same main cause.**

- [C] The lines do not dance enough to break letters: their starts are 0.15 samples rms from a straight line, a quarter of a pixel.
- [C] 14.6 % of the recorded samples are exactly 0 and their neighbours -1 and 1 have 4.9 % each. Zero is the carrier at the LO's own
  frequency, here a grey of 45 %. A clipped carrier that turns slowly stays in a corner of the square, and the demodulator sees it stand still.
  So whole stretches of dark detail and pieces of letters become that grey.
- [C, simulation] The mean of 240 fields of the recording was sent through the whole chain. Clipping 2.4 times over gives the same
  share of zeros, 15.0 % (without clipping 4 %), and the same grain in the picture. (The phase histogram fitted 1.9 better: the
  model is simple.) With that clipping, the error of the luma against no clipping, of 255:

| LO offset | Zeros | Error |
|---|---|---|
| 0 (now) | 15.0 % | 16.5 |
| **+3 MHz** | 0.0 % | **5.4** |
| -3 MHz | 2.6 % | 19.7 |

- [C, simulation] Weak instead of clipped, with 9 dB of carrier to noise: 13.4 at 0, 13.9 at +3, 13.8 at -3.
- [C, arithmetic] A second, smaller cause is ours. The notch that takes the colour out of the luma keeps 49 % of a stroke one sample wide and 75 %
  of one two samples wide, and the peaking gives back only part. [I] The OSD's thinnest strokes are about one sample. To be worked on with
  a recording without clipping, or the filter would be fitted to the clipping's grain.

**Delay of our part, live** (`probe/draw_delay.c`, which only reads). It finds the samples of a finished slot in core #0's records and
compares two stamps of the radio's timer: core #0 taking the record with the line's last sample, and core #1 ending the line.
[C] 899 lines in three goes, all found: half within **0.68 ms**, 95 % within 1.1 ms, 99 % within 1.6 to 3.0 ms, the slowest 4.2 ms.
Drawing takes 0.05 ms of it. [I] Most of the rest is the viewer's thread, which rests 500 us between looks. The tool itself loads the
Cortex-A7, so the slow tail may be partly its own.
Not in these figures: the lag between the radio writing the samples and core #0 taking them ([I] a few chunks of 8.3 us), the display's own
reading of the frame and the panel [?], and the camera and its transmitter [?].

A run before these, without the reboot that loads the new viewer, gave core #1 no lines: its loop ended by itself at its
idle limit, as intended.

### Still open from this session

- Connect the live IQ ring and a shared output. Only synthetic IQ at
  `0x0B6E0000` has been tested.
- A/B test removing `phase_setup` and its 32-byte config row.
- Find the XC4500 #1 wake source if that core proves useful.

## Offline analysis (first session, 2026-12-27)

Goal: run our FM demodulation kernel on the second XC4500 without writing
PTCM (the 20-second-reboot path) and without a CEVA compiler. Everything
below comes from decoding `cp_X451a.bin` (sha256 per [firmware-reference.md])
with the TRACE32 CEVA simulator; no hardware was touched.

## Memory layout relevant to the hook

| Region | Content | Writable from |
| --- | --- | --- |
| DDR code `0x11E00000..0x11E048C0` | Real functions end at `0x11E00FF0`; `0x11E01000..0x11E048C0` (14.5 KB) is zero-fill = free executable window | Linux `/dev/fmem` (Non-Secure) and `DATA_WRITE_REQ core=2` |
| DDR data `0x11F84E40..0x11FC4340` | Globals incl. dispatch tables (45 code pointers at `0x11FB3454..`) and the R7->DSP mailbox `0x11F8664C` | Linux `/dev/fmem` |
| DTCM `0x0000A968` | Pointer to the DSP's current task control block; zero in the image, filled at boot | Linux reads it at `0xF900A968`; the R7 can write it via `DATA_WRITE_REQ core=2` |

**Runtime corrections [C, hardware 2026-12-27]:**

- The image-time zero fill at 0x11E01000..0x11E03000 is **live DSP code at
  runtime** (the DSP's RTOS relocates functions there; reading it shows CEVA
  instructions, not zeros). The original assumption that it was free scratch
  was wrong.
- ~~The genuinely free executable window is `0x11E04000..0x11E048C0` (erased
  0xFF in the image AND untouched at runtime, ~2.3 KB).~~ **Wrong [C, binary, 2026-12-27]:** the image
  has stock code there, and other stock code calls `0x11E0404A`. Do not write to it.
- The dispatch tables at 0x11FB3454 match the image byte-for-byte at runtime
  and are stable across samples (3 reads, 3 s apart, identical). The DSP does
  not rewrite them spontaneously: a written entry sticks.
- DSP DDR (0x11E0xxxx, 0x11FBxxxx) is safely Linux-readable via /dev/fmem.
- **DSP DTCM (0xF900A000) read via /dev/fmem REBOOTS the goggles** [C].
  Same class as 0x10420000. The task-block pointer must be fetched by the
  DSP itself (stub) or via the R7 (core=2 command), never by fmem.

Consequences for the deployment plan: the 2.3 KB window fits a bootstrap
stub but not the 7.5 KB FM kernel. Either the kernel is split, or a larger
region must be validated free first. The stub-first plan is unchanged:
the first payload only needs to copy DTCM words to DDR (a few dozen bytes).

## Instruction encoding notes (TRACE32 oracle experiments, 2026-12-27)

Hand-assembling the bootstrap stub is now SOLVED. Findings, all verified by
loading candidate units into the TRACE32 simulator:

- **SC.mov #imm,rX is fully solved [C]**: prefix units F8hi imm-hi, then
  B3B4 (r-file) or B3B5 (a/g-file variant), then w3 = (imm_lo << 5) | reg.
  Example: SC.mov #0x11FB7000,r3 = F801 1FB7 B3B4 0003, decodes exactly.
- **Absolute [#imm] loads fully solved [C]**: 4th unit = (reg << 11) |
  (offset6 << 3) | mode, where offset6 counts BYTES from the 64-byte base
  selected by the prefix (prefix 0x2A5 -> base 0xA940; 0xA968 = base + 0x28
  -> 4th unit low field 0x28<<3). Verified: F800 02A5 A731 0143 decodes as
  LS1.ld{w} [#0xA968],a0h. Mode bit 0x80 = post-update {u}; half-selection
  (h/l) via reg-field bank bits [10:8]: 0=a?h, 4=a?l.
- **LS0.st{dw} aX,(rY)+s0 solved [C]**: 48xx family; 48D8 = st{dw} a0,
  (r3)+s0. Post-update bumps rY by s0; re-issuing the movi re-arms the
  pointer cheaply.
- **LS0.st{dw} rS,(rY) solved [C]**: 5E00 | (Y << 3) | S; 5E18 = st r0,
  (r3); 5E01 = st r1,(r0) (firmware-confirmed).

**The complete bootstrap stub (14 units, sim-verified as a whole [C])**:

```text
SC.mov #0x11FB7000,r3      F801 1FB7 B3B4 0003
LS1.ld{w} [#0xA968],a0h     F800 02A5 A731 0143
LS0.st{dw} a0,(r3)+s0       48D8
SC.mov #0x11FB7000,r3       F801 1FB7 B3B4 0003   (re-arm pointer)
SQ.ret                      3C1F
```

It copies the task-block pointer half to 0x11FB7000 and returns. The
mailbox write comes from the DSP itself, so Linux only needs /dev/fmem to
read the answer.

**Program-memory byte order, settled [C]**: runtime DDR code memory as seen
by /dev/fmem is the 16-byte-group byte-reversal of the image file (verified:
image vs fmem dump of 0x11E00000 are exact mirrors). The DSP fetches the
group-reversed form. The stub generator emits physical (group-reversed)
bytes for hardware writes; TRACE32 Data.Set uses the logical order.
- The repo FM kernel (xc_native_call.py leaf, ~7.5 KB, sim-verified packets)
  assumes the CALLER sets r3 = IQ source and r4 = output before entry, so a
  small prologue stub is still required to give it valid pointers.

Next steps: write the stub into 0x11E04000 via DATA_WRITE_REQ core=2 (the
write primitive is hardware-proven), point a dispatch-table entry (the
stable 0x11FB3454 area) at it, and read the mailbox from Linux. Revert =
restore the saved table word; the window is erased 0xFF stock.

## The execution path we can redirect

The DDR function at `0x11E0015E` is an idle/callback runner:

```text
r4 = 0xA968            ; DTCM: current task block pointer
r2 = *r4               ; task context
r0 = *(r2 + 0x10)      ; function pointer, stored in DDR data
SQ.callar r0           ; indirect call  <-- hook point
```

The PTCM context switch at `0x00000CA8..0x00000DAC` reads `0xA968`, swaps the
task stack pointer and writes `0xA968` back — it is the RTOS scheduler of
the DSP. `0x213F0..0x21400` in DTCM holds the task list with `0x9A8` (the
function that writes `0xA968`) as one entry.

So the DSP has a cooperative task table in DDR/DTCM, and one DDR function
calls a task function through a pointer we can read and write. That is the
whole attack surface we need — and it never touches PTCM.

## Deployment plan (RAM-only, reversible)

1. Read `0xF900A968` from Linux (`/dev/fmem`) to get the live task block.
2. Read the task function pointer at `task+0x10`; save it.
3. Write the FM kernel (the `xc_native_call.py` leaf packets, ~7.5 KB) into
   `0x11E01000` through `/dev/fmem` (Non-Secure DDR) — the same route the
   hardware scan already uses.
4. Write the entry address of the kernel into `task+0x10`.
5. The DSP scheduler calls our kernel in its normal slot. Output goes to a
   mailbox in `0x0B6DA000`-class free DDR (the region verified word-writable
   from the R7 in 2026-12-14).
6. Revert: restore the saved pointer. Power cycle clears everything.

## Risk notes

- [?] The exact semantics of the task block fields beyond `+0x10` are not
  decoded yet; the first hardware read of the live block is step 1 and is
  read-only.
- [?] Whether the scheduler slot that reaches `0x11E0015E` runs often enough
  for real-time FM is unknown until we observe the live task pointer changing.
- [C] The PTCM write-reboot behavior is documented and this plan avoids PTCM
  entirely.
- [C] `0x11E01000..` is zero in the image; writing there cannot corrupt any
  loaded function. [I] The DSP fetches DDR code through the same path its own
  DDR functions use, so execution from that window should work.

## Reproduce

```sh
python3 analog/probe/xc_hook_map.py
```
