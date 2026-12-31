# Implementation plan: internal analog FPV mode on DJI Goggles V2

A practical plan, ordered in verifiable phases, to fly an analog FPV drone using **only the internal 5.8 GHz radio** of the Goggles V2 (zero external hardware, AV‑IN input ruled out), with **low latency** and switchable from the goggles' menu.

The technical basis and the binary addresses behind each decision are in [session-2026-12-08-findings-and-architecture.md](session-2026-12-08-findings-and-architecture.md).

> **Status note:** this plan dates from 2026‑12‑08. The project later took a 100 % Linux path instead of the R7 bridge of Phase 4: a kernel module (`analog/kmod`) reads the IQ ring directly and demodulates FM on the Cortex‑A7. See [analog-status.md](analog-status.md) and the README's "Current limitations".

---

## Core idea (in a few words)

Two environments live inside the goggles:

1. **The radio subsystem** (ARM **Cortex‑R7** processor + three **CEVA** DSPs): receives a raw **123 MB/s** stream from the antennas (`30.72 Msps` IQ at `0xFAD76780`), too large to copy whole to Linux in real time.
2. **Android / Linux** (Cortex‑A7 with **ARM NEON** SIMD, where `wtfos`, the menus and `msp-osd` live): easy to program and already able to draw on screen, but it only reads radio memory at **~54 MB/s**.

Instead of fitting a whole television receiver inside a closed CEVA chip (no public compiler) or modifying the signed `cp.img` firmware (`PRAK`) in flash, **we split the work using three doors the stock firmware already provides**:

```text
5.8 GHz antenna
   │  1. Fixed, safe tuning (official Audience / Silent mode:
   │     TX off, no hopping, 5270–5924 MHz)
   ▼
Radio subsystem — Cortex-R7 (standard arm-none-eabi-gcc compiler)
   │  2. Small routine injected into RAM live (via DATA_WRITE_REQ,
   │     without touching flash): translates the channel, demodulates FM and decimates ÷4,
   │     reducing 123 MB/s  ──►  7.68 MB/s in shared DDR (0x0B6DA000)
   ▼
Android / Linux — Cortex-A7 + ARM NEON
   │  3. Reads those 7.68 MB/s effortlessly (~14 % of the bus), decodes video lines
   │     on the fly (without waiting for full frames) and adds the OSD
   ▼
Goggles screens (60 fps NTSC / 50 fps PAL, channel menu R/F/A/B/E)
```

**Safety advantage:** everything lives in **volatile RAM**. No radio partition in flash is modified; power-cycling the goggles always returns them to their original state.

---

## Implementation phases

Each phase has a concrete deliverable and a clear "done" criterion before moving to the next.

### Phase 1 — Pin the radio to the VTX channel without transmitting anything

- **Problem it solves:** stock, without a linked Caddx Vista, the radio hops every 0.33 s between 5745, 5839 and 5766 MHz.
- **How:** send through `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`) the official `SET_VT_CONFIG_INFO` configuration of *Audience / Broadcast* mode with `SILENT_IND = 1` (tag 10, transmitter off) and `FREQ = nf` (tag 1, where `nf = MHz − 3186`), tuned **2 MHz below the VTX** to dodge the DC notch at the centre and keep the whole FM excursion inside the hardware filter's ±9.6 MHz.
- **Deliverable:** lightweight `analog_tune` utility (or test script) that runs on the goggles.
- **Success criterion:**
  1. The RF records at `0xF8000000` (`rfcfg.py`) show a fixed frequency at `f_VTX − 2 MHz` and a 20 MHz bandwidth (`30.72 Msps`), with no hops or 1.4 MHz phases.
  2. Ten consecutive dumps of `0xFAD76780` all contain the VTX's continuous FM carrier.

---

### Phase 2 — Measure the real IQ ring and validate writing into the R7's RAM

