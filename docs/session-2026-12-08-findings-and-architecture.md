# Session 2026-12-08: Critical review, new findings in the binaries and target architecture

This document collects the critical analysis of the project's earlier state, the **factual corrections verified in the binaries** (`cp_RTOSa.bin`, `cp_X164a/X450a/X451a.bin`, `cp_LIST.bin`, `dji_gls_wm150`, `dji_hg_wm150`, `libduml_hal.so`) and the **rethinking of the architecture** to reach the real goal:

> **Defined goal:** a native mode on DJI Goggles V2 to fly an analog FPV drone **using only the internal 5.8 GHz radio (zero external hardware, AV-IN path ruled out)**, with **minimum video latency** and cleanly integrated as a menu option or a dedicated goggles mode.

Certainty tags: **[C]** confirmed in binary or hardware, **[I]** inferred on direct grounds, **[S]** assumed / proposed design, **[?]** pending verification on hardware.

> **Status note:** this is a historical snapshot from 2026‑12‑08. The project later went with a 100 % Linux pipeline (`analog/kmod` + `analog/view`) instead of the R7/DSP bridge proposed in §3.2; see [analog-status.md](analog-status.md).

---

## 1. Critical corrections to the earlier state

### 1.1 Critical bug in `ANALOG_MAILBOX_BASE = 0x11F00000` [C]

`analog/hal/target_config.h` had chosen `0x11F00000` (taking `0xCD000` = 820 KB, range `0x11F00000..0x11FCD000`) assuming **[S]** that the three DDR regions dumped by `bin/sdrs_log` (`0x0B6DA000`, `0x11A00000`, `0x11F00000`) held only expendable debug logs.

Decoding the internal format of `cp_X164a.bin`, `cp_X450a.bin` and `cp_X451a.bin` (**§2.1**) confirms **[C]** that `0x11A00000` and `0x11F00000` hold the **live DDR `.data` sections** of the two CEVA XC4500s:

- `cp_X450a.bin` loads initialised data at `0x11A84E40..0x11AC4000` and `0x11DFF000..0x11DFF0A0`.
- `cp_X451a.bin` loads initialised data at **`0x11F84E40..0x11FC4340`** and `0x12200000..0x122000A0`.

**Impact:** writing a `0xCD000`-byte mailbox at `0x11F00000` **overwrites the global variables of `XC4500 #1`** (`0x11F84E40..0x11FC4340`). Any DDR exchange must use `0x0B6DA000` (5 MB) or a sub-region verified free outside the DSP sections.

### 1.2 The real size of the IQ ring and the SoC's MMU map [C]

- **Cortex-R7 MMU/MPU table located [C]:** in `cp_RTOSa.bin` (`VMA 0x1017F6B8..0x1017FA90`), 20-byte entries `(type, vaddr, paddr, size, attr)`.
- The region where the IQ buffer lives (`0xFAD76780`) belongs to a contiguous block of **4 MB of shared baseband SRAM**: **`0xFAB00000..0xFAF00000`** **[C]**.
- Before `0xFAD76780` (`0xFAD40000..0xFAD7677F`) there are static tables/data with RMS ~19 000 that do not change between dumps (**[C]**, checked in `p2_s4/t100..t103`; `iq_find` ignored them because of its `RMS <= 12000` ceiling).
- **Warning about `ANALOG_IQ_BYTES = 301184`:** `0xFADC0000` is not necessarily the end of the IQ ring, but the artificial limit of `sdrs_log`'s `dd count=512` command (`0xFAD40000 + 512 KB`). At 30.72 Msps, `75 296` samples (2.45104 ms) fit no LTE boundary; instead, **`76 800` samples (`307 200` bytes, up to `0xFADC1780`) are exactly `2.500 ms` (5 LTE slots)** **[I]**. If the real ring is 2.5 ms and the reader wraps at `0xFADC0000`, 1 504 samples (~0.77 NTSC lines) are lost every 2.5 ms. Since `0xFAB00000..0xFAF00000` is mapped and outside DDR, reading 32 KB past `0xFADC0000` is safe with respect to TZASC (**§1.3**).

### 1.3 Real cause of the reboot when reading `0x10420000` (TZASC) [C]

