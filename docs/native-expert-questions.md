# Questions for someone who knows this radio

Nine questions we would ask an engineer who worked on the Goggles V2 radio or firmware, with what
we have found so far. **If you know any of these answers, please open an issue.**

Date: 2026-12-14. Nothing was run on the goggles for this note; hardware results quoted here come
from earlier sessions.

Tags: **[C]** confirmed (hardware or binary), **[I]** inferred, **[S]** assumed, **[?]** unknown.
**[A]** marks a claim that an AI agent read from a DJI binary and nobody has re-checked by hand:
verify it before building on it. Binaries: `libduml_hal.so` (rootfs 10.05.20.64, SHA-256
`b3d5456dfbd6e0c2…`) and the `cp_*a.bin` files in [firmware-reference.md](firmware-reference.md).

## 1. Why does IQ capture stop for ~3 ms every ~20 ms?

- **[C]** The ring stops for 3 ms after 12 or 23 one-millisecond slots, alternating, then restarts
  at slot 0. That loses ~15 % of the signal.
- **[C]** It also happens in scan mode, and neonlightzz reports the same
  ([neonlightzz-comparison.md](neonlightzz-comparison.md)).
- **[I]** Best guess: the ring is the cell-search buffer, and software re-arms it after trying to
  synchronise.
- **[S]** Alternatives: reserved transmit or guard slots, or AGC measurement gaps. **[A]** The
  X1643 image has `DEBUG MGAP` and `DEBUG MGAP AGC` strings.

**What makes it pause, and can it be turned off?**

## 2. Can the radio deliver a lower IQ rate while silently tuned?

- **[C, binary]** The silent tuning order has a constant 20 MHz bandwidth
  ([session-2026-12-14-r7-silent-bw.md](session-2026-12-14-r7-silent-bw.md)).
- **[C]** The scan command gives 15.36 Msps, but the ring becomes irregular.
- **[A]** The XC4500 #0 image contains `sync: do not support bw<=5Mhz`, so 7.68 Msps may be
  refused. It would also be narrow for FM video **[I]**.

**Is there a way to hold 10 MHz on one channel without re-sending the scan?**

## 3. Can AGC be fixed by hand?

- **[C, binary]** The 5.8 GHz gain table is at `0x11610E4C` in the X1643 image.
- **[C]** With a strong VTX the gain cycles between three states. All three carry usable video, so
  AGC is not the cause of the dropouts ([goggles3-references.md](goggles3-references.md) §3.2).
- No tag of the tuning message is known to set the gain.

**Is there a supported way to hold one gain?**

## 4. Is silent mode really receive-only?

- **[C]** `SILENT_IND=1` plus a frequency is what DJI's own Audience mode sends, and the eye icon
  confirms the flag.
- **[C, binary]** The flag reaches L1 in the type 81 tuning message.
- **[?]** **Nobody has measured RF output.** How the X1643 acts on the flag is unread code.

**What does L1 switch off when the flag is set?** A spectrum analyzer or SDR next to the goggles
during boot, tuning, channel changes and restore would answer this without touching the radio. It
is a very useful contribution.

## 5. Which addresses are safe to read from Linux?

- **[C]** `0x10420000` (TrustZone), SRAM at `0xFAF00000` and DSP program memory at `0xF9200000`
  all reboot the goggles. The first bad SRAM address is **[?]**.
- **[C]** Read without trouble:

| Range | What |
|---|---|
| `0xF8000000` + 64 KB | X1643 data memory |
| `0xF8800000` + 512 KB | XC4500 #0 data memory |
| `0xF9000000` + 512 KB | XC4500 #1 data memory |
| `0xFAD76000`–`0xFADD1000` | IQ ring, read continuously by the module |

**Is there a full map, and is the reboot a kernel panic or a watchdog?**

## 6. How busy is the Cortex-R7, and is there free executable RAM?

- **[C]** The R7 runs the link layer, video decode control and the display controller.
- **[C]** Linux can ask the R7 to write a 32-bit word (verified on free DDR).
- **[?]** Its clock, its load in silent mode and its free memory. Its live RAM cannot be read from
  Linux without a reboot.

**Could it demodulate FM at 5–8 Msps while silently tuned?** That would free the A7, our main
bottleneck.

## 7. Can the second XC4500 be used?

- **[C]** XC4500 #1 looks idle: between dumps only a 1 kHz counter changes in its data memory.
- **[C]** A one-word program memory write was followed by a reboot within 20 s. **[?]** Why. We
  have stopped those experiments; please do not repeat them on goggles you care about.
- **[I]** Program words look byte-reversed within each 16-byte group, matching encodings in
  [sparrow2-dsp-notes](https://github.com/pierluigizagaria/sparrow2-dsp-notes) (Goggles 3).
- We found no public assembler, disassembler or ISA manual.

**How are these DSPs started, and is there any documentation that can be shared?**

## 8. What is the analog front end?

- **[C]** At 20 MHz the passband is flat over ~19 MHz with a notch at DC.
- **[?]** The transceiver part, its noise figure and the LO error per unit. The FCC filing
  ([SS3-FGDB282006](https://fccid.io/SS3-FGDB282006)) has internal photos that may show the part.

**Which RF chip is it, and how far off can its LO be?**

## 9. What is the lowest-latency way to show a frame?

- **[C]** The viewer already uses a hardware NV12 plane above DJI's UI.
- **[C]** With `/blackbox/analog_view.vsync` the viewer drops to ~1 frame/s.
- **[C, binary]** `libduml_hal.so` imports `duss_osal_sema_wait` but no matching post function.
  **[A]** `duss_hal_display_wait_sync_signal` waits on that kind of semaphore with no timeout,
  which would explain the slow rate **[I]**.
- **[A]** `duss_hal_display_register_frame_cycle_callback` looks like the real per-frame event,
  called when the display controller returns a frame.

**What arguments does that callback receive, and how long is it from push to scan-out?**

## Where help counts most

1. **Measure RF output in silent mode** (question 4). Passive and safe.
2. **Try the frame-cycle callback** in the viewer (question 9). It does not touch the radio.
3. **Find the cause of the 3 ms pauses** (question 1), the largest known loss of signal.