- **Problem it solves:** confirm two physical facts before writing the real-time bridge:
  1. Where exactly the circular IQ buffer starting at `0xFAD76780` ends (the SRAM reaches `0xFAF00000`; `0xFADC0000` was only `sdrs_log`'s 512 KB cut, and the real ring very likely measures `307 200` bytes = `76 800` samples = **exactly 2.5 ms**). Also, find whether there is a write-position register or counter.
  2. Confirm live that the official `DATA_WRITE_REQ` command (`cmd_set = 3, cmd_id = 7`, R7 function `0x10039300`) and `SDR_DEBUG_READ` (`cmd_id = 6`) write and read 32-bit words in free areas of the Cortex‑R7's RAM and at `0x0B6DA000`.
- **Deliverable:** `r7_poke_test` probe tool and an exact `[start..end]` map of the IQ ring.
- **Success criterion:**
  1. Exact IQ ring length measured in bytes/samples with no unexpected seams.
  2. Write and read-back of a marker value (`0xDEADBEEF`) in free radio RAM via `DATA_WRITE_REQ`, verified without rebooting or destabilising the goggles.

---

### Phase 3 — Adapt the `analog_rx` receiver for real FPV flight (low latency)

- **Problem it solves:** the current `analog/` code works with synthetic test cards, but has three brakes for real flying:
  1. It does not filter or centre the channel before the FM discriminator (it lets in noise from neighbouring channels and suffers *clicks* if it touches the DC notch or the ±9.6 MHz edges).
  2. It waits for two perfect interlaced fields before publishing a frame: that adds **33–40 ms of latency** and, with micro-FPV CMOS cameras (like the BetaFPV Air65's, which usually output **240p/288p without real interlacing**), it discards 100 % of the frames and flips polarity every 150 ms.
  3. If a vertical pulse is lost in a turn behind an obstacle, it freezes the picture instead of showing live snow.
- **How (developed and validated first on the Mac with real captures):**
  - Add **complex rotation (+2 MHz) + an IQ low-pass filter with ÷2 decimation** before the FM discriminator (improves sensitivity by ~3 dB and halves the `atan2` cost).
  - Switch `cvbs_decoder` to a **low-latency per-line/per-field mode (<5 ms)**: draw each line as it arrives, support **progressive 240p/288p** and keep a continuous sweep (*free-run*, showing real snow during signal dropouts instead of a frozen screen).
  - Detect polarity from horizontal HSYNC lock (<3 ms) instead of waiting for full frames.
  - Optimise the Linux part with **ARM NEON** intrinsics.
- **Deliverable:** `analog_rx` v2 passing both the synthetic tests and the real VTX captures from Phase 1, with a test bench for non-interlaced 240p signals and RF micro-dropouts.
- **Success criterion:** clean decoding of continuous real VTX captures at 60 fields/s in less than 20 % of a Cortex‑A7 core.

---

### Phase 4 — Real-time bridge Radio (Cortex‑R7) → Linux (`0x0B6DA000`)

- **Problem it solves:** bring the 123 MB/s rate down to a light stream Linux can read continuously without losing samples.
- **How:**
  - Compile with `arm-none-eabi-gcc` a compact, dependency-free routine for the **Cortex‑R7** (which in `SILENT_IND = 1` mode has no H.264/AES digital link to serve).
  - Inject it into RAM via `DATA_WRITE_REQ` and hook it to a periodic task / free thread of the R7.
  - The routine follows the `0xFAD76780` ring, applies translation + FM discriminator + ÷4 decimation and writes FM video samples at **7.68 Msps (7.68 MB/s)** with a position counter into a ring inside **`0x0B6DA000`** (avoiding `0x11F00000`, which held `.data` of `XC4500 #1`).
  - *(Optional later optimisation: if the R7's CPU budget comfortably allows it, also move line sync into the R7 itself or write straight to the `LCDC` plane to lower latency further.)*
- **Deliverable:** `r7_fm_bridge.bin` binary + live loader from Linux.
- **Success criterion:** continuous stream at `0x0B6DA000` with no lost laps (`0 laps`) read from Linux through `mmap(/dev/mem)` for >10 minutes in a row.

---

### Phase 5 — Stable 60 fps viewer and integration into the goggles' menu (`wtfos`)

- **Problem it solves:** remove the hangs/reboots after ~6 s seen in earlier tests and give an integrated experience for flying without `adb`.
- **How:**
  1. **Clean loading with `wtfos-modloader`:** integrate `libanalog_view.so` into the normal start of the `dji_gls_wm150` service (like `msp-osd`), without killing the process by hand, so as not to trigger `/dev/watchdog` or break `RCCommon`.
  2. **Real NV12 double-buffering at 60 fps:** use the two ION buffers (`fb[0]` and `fb[1]`) at a fitted size (`768 × 480` / `768 × 576` NV12 ≈ 550–660 KB instead of 4.66 MB), alternating `duss_hal_display_push_frame` synchronised with `duss_hal_display_wait_sync_signal` for zero *tearing* and minimum latency.
  3. **Option in the goggles' existing menu (no reboot):**
     - Enabling **"Analog Mode"**: stops the digital liveview (`gs_lv_src_cp_stop_liveview`), enables silent tuning on the last saved channel, injects/starts the bridge in RAM and opens the analog video plane.
     - With the **5D joystick** (left/right = channel 1..8, up/down = band R/F/A/B/E): changes `nf` instantly and shows a corner mini-OSD with band, channel, MHz and signal level.
     - Leaving analog mode: disables the plane, stops the bridge and hands control back to normal digital mode in under 1 second.
- **Deliverable:** installable `wtfos` package (`analog-vrx`) ready for field use.
- **Success criterion:** continuous session of >15 minutes switching channels with the 5D button, fluid 60 fps picture, low latency suitable for flying the Air65, and 0 reboots.

---

## Quick summary of dependencies and risks per phase

| Phase | What is needed to test it | Risk | Plan B if an obstacle appears |
|---|---|---|---|
| **1. Fixed RX-only tuning** | Goggles over ADB + VTX on | Very low (official Audience-mode API with `SILENT_IND=1`) | Trigger the sweep/listen from the `dji_gls_wm150` process itself by hooking `modem_ctrl` |
| **2. IQ ring and `DATA_WRITE_REQ`** | Goggles over ADB (RAM only) | Low (if an address fails, a power cycle clears everything) | If the R7 had a strict MPU over `.text`, use its RWX/data region or a 30-instruction micro-stub on the `XC4500` (`core != 0` / `/dev/fmem`) |
| **3. Low-latency `analog_rx` + 240p** | Only the Mac + Phase 1 captures | None | Tune the filter width and flywheel constants with the real captures |
| **4. R7 → Linux bridge (`7.68 MB/s`)** | `arm-none-eabi-gcc` (already installed) + goggles | Medium (fitting the CPU budget at 30.72 Msps) | Decimate ÷4 with a table-free integer differential discriminator (`I·dQ − Q·dI`) in ~6 instructions per sample, or share with an `XC4500` |
| **5. `wtfos` mod + menu + 60 fps** | NDK (already installed) + goggles | Low (same technique proven by `msp-osd`) | A dedicated shortcut (long press of back/5D) before polishing the menu XML |