`bin/start_dji_system_wm150.sh` configures `/sys/devices/platform/f0480000.tzasc/tzasc_bug_on`. `f0480000.tzasc` is the **ARM TrustZone Address Space Controller** over DDR (`0x00000000..0x3FFFFFFF`) **[C]**:

- The R7's DDR code (`0x10020000..0x113B8000`) and the DSPs' DDR load images (`0x12800000..0x15600000`) are marked Secure/protected from Linux → reading `0x10420000` from `/dev/fmem` triggers a TZASC violation and resets the SoC.
- The DDR windows `0x0B6DA000` (5 MB), `0x11A00000` (4100 KB, up to `0x11E01000`) and `0x11F00000` (4096 KB), as well as the peripherals/SRAM/TCM at `0xF8000000..0xFFFFFFFF` (outside the DDR controller), **are reachable from Linux without triggering TZASC** **[C]**.

### 1.4 Cause of the reboots/freezes after ~6 s when testing `analog_view` [C/I]

1. **Hardware watchdog (`/dev/watchdog`):** `lib/libduml_hal.so` and `lib/libduml_frwk.so` export `Watchdog_Init`, `Watchdog_Feed` and `Watchdog_Delete` **[C]**, and register a `SIGINT` handler (`"receive sigint!process quit,let kernel feed watchdog!!!"` → `ioctl WDIOC_KERN_FEED_WDG`). Also, `dji_hdvt_gnd` runs `hdvt_sdrs_heartbeat_watchdog_entry` **[C]**. Stopping `dji_gls_wm150` or killing it with `SIGTERM`/`SIGKILL` and relaunching `dji_gls_wm150_original` by hand from `adb shell` breaks the watchdog feeding chain and the `RCCommon` IPC channels.
2. **Writing over the on-screen buffer without double-buffering:** `analog/view/analog_view.c` allocates two 4.66 MB ION buffers (`fb[0]`, `fb[1]`), does a single `push_frame` of `fb[0]` and keeps overwriting `va[0]` with `duss_hal_mem_sync` every 8 ms while the display DMA scans it.

---

## 2. New findings in the binaries (resolving `[?]` unknowns)

### 2.1 Proprietary format of the CEVA images (`cp_X164*`, `cp_X450*`, `cp_X451*`) [C]

Each decrypted `cp_X*.bin` file is NOT a flat dump, but a sequence of blocks with a **32-byte** header (`8 × uint32_t` little-endian):

```text
offset +0x00: uint32_t mem_type   // 1 = Program (PTCM / DDR code), 2 = Data (DTCM / DDR data)
offset +0x04: uint32_t byte_size  // usually 0x1000-byte blocks (or the final remainder)
offset +0x08: uint32_t dsp_addr   // destination address in the DSP's own memory map
offset +0x0C..0x1F: 5 × uint32_t  // 0x00000000
followed by byte_size bytes of data; ends with an all-zero 32-byte header.
```

Full map extracted from the DIY-mode images (`wm150_gls`):

| Image | Type | `dsp_addr` range | Size | Physical AP / R7 correspondence |
|---|---|---|---|---|
| `cp_X164a.bin` | `1` (Code) | `0x00000000..0x0002FF80` | 191.9 KB | X1643 internal PTCM |
| `cp_X164a.bin` | `1` (Code) | `0x11400000..0x11426D00` | 155.3 KB | DDR (`0x11400000`, 1:1 mapping) |
| `cp_X164a.bin` | `1` (Code) | `0x12800000..0x128002C0` | 704 B | DDR (`0x12800000`, 1:1 mapping) |
| `cp_X164a.bin` | `2` (Data) | `0x00001A00..0x0000E2C0` | 50.2 KB | **`0xF8001A00..0xF800E2C0`** (verified byte by byte against the `F8000000` dump) |
| `cp_X164a.bin` | `2` (Data) | `0x11604E40..0x11651000` | 297.0 KB | X1643 DDR |
| `cp_X164a.bin` | `2` (Data) | `0x118FF000..0x118FF0A0` | 160 B | DDR (dumped by `sdrs_log`!) |
| `cp_X164a.bin` | `2` (Data) | **`0xFAC62000..0xFAC63FC0`** | 8.0 KB | **Baseband SRAM `0xFAC62000` (exact 1:1 mapping with AP/R7)** |
| `cp_X450a.bin` | `1` (Code) | `0x00000000..0x000231C0` | 140.4 KB | XC4500 #0 internal PTCM (`0xF8A00000` in the R7 MMU) |
| `cp_X450a.bin` | `1` (Code) | `0x11900000..0x119087E0`, `0x12A00000` | 34.9 KB | XC4500 #0 DDR |
| `cp_X450a.bin` | `2` (Data) | `0x00000000..0x0007F020` | 105.6 KB | **`0xF8800000..0xF887F020`** (XC4500 #0 DTCM, 512 KB) |
| `cp_X450a.bin` | `2` (Data) | `0x11A84E40..0x11AC4000`, `0x11DFF000` | 248.6 KB | XC4500 #0 DDR (inside `0x11A00000:4100K`) |
| `cp_X451a.bin` | `1` (Code) | `0x00000000..0x00016D80` | 91.4 KB | XC4500 #1 internal PTCM (`0xF9200000` in the R7 MMU) |
| `cp_X451a.bin` | `1` (Code) | `0x11E00000..0x11E048C0`, `0x12C00000` | 19.1 KB | XC4500 #1 DDR (`0x11E00000..0x11E01000` falls inside `11A00000:4100K`) |
| `cp_X451a.bin` | `2` (Data) | `0x00000000..0x0007F020` | 113.9 KB | **`0xF9000000..0xF907F020`** (XC4500 #1 DTCM, 512 KB) |
| `cp_X451a.bin` | `2` (Data) | `0x11F84E40..0x11FC4340`, `0x12200000` | 249.0 KB | XC4500 #1 DDR (inside `0x11F00000:4096K`) |

**Key conclusion [C]:** any code on the CEVA DSPs accesses `0xFAD76780` and the shared DDR directly using exactly the same 32-bit physical address as Linux and the R7.

### 2.2 Fixed, safe tuning (RX-only, TX silenced) without AMT: Broadcast / Audience mode [C]

Until now it was thought that fixing the receive frequency on the goggles without a linked Vista meant risking the AMT commands (`0x605`/`0x607`), whose `0x7FFF, 1` fields could enable transmission.

Disassembling together `bin/dji_gls_wm150` (`listen_brdcast` at `0x1EFF0..0x1F134`, `set_silent` at `0x20998`), `bin/dji_hg_wm150` (`hdvt_send_cmd_to_cp` at `0x24B54`) and `cp_RTOSa.bin` (TLV parser at `0x10051180..0x100519BC` and `0x1004CDA8`) shows an **official stock path to tune any frequency in pure receive mode**:

1. **`/dev/dmi_msg_local_cmd` protocol [C]:**
   - 7-byte header: `magic = 0xFEEDFACE` (LE: `CE FA ED FE`), `u16 len_and_set = (payload_len + 1) | (cmd_set << 14)`, `u8 cmd_id`, followed by `payload`.
2. **RF silent mode (`HDVT_SDR_CFG_ID_SILENT_IND`, TLV tag `10` = `0x0A`) + frequency (`HDVT_SDR_CFG_ID_FREQ`, TLV tag `1`) [C]:**
   - It is exactly what `dji_gls_wm150` does when listening to a channel in **Audience / Broadcast** mode (`listen brdcast at %d`): it sends a 9-byte TLV `[tag=3: val=0, tag=10: val=1, tag=1: val=nf]` through `SET_VT_CONFIG_INFO`.
   - In `cp_RTOSa.bin` (`0x100517E4..0x10051938`), when `ctx[1] != 0` (goggles mode) and `tag 10 == 1` (`SILENT_IND = 1`) arrives together with `tag 1 = nf`:
     - It validates `nf` against the band table at `0x10185A1C` (`0x10065100`): stock, it accepts **5270–5924 MHz** (`nf = 2084..2738`, covering **all analog FPV channels A, B, E, F, Raceband R1–R8 and Lowband** from 5362 to 5917 MHz, since R1=5658 → `nf=2472` and R8=5917 → `nf=2731` fall within bands 3, 4 and 5) **[C]**.
     - It stores `ctx->nf = nf` (`[r4, #0x7c]`) and calls `0x1004CDA8`, which sets the TX silence flag (`+0x30383A = 1`), stops the search state machine (`0x10041290`), orders RF silence to L1 (`0x10043600`) and sends the new frequency (`0x1004CD4C`) **[C]**.
     - *Correction 2026‑12‑14:* the frequency travels in the `0x10043600` message itself (type 81: silence + `nf` + constant bandwidth `4` = 20 MHz); `0x1004CD4C` only clears state and starts a timer. See [session-2026-12-14-r7-silent-bw.md](session-2026-12-14-r7-silent-bw.md).

This removes the need for `AMT 0x605` and solves tuning to any analog FPV channel (R1–R8, F1–F8, A1–A8, B1–B8, E1–E8) without ever transmitting.

### 2.3 Official primitive for arbitrary writes into R7 and DSP RAM (`DATA_WRITE_REQ`) [C]

Disassembling the whole chain from `bin/dji_hg_wm150` (`hdvt_sdr_debug_write` at `0x26C74`, `hdvt_send_cmd_to_cp` at `0x24B54`) to `cp_RTOSa.bin` (`0xFEEDFACE` reader at `0x1002AA1C` → task `0x6F` at `0x10055AE4` → dispatcher `0x2005` at `0x10051E64` → case `cmd_id = 7` `DATA_WRITE_REQ` at `0x1005204C`):

- **Format on `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`):**
  - `cmd_set = 3`, `cmd_id = 7` (`SDR_AP_CMD_SDR_DEBUG_WRITE` / `DATA_WRITE_REQ`), 10-byte payload (`+0x01..0x0A` after `cmd_id`):
    `u32 addr` (`+1`), `u32 value` (`+5`), `u8 core` (`+9`), `u8 data_type` (`+10`).
  - There is also `cmd_set = 3, cmd_id = 6` (`SDR_AP_CMD_SDR_DEBUG_READ` at `0x26B20` / `0x10052044`).
- **Execution on the Cortex‑R7 (`core == 0`) [C]:**
  - If `addr` is not one of the `0xFFFF00xx` pseudo-registers, `0x10052970` directly calls **`0x10039300(addr, data_type, value)`**:
    - `data_type == 0`: `str r2, [r0]` → **`*(uint32_t *)addr = value`** (32 bits, with no range filter at all).
    - `data_type == 1`: `strh r2, [r0]` → **`*(uint16_t *)addr = value`** (16 bits).
    - `data_type == 2`: `strb r2, [r0]` → **`*(uint8_t *)addr = value`** (8 bits).
  - Since it is done by the Cortex‑R7 itself from the modem's Secure side, **TZASC does not block it** (`f0480000.tzasc` only filters the Linux AP).
- **Forwarding to the CEVA DSPs (`core != 0`) [C]:** `0x100529A4` calls `0x10042194(ctx, msg)`, forwarding the write order to the selected DSP core.

**Major strategic implication [C/I]:** we are **no longer blocked by `cp.img`'s cryptographic `PRAK` signature or by the lack of CEVA's proprietary compiler**:
1. Everything lives in volatile RAM after a normal boot (zero risk of bricking the goggles: a power cycle restores the original firmware intact).
2. We can compile **native ARMv7‑R code with `arm-none-eabi-gcc`** (already installed on the Mac) and inject it live into the RAM of the **Cortex‑R7** (which has both the IQ buffer `0xFAD76780` and the `LCDC` display hardware controller mapped), or inject a micro-stub into an `XC4500` through `core != 0`.

---

## 3. Challenging the architecture: optimal low-latency design

To fly an analog FPV drone, **end-to-end latency (camera → photons on screen) and robustness against RF dropouts are critical** (<15–25 ms desirable; never freeze the picture or require perfect interlacing).

### 3.1 What we drop or change from the earlier approach

| Aspect of the earlier approach | Real problem | New proposed approach |
|---|---|---|
| Fitting all of `analog_rx` + `cvbs_decoder` + `frame_mailbox` (820 KB) + `analog_rx_t` (440 KB) into a CEVA DSP | Needs a CEVA proprietary toolchain we don't have; uses `0x11F00000`, overwriting `.data` of XC4500 #1; waits for full interlaced frames (+33 ms of latency from buffering alone). | **Thin-DSP (or R7) architecture + line/band streaming**, reducing the 123 MB/s at the source and not waiting for full frames. |
| Feeding the raw 30.72 Msps straight into `fast_atan2` with no complex mixer or IQ channel filter first | 1) Tuning exactly (`offset = 0`), the **Rx DFE's DC notch** breaks the centre of the FM.<br>2) Shifting by −5 MHz, one sideband goes past the DFE's ±9.6 MHz cutoff, causing *FM clicks*.<br>3) 20 MHz of noise and interferers reach the non-linear discriminator (−3 dB of FM threshold). | **Tune the LO to `f_VTX − 2 MHz`** (the FM signal sits at +2 MHz, dodging the DC notch and fitting entirely within ±9.6 MHz) + **complex rotation to 0 Hz + an IQ low-pass filter with ÷2 decimation before the discriminator** (15.36 Msps → half the `atan2` CPU and a 3 dB better FM threshold). |
| `iq_ring.h` comparing 301 KB against a *shadow* copy | Spends twice the memory bandwidth, 301 KB of extra RAM and assumes a fixed size of `301 184` bytes (`0xFADC0000`). | First verify the exact end of the ring past `0xFADC0000` and find the DMA/write-pointer register at `0xF8000000`/`0xFAB00000` (or use the producer's own block counter). |
| `cvbs_decoder` waiting for 2 perfect interlaced fields (`good_fields == 3`) and flipping polarity every 150 ms if `frames == 0` | Micro-FPV CMOS cameras (e.g. BetaFPV C03) usually output **non-interlaced 240p/288p** (every field with the same phase `field == 1`): `good_fields` never reaches 3 → **always 0 frames** and `auto_polarity` flipping every 150 ms in a loop. Also, accumulating 2 fields adds **33.3 ms (NTSC) / 40 ms (PAL)** of unnecessary latency. | **Per-field rendering / rolling scanlines (<4–8 ms of latency):** draw each active line as it arrives (field line-doubling or direct writes to the field buffer at 60 Hz NTSC / 50 Hz PAL), accept progressive 240p/288p and keep a *free-run* sweep (visible snow instead of a frozen screen) during RF micro-dropouts. Detect polarity from HSYNC lock (<3 ms), not from full frames. |
| Launching `dji_gls_wm150_original` by hand and overwriting `va[0]` without a double buffer | Reboots/freezes from `/dev/watchdog` and `RCCommon`; *tearing* and the cost of `mem_sync` over 4.66 MB. | **Native integration into `dji_gls_wm150` through `wtfos-modloader`**: a menu option (or switching video channel in `GlassVideoChnlUIManager`, stopping the digital liveview + enabling Broadcast silent tuning), using `768×480`/`768×576` NV12 buffers (~550–660 KB) synchronised with `duss_hal_display_wait_sync_signal` / double-buffered at 60 fps. |

### 3.2 Live execution without breaking `PRAK` or depending on a CEVA toolchain

With the `DATA_WRITE_REQ` primitive confirmed in the binary (`0x10039300`, §2.3), two architectures are available in volatile RAM (without modifying `cp.img` in flash):

1. **R7 + Linux NEON option (the cleanest, and 100 % with open GCC/NDK toolchains):**
   - Inject through `DATA_WRITE_REQ` (`core = 0, type = 0`) an ARMv7‑R routine compiled with `arm-none-eabi-gcc` into the **Cortex‑R7** (which in analog `SILENT_IND=1` mode has no MAC/AES/H.264 traffic to process).
   - The R7 routine reads the IQ ring at `0xFAD76780` (baseband SRAM mapped in its MMU), applies the −2 MHz translation + ÷4 decimation + a fast integer ARMv7‑R FM discriminator (or writes YUV lines straight into the `LCDC` plane buffer, or leaves the **7.68 MB/s** demodulated video stream at `0x0B6DA000` for Linux with **ARM NEON** to decode CVBS + draw the OSD and push at 60 fps).
   - If the R7's CPU can itself decode the CVBS lines and write them directly into the `LCDC` framebuffer, **latency drops to the physical minimum (<2–4 ms, sub-frame)** because even the Linux hop disappears.
2. **Thin‑DSP CEVA option (`core != 0` or `/dev/fmem`) + Linux NEON:**
   - If the R7 were short of cycles at 30.72 Msps, a ~30-instruction micro-stub on an `XC4500` does only the decimation/discriminator (123 MB/s → **7.68 MB/s** at `0x0B6DA000`) and the Linux Cortex‑A7 with **ARM NEON** runs the whole `cvbs_decoder` + OSD + menu.

3. **Path 2 (if you already have your own DSP loading method):**
   - We now know the exact 32-byte block packing format (`mem_type=1/2`, §2.1) and the real addresses that avoid corrupting `.data` (`0x0B6DA000` for the mailbox). Even then, the three pipeline corrections (§3.1) must be applied: an LO offset of ~2 MHz + DDC/IQ filter before the discriminator, per-field output at 60/50 fps compatible with 240p/288p without waiting for strict interlacing, and a viewer integrated into `wtfos`.

---

## 4. UX integration on the goggles: menu vs dedicated mode

Comparison of the two options considered for enabling analog mode on the Goggles V2:

| Option | How it works internally | Advantages | Drawbacks |
|---|---|---|---|
| **1. Entry in the existing menu (inside `wm150_gls` via `wtfos`)** — **Recommended** | Like `msp-osd` / `GlassAvInChnlUI`: adds an "Analog 5.8G" entry (or reuses the video channel slot in `GlassVideoChnlUIManager`). On entry: stops the digital H.264 pipeline (`gs_lv_src_cp_stop_liveview`), puts the radio in `SILENT_IND=1` + `nf = FPV_channel − 2 MHz`, starts the demodulator and shows its own band/channel/RSSI OSD (R1–R8, F1–F8, etc.) controlled with the 5D joystick. On exit: restores normal digital search. | **Instant switch (<1 s) without rebooting the goggles**; coexists with `wtfos`, `msp-osd` and your Vista/Air Unit digital drones in the same session. | Shares a process with `dji_gls_wm150` (its threads must be respected and a clean double buffer used). |
| **2. Separate goggles mode (like switching between DJI FPV `wm170` and DIY `wm150`)** | `switch_glass_mode` changes `unrd -s product_type ...` and reboots the goggles (~25–30 s reboot), running a dedicated `start_dji_system_analog.sh` script. | A clean Linux environment dedicated to analog. | Forces a reboot every time you switch between an analog and a digital drone; also `LK` (bootloader) only loads radio images for the `product_type`s registered in `cp_LIST.bin`, so the `wm150_gls` base would still boot underneath. |

**Recommendation:** implement **Option 1 (mode switchable live from the `wm150_gls` menu via `wtfos`)**. It needs no reboot, takes advantage of `wm150_gls` mode already having `cp_RTOSa` loaded with support for `listen_brdcast`/`SILENT_IND=1` across the whole 5270–5924 MHz band, and allows changing the analog channel with the 5D button just like a built-in receiver.

---

## 5. Concrete next validation steps (in order)

1. **Passive/safe silent tuning test (`SILENT_IND=1` + `nf`):** send the `listen_brdcast` command from Linux (or pick a channel in Audience) with a VTX on, e.g. R1/F1/R8, and check at `0xF8000000` (`rfcfg.py`) that the radio **stops hopping 5745/5839/5766**, stays fixed on `nf` at 20 MHz (30.72 Msps) and the IQ buffer `0xFAD76780` delivers the continuous FM signal with no RF emission.
2. **Measure the exact end of the IQ ring in `0xFAB00000..0xFAF00000`:** dump `0xFADC0000..0xFADC8000` (32 KB) to confirm whether the ring is exactly `307 200` bytes (`76 800` samples = 2.5 ms) and look for its write pointer.
3. **Live write test into radio RAM (without touching flash):** check whether `SDR_AP_CMD_SDR_DEBUG_WRITE` or `/dev/fmem` can write 4 bytes into a free area of `0x0B6DA000` and of `XC4500 #1`'s TCM/DDR.
4. **Update `analog_rx` and `analog_view`:**
   - Move `ANALOG_MAILBOX_BASE` to `0x0B6DA000`.
   - Add complex rotation + an IQ low-pass ÷2 before the FM discriminator.
   - Redesign `cvbs_decoder` for low-latency per-field/per-line output (<5 ms) with non-interlaced 240p/288p support and *free-run* through dropouts.
   - Turn `analog_view` into a `wtfos` package with an NV12 double buffer synchronised to VSYNC.
