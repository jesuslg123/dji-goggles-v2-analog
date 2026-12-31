# Goggles V2 radio: receive chain

Reverse-engineering notes on how the radio signal is processed in the DJI Goggles V2 (gl170), from the antenna to the video on screen. This document grows as the analysis advances.

## Certainty levels

Each claim carries a tag:

| Tag | Meaning |
|---|---|
| **[C] Confirmed** | It is literally in the binary (string, table, header) or has been measured on hardware. File and offset are cited. |
| **[I] Inferred** | Deduced from function names, error messages or terminology, without disassembling the code. Very likely, but not verified. |
| **[S] Assumed** | Hypothesis based on general knowledge (LTE, CEVA, other DJI chips). It may be wrong. |

When this document started, none of its points came from disassembly. When a function is disassembled, the tag moves to [C] and the address is noted (sections 6.5 and later are from disassembly).

## Sources

| File | Origin | Notes |
|---|---|---|
| `cp.img` | Firmware package `gl170_v01.07.0000`, `decrypted/pkg/cp.img` (firmware V01.07.0000, build 10.05.20.64, header date 2023‑03‑21; see [firmware-reference](firmware-reference.md)) | Decrypted with `dji_imah_fwsig.py`, key TBIE‑2020‑02, signature not verifiable (`-f`). Read-only: it is signed and cannot be modified. |
| `cp_RTOSa.bin` | Module of `cp.img`, DIY mode (wm150_gls, Vista/Air Unit) | sha256 `81b1ef3bc182b098…` |
| `cp_X164a.bin` | Same, CEVA X1643 DSP | sha256 `48433319754cbd9a…` |
| `cp_X450a.bin` | Same, CEVA XC4500 #0 DSP | sha256 `3ff5b01e3c94a04d…` |
| `cp_X451a.bin` | Same, CEVA XC4500 #1 DSP | sha256 `c92fe09c3ca330eb…` |
| `lib/modules/pigeon_modem.ko` | Goggles rootfs (build 10.00.16.84) | Linux-side driver. It is from an older build than the `cp.img`. |

Offsets are positions inside each extracted `.bin` (not memory addresses). Load addresses are in each module's `.ini` headers (for example, the RTOS images link at `0x10020000`).

Only the DIY-mode image set (suffix `a`) has been examined. The O3, Avata and FPV modes use other images (suffixes with no letter, `c`, `d`) that have not been reviewed for this.

## 1. Architecture: which core does what

**[C]** `cp_LIST.bin` assigns an image to each core, per mode (wm170_gls, wm150_gls, upgrade_rcss, wm169_gls, wm169_air_unit_gls):

| Core | Image (`cp_LIST.bin`) | DIY module | Load address |
|---|---|---|---|
| ARM Cortex‑R7 | `pigeon_rta7.bin` (0xac) | `RTOSa` | `0x10420000` (links at `0x10020000`) |
| ARM Cortex‑M0 | `pigeon_m0.bin` (0x2c8) | `M0IMa` | `0x10000000` |
| CEVA X1643 | `x1643.bin` (0x4e4) | `X164a` | `0x13000000` |
| CEVA XC4500 #0 | `xc4500_0.bin` (0x700) | `X450a` | `0x14000000` |
| CEVA XC4500 #1 | `xc4500_1.bin` (0x91c) | `X451a` | `0x15000000` |
| — | `share_info.bin` (0xb38) | `SHRIa` | — |
| — | — | `RFNVa`, `PHYSa` | `0x0B000000`, `0xBBD8000` |

- **[I]** That "rta7" is a Cortex‑R7 and that x1643/xc4500 are the CEVA‑X1643 and CEVA‑XC4500 DSPs is deduced from the names.
- **[I]** `RFNV` = RF calibration NVRAM. Based on the X1643 string `RF_NVRAM LOAD ERR` (0xacf68).
- **[S]** `PHYS` = physical-layer parameters. Based only on the name and a small uninterpreted header.
- **[I]** The X1643 was built on `Jul  3 2020` (0xae160).

**[I] LTE base.** All the terminology is LTE: subframe, SFN, PDCCH, PDSCH, PUCCH, TB/CB, HARQ, cell search, RRC/RRM. Source paths are `../PigeonPs/custom/hlc/…`, `../PigeonPs/custom/mac/…`.
**[S]** The PHY looks derived from a commercial LTE stack (LeadCore style) adapted by DJI.

## 2. Signal path (receive, air → goggles)

```
antenna ×2 → RF (LNA/PA, PLL) → ADC → Rx DFE (HW) → [XC4500 #0] sync + FFT + channel estimation
         → [XC4500 #1] MIMO equalisation + QAM demapping → [HW BRP] channel decoding + HARQ
         → [R7] MAC → AES → H.264 → HW vdec → LCDC/MIPI → screens
                     └→ ICC messages / shared memory → Linux (pigeon_modem.ko)
```

The X1643 is not on the data path. It coordinates and times everything above (RF, AGC, DFE, HARQ).

### 2.1 Antenna and RF

- **[C]** The X1643 contains the RF driver. Error messages: `PLL LOCK FAIL` (0xabdec), `synt freq set value err` (0xad05c), `RC CAL FAIL` (0xac550), `input nf err` (0xabdfc), `2G freq offset is not support` (0xabe0c), `chain_num err` (0xabe4c).
- **[C]** It talks to the hardware over I2C and SPI: `I2C0 ret:%d` (0xac73c, also I2C3/4/5), `INVALID SPI ID` (0xac7fc).
- **[C]** Power amplifier policy per band: `UAVSS: 2G PABYPASS` (0xad5b0), `UAVSS: 5G NO_PABYPASS` (0xad5c4).
  - **[I]** At 2.4 GHz the PA is bypassed; at 5.8 GHz it is used.
- **[I]** Two receive chains. Based on `chain_num`, `rx ant error` and the R7 logging `DRssi0` and `Drssi1` (0x267f4, 0x267fc).
- **[C] (on hardware, see project memory)** The frequency is passed as `nf` = MHz − 3186. The radio log `DlFreq 2398` matched 5584 MHz measured with the lap timer.
  - **[I]** That the X1643 receives that same `nf` is based on `input nf err` and `nf is error`.
- **[S]** Which RF transceiver it is (integrated in the SoC or external) is unidentified.

### 2.2 ADC and digital front end (Rx DFE)

- **[C]** The X1643 configures an "Rx DFE" block: `DdRxDfeInitAddWinCoef: rxdfe path index error!` (0xab91c), `rx dfe bitmap err`.
- **[I]** The DFE is hardware and applies windowing/filtering per antenna path. Deduced from "path index" and from the DSP only writing coefficients.
- **[S]** The DFE includes decimation, DC/IQ correction and frequency conversion, as in a typical LTE front end. No strings confirm it.
- **[C]** There are `DAC ABB MAPPING ERROR` messages (TX side, ABB = analog baseband).

### 2.3 AGC

- **[C]** The AGC is in the X1643: `agc can't get fine` (0xac5cc), `agc index out of range.` (0xad018), `DEBUG MGAP AGC` (0xae068).
- **[I]** It is a software loop with an indexed gain table and a coarse and a fine phase ("can't get fine").
- **[I]** It uses measurement gaps (MGAP) to measure. It is not compatible with LBT at the same time: `Cannot support LBT and MGAP in the same time!` (0xae4b0).
- **[C] (2026‑12‑09)** AGC gain tables located in the DDR `.data` section of `cp_X164a.bin`: **`0x11610C74`** (2.4 GHz, ≥ 58 entries × 8 B) and **`0x11610E4C`** (5.8 GHz, ≥ 58 entries × 8 B), format `int16[4] = {gain_dB (-46..+27), lna_idx (0..3), tia_idx (0..2), pga_idx}`, plus an auxiliary table at **`0x11611060`** (6 B stride). They live in DDR protected by `f0480000.tzasc`. `cp_RFNVa.bin` (`0x0000..0x5FFF`) uses signed `int8` tables with sentinel `0x9c` (`-100`, disabled entry), identical to Sparrow2's `pwr.bin` (Goggles 3).

### 2.4 Timing (frame and TPU)

- **[C]** The X1643 manages a frame timer and a "timing points" unit: `DjiFrameTimerCreate` (0xad210), `TP INSTR OVERFLOW` (0xad170), `spi cmd num overflow`, `TP gap time overflow`, conversions `dd_local2abs` and `dd_net2local`.
- **[I]** SPI commands to the RF (gain or frequency changes) are scheduled to run at specific instants of each subframe, as in an LTE modem.
- **[I]** The subframe lasts 1 ms. The DSPs' time budgets are 1 to 1.2 ms (see 2.5 and 2.6).

### 2.5 Synchronisation, FFT and channel estimation (XC4500 #0)

- **[C]** Synchronisation: `slot_peak_pos error!` (0x75764), `sync: wrong ics mode` (0x75718), `Bin Try Index Error!` (0x755c8), `sync: do not support bw<=5Mhz`, `Not Support DL 5M Sync!`.
  - **[I]** ICS = initial link search ("initial cell search"). The slot peak is sync detection.
  - **[S]** "Bin try" is the frequency error (CFO) search trying several offsets.
- **[C]** FFT: `wrong ifft size` (0x755b8), `fft m int msg invalid` (0x75a38).
- **[C]** Channel estimation with a time budget: `DL RxChEst runs longer than 1.2ms` (0x75998), `UL RxChEst runs longer than 1ms`, `invalid rs type` (0x75858).
  - **[I]** It uses pilot reference signals (RS), like LTE.
- **[C]** Conversion to dB: `algo_cf linear to db outdata format is error!` (0x75a90).
  - **[I]** This is where the power and SNR measurements later reported by the X1643 are computed (`SIGNAL:slave=%d,time=%ld, snr=%d`, X1643 0xae0e8).

### 2.6 Demodulation (XC4500 #1)

- **[C]** MIMO: `DdMimoMemAllocLookup: invalid bw ind` (0x678fc), `mimo error int !`.
  - **[I]** Combines or equalises the two receive antennas. It may be MRC or real MIMO; unknown which.
- **[C]** Modulation: `e_modulation_type error` (0x679e8), `not soupport modulation type!!!!` (0x67b6c).
  - **[I]** QAM demapping to soft bits (LLR).
- **[C]** Tasks: `AlgoSc2RxPriTask`, `AlgoSc2RxSecTask`, `AlgoSc2TxTask`, `AlgoSc2BitRevTask` (0x67e24).
  - **[S]** BitRev = bit reordering (deinterleaving) before the decoder.
- **[C]** Budget: `DL RxDemod runs longer than 1ms` (0x67ad8).
- **[C]** `SRC os number error` (0x67a78), `SRC bandwith error`.
  - **[S]** SRC = sample rate converter with an oversampling factor. Unconfirmed.

### 2.7 Channel decoding and HARQ

- **[C]** `DdTxBrpOneTbComputeCbInfo: F is not zero.` (X1643 0xab718). Also appears in the X451.
  - **[I]** It is the segmentation of a transport block (TB) into code blocks (CB) with F filler bits, exactly LTE's turbo-code procedure (TS 36.212). It points to turbo-type coding, not LDPC.
  - **[I]** "BRP" (bit rate processing) is a hardware accelerator: `DdTxBrp: Reset Overtime!`, `1 Tb Complete Overtime!`. The strings found are TX side.
  - **[S]** RX decoding is also done in the BRP. No equivalent "DdRxBrp" string confirms it.
- **[C]** HARQ in the X1643: `DL HARQ index error` (0xadea4), `UL HARQ index error`, `UAV not support harq`, `UL not support harq!`.
  - **[I]** There are HARQ retransmissions on the downlink and not on the uplink.

### 2.8 Upper layers on the R7 (RTOSa)

- **[C]** Source files: `dji_hlc.c` (0x15f1f), `dji_rrc.c` (0x3e40b), `dji_rrm.c` (0x45ee7), `dji_tbs_map.c` (0x4ebcb), `dji_hlc_x1643_intf.c` (0x3c91b), `dji_apcp_shram_intf.c` (0x1591f), `media_mac_if.c` (0x6b6e7), `dji_aes.c` (0x7cfce).
  - **[I]** HLC = link control. Decides frequency, bandwidth and MCS, and sends orders to the X1643. RRC/RRM manage states and resources. `tbs_map` translates MCS into block size.
- **[C]** Encryption: `sdr_sec, AES256 …` (0x805a0), `algo_type == E_SECURE_AES_256 || algo_type == E_SECURE_AES_128`, session keys stored in `data/sdr_sec_record`.
  - **[I]** The video stream is AES-encrypted and decrypted on the R7.
- **[C]** Video decoder and display in the same RTOS: `h264hwd_decoder.c` (0xce4d0), `wl_codec_vdec` (0x113609), LCDC/MIPI DSI, `LT9611` (0x71139, HDMI output).
  - **[I]** H.264 is decoded in hardware controlled by the R7 and sent directly to the screens. Linux is not on the video path.
  - **[S]** In non-DIY modes the split could change. Not reviewed.
- **[C]** Visible logs: `DlFreq` (0x26738), `DRssi0`, `Drssi1`.
- **[C]** Racing channel scan: `P_L1C_HLC_SCAN_RACING_CHN_IND: num=%d, bw=%d, mode=%d, ch_info=[…]` (0x190f44).
  - **[I]** Returns an occupancy and power value per channel. It is the closest thing to a spectrum analyser that exists, but it does not give the signal.

### 2.9 Linux side

- **[C]** `pigeon_modem.ko` is built from `…/driver/icc_v2/…` (0x7c32a). It acts as a bridge: opens ICC channels, maps receive memory and delivers packets (`GET_BRIDGE_RX_PKT` 0x8a77, `fail to remap rx memory` 0x8064).
- **[I]** What goes through it is control messages, status and CP logs, not IQ samples.
- **[I]** The R7 has an AP/CP shared memory interface (`dji_apcp_shram_intf.c`). It fits the shared structure at `0x0B52A000` seen in the pairing analysis (bindfix).

## 3. Link format

| Item | Value | Certainty | Evidence |
|---|---|---|---|
| Downlink bandwidths | 10 / 20 / 40 MHz | [C] | assert in RTOSa with `E_L1C_BANDWIDTH_10M/20M/40M` (0x1910aa) |
| Uplink bandwidth | 1.4 MHz | [C] | `pMsg->t_config.u16_ul_bandwidth == E_L1C_BANDWIDTH_1P4M` (0x1842b) |
| Downlink < 10 MHz | not supported in sync | [C] | `sync: do not support bw<=5Mhz` (X450) |
| Downlink channels | PDCCH0, PDCCH1 (control), PDSCH (data/video) | [C] names / [I] function | `pdcch0 only`, `pdsch sync type error` (X450); `pdcch0payload.bin`, `pdschpayload.bin` (X164) |
| Uplink channels | PUCCH1, PRSCH | [C] names / [I] function | `PUCCH1 Payload Overflow` (X164 0xae3a0), `prsch rx ant error` (X450 0x75cf4) |
| Subframe | 1 ms | [I] | 1 / 1.2 ms budgets in X450/X451 |
| Modulation | OFDM on the downlink | [I] | FFT/IFFT, RS, channel estimation |
| Coding | turbo type (LTE segmentation) | [I] | `F is not zero` |
| LBT / measurement gaps | exist | [C] | `Cannot support LBT and MGAP…` |
| Frequency | `nf` = MHz − 3186 | [C] (hardware) | `DlFreq 2398` = 5584 MHz |

## 4. Implications for the projects

*(Written before 2026‑12‑08; later superseded in part: the project now reads the IQ ring from a Linux kernel module and demodulates FM on the Cortex‑A7, see [analog-status.md](analog-status.md).)*

| Claim | Certainty |
|---|---|
| IQ samples only exist in the DFE and in DSP memory. | [I] |
| There is no path that *exports* IQ to Linux in real time. Physical memory can be read with `/dev/fmem` (section 6.3), which would allow snapshots if the buffer is located. | [I] no export; [C] `/dev/fmem` |
| `cp.img` is signed (PRAK) and cannot be re-signed, so changing the DSPs' processing (for example, to demodulate analog FM) is not viable. | [C] signature not verifiable with public keys; [I] that boot checks it |
| What can be controlled from Linux: frequency (low-band mod, verified on hardware), bandwidth and MCS through messages, and reading RSSI/SNR/scan. | [C] frequency; [I] the rest |

## 5. IQ, demodulation and analog reception

### 5.1 Which part of the chain depends on the signal type

| Stage | Works for any signal? | Certainty |
|---|---|---|
| Antenna, LNA, PLL (2.1) | Yes. Tunes any frequency within its range; the low-band mod proves it (5584 MHz). | [C] off-table frequency; [S] exact synthesiser range |
| ADC + Rx DFE (2.2) | Yes. Delivers IQ samples of whatever is in the channel, whatever the modulation. | [C] IQ buffer seen on hardware (6.4); [S] sample rate |
| AGC (2.3) | Almost. Adjusts the gain by power, but its measurements are scheduled in the DJI frame. | [I] |
| Sync / FFT / channel estimation (2.5) | **No.** Looks for the DJI signal's sync. If it doesn't find it, nothing passes to the following stages. | [I] |
| Demodulation and decoding (2.6, 2.7) | **No.** OFDM + QAM + turbo, specific to the DJI link. | [I] |

**[I]** The IQ samples are the last point where the signal is "generic". Receiving another modulation (for example analog FM) would require new code right there, in place of the sync stage.

### 5.2 What analog would need (FM, 5.8 GHz)

Steps of an analog video receiver and who would do them:

| Step | Where it would have to run | Viable | Certainty |
|---|---|---|---|
| Tune 5.3–5.9 GHz | Current RF | Yes | [C] range tested at 5584 MHz; [S] the rest |
| Filter ~20 MHz of channel | DFE in 20 MHz mode | Yes, the passband is ~19 MHz (62 % of 30.72 Msps) | [C] filter shape measured; [I] fs = 30.72 Msps |
| FM discriminator (IQ → composite video) | New code on a CEVA DSP | **No**: signed DSP code | [C] PRAK signature not verifiable with public keys; [I] that it is checked at boot |
| Decode PAL/NTSC (sync, colour) | New code on DSP or R7 | **No**: signed | same |
| Bring the picture to the screens | R7's LCDC pipeline | Only from the R7 (signed) | [I] |

### 5.3 Existing ways to get IQ out

- **[C]** Link statistics visible in the R7 log (contiguous strings in `cp_RTOSa.bin` 0x26738–0x26814): `DlFreq`, `DlBw`, `UlMcs`, `DlMcs`, `TxPower`, `goodput`, `fSINR`, `noise0`, `noise1`, `SINR0`, `SINR1`, `RSSI0`, `RSSI1`, `RSRP0`, `RSRP1`, `DRssi0`, `Drssi1`, `fFO1`.
  - **[I]** They are aggregate values (dB, frequency offset), not samples.
- **[C]** Racing channel scan (2.8): occupancy per channel.
- **[C]** `DIAG recv DUMP_MEM_REQ %x, %d` (0x4d80): memory read for diagnostics.
  - **[S]** In theory it could read an IQ buffer from a DSP's memory. In practice it would be isolated snapshots, not real time: useless for video and untested.
- **[C]** `CPA7_dump_file`, `DSP0_dump_file`, `DSP1_dump_file` (0x24434–0x24454).
  - **[I]** Memory dumps after a failure (assert), not a data stream.
- **[C]** `u32_tpu_snapshot_type` (X1643 0xac8bc).
  - **[S]** It is a TPU timing capture, not samples.

- **[C]** Linux can read physical memory with `/dev/fmem`, including the DSP memories that `sdrs_log` dumps (section 6.3).
  - **[S]** If the IQ buffer is in one of them, IQ snapshots can be taken from Linux. It would be slow and not real time, but enough to locate the buffer and study its format.

**[I] Conclusion:** there is no continuous IQ stream to Linux. At most, snapshots through `/dev/fmem`.

### 5.4 The path that does exist: AV‑in (ADV7280)

- **[C]** The R7 has a full driver for the ADV7280M analog video decoder (`adv7280m: … init`, `set_video_standard`, `video_streamon`, `read_status`, `free_run`; 0x926e4–0x93964) and the message `ANALOG_MODE_SET_REQ:` (0x352d4).
- **[I]** That chip receives composite video on a physical pin (AV input) and converts it to digital for the screens. It already does the "decode PAL/NTSC" step in hardware.
- **[S]** The realistic way to see analog on the goggles is an external 5.8 GHz receiver (RX5808-type module) connected to that AV input. It does not need to touch signed firmware.
- **[S]** How Visor's analog mod for Goggles 3 does it is unknown; its public website gives no details.

## 6. Memory map and AP↔CP channels

Source: Linux device tree in `normal.img` (firmware V01.07, decrypted with TBIE‑2020‑02). There are 6 DTBs; our goggles' one is `DTB2`, model "DJI Pigeon WM170 GLASS V2". The `modem` node is identical in DTB7 (WM150 GLASS V5).

### 6.1 Memory

| Range | Use | Certainty |
|---|---|---|
| `0x08000000`–`0x13F00000` | `modem_rsv_region@0`, `no-map`: DDR reserved for the CP (images, buffers) | [C] |
| `0x1B700000`–`0x3D000000` | `modem_rsv_region@1`, `no-map` | [C] |
| `0x60000000`, 8 MB | `modem,top_sys`: modem subsystem registers | [C] name / [S] that the DFE, TPU and ABB are here |
| `0xFFFC1000`, 4 KB | `modem,top_share`: shared SRAM (the link state at `0xFFFC111D` from bindfix falls here) | [C] |
| `0x0B52A000`, 64 KB | `modem,nvram_uncal_share` (the shared structure from the pairing analysis) | [C] |
| `0x0B53A000`, 128 KB | `modem,nvram_cal_share` | [C] |

### 6.2 ICC channels (AP = Linux, ap1 = R7, dsp0–2 = X1643, XC4500 #0, #1)

| Channel | ICC | Shared memory | Notes |
|---|---|---|---|
| `dmi_log_x1643` / `xc4500_0` / `xc4500_1` / `rta7` | ap0↔dsp0/1/2, ap0↔ap1 | `0x13500000`… | logs of each core [C] |
| `dmi_msg_remote_cmd`, `local_cmd`, `amt_cmd` | ap0↔ap1 1.0/2.0/3.0 | `0x13678000`… | control messages [C] |
| `dmi_data_video` | ap1→ap0 6.0 | `0x0DBDA000`, 512 KB, 2 KB packets | raw video from the R7 to Linux [C] name |
| `dmi_display_tx` / `dmi_display_rx` | ap0→ap1 8.0 / ap1→ap0 8.0 | — | **display channel from Linux to the R7** [C] name / [S] that it allows sending images |
| `dmi_media_video` | ap1→ap0 11.0 | `0x35000000`, 12 MB | [C] |
| `dmi_liveview_store` | ap1→ap0 10.0 | `0x3C000000`, 6 MB | [C] |

**[S]** `dmi_display_tx` could be the way to show a picture without touching the R7: the DSP leaves the frame in shared DDR, Linux picks it up and sends it through that channel. Unverified.

### 6.3 Physical memory access, TZASC, R7 MMU and CEVA DSP format (updated 2026‑12‑08)

- **[C]** The kernel includes the `fmem` driver (string `fmem` in the decompressed kernel). `bin/dump_p1_bw.sh` reads DDR with `busybox dd if=/dev/fmem`.
- **[C]** `bin/sdrs_log` dumps these regions when a DSP dies (`busybox dd if=/dev/fmem bs=1K skip=<addr/1024> count=<KB>`): `0xF8000000` 64 KB, `0xF8800000` 512 KB, `0xF9000000` 512 KB, `0xFAC52000` 88 KB, `0xFAD40000` 512 KB, `0xFFFC0000` 16 KB, `0x0B6DA000` 5 MB, `0x118FF000` 4 KB, `0x11A00000` 4100 KB, `0x11F00000` 4 MB.
- **[C] (2026‑12‑08)** Cortex‑R7 MMU/MPU table in `cp_RTOSa.bin` (`VMA 0x1017F6B8..0x1017FA90`) and the 32-byte block format `(mem_type, byte_size, dsp_addr, 0…)` decoded in `cp_X164a/X450a/X451a.bin` (full details in [session-2026-12-08-findings-and-architecture.md](session-2026-12-08-findings-and-architecture.md)):
  - `0xF8000000` = X1643 DTCM; `0xF8800000` / `0xF8A00000` = DTCM (512 KB) / PTCM (192 KB) of XC4500 #0; `0xF9000000` / `0xF9200000` = DTCM / PTCM of XC4500 #1.
  - `0xFAB00000..0xFAF00000` (4 MB) = L1 shared baseband SRAM (includes `0xFAC62000` loaded by `cp_X164a.bin` and the IQ ring at `0xFAD76780`). **Confirms a 1:1 physical mapping** from the DSPs to the `0xFAxxxxxx` SRAM and DDR.
  - `0x11A00000:4100K` and `0x11F00000:4096K` hold the DDR `.data` sections of `XC4500 #0` (`0x11A84E40..0x11AC4000`) and `XC4500 #1` (`0x11F84E40..0x11FC4340`); **they are not just empty log regions**.
  - The reboot when reading `0x10420000` from Linux is caused by the TrustZone controller `f0480000.tzasc` (`tzasc_bug_on` in `start_dji_system_wm150.sh`).
- **[C] (2026‑12‑08) Fixed RX-only tuning and arbitrary RAM writes through `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`):**
  - `SET_VT_CONFIG_INFO` with `SILENT_IND=1` (tag 10) + `FREQ=nf` (tag 1), used by `listen_brdcast` (Audience mode), stops the search hops on the goggles, silences the transmitter and tunes any frequency between **5270 and 5924 MHz** (`nf` 2084–2738) without AMT (`0x100518D0`, `0x1004CDA8`).
  - `DATA_WRITE_REQ` (`cmd_set=3, cmd_id=7`, `0x1005204C`) executes `*(uint32_t *)addr = value` unfiltered on the Cortex‑R7 itself (`core=0`, `0x10039300`) or forwards it to the DSPs (`core!=0`, `0x10042194`), allowing *hot-patching* in volatile RAM without modifying or re-signing `cp.img`.
  - **[C] (2026‑12‑14) Verified on hardware:** `analog/probe/r7_poke_test.c --verify-ddr` wrote a test word to free Non‑Secure DDR at `0x0BBD9000` through the R7, read it back with `/dev/fmem` and restored the original value. No reboot. This proves 32-bit writes to that DDR address, not that writing code is safe.
  - **[C, binary] (2026‑12‑14)** The R7 memory map in `cp_RTOSa.bin` (VMA `0x1017F6B8`) covers the baseband SRAM (`0xFAB00000`, 4 MB), so a demodulator on the R7 could read the IQ ring directly **[I]**. **[?]** Which part of the R7's own RAM is free cannot be seen from Linux.
- Tool for finding the IQ buffer in those dumps: `analog/probe/`.

### 6.4 IQ buffer located (hardware, 2026‑11‑29)

- **[C]** Reading the DSP memories through `/dev/fmem` with the radio running works without disturbing it (3 dumps, frame counter advancing, no reboots).
- **[C]** Live buffer with IQ samples from `0xFAD76780` up to at least `0xFADC0000` (301 184 bytes = 75 296 complex samples): interleaved I,Q, int16 little-endian.
- **[C]** Without a link it holds Gaussian noise at −47 dBFS, digitally filtered (flat band over 62 % of fs, −56 dB out of band) and with a notch at DC.
- **[I]** It is the Rx DFE's output (2.2), not the raw ADC, in a direct-conversion receiver.
- **[S]** fs = 30.72 Msps. Not measured.
- **[C]** With a link (5735 MHz, MCS 22) the same buffer holds something else: flat spectrum, almost constant envelope, bursts every ~4796 samples. No dumped region then holds filtered time-domain IQ.
- **[I]** It is a DSP's working memory that gets reused: time-domain IQ only while searching for the link.
- **[S]** It is the initial search (ICS, 2.5) capture buffer.
- **[C]** With a strong analog VTX 3 MHz away (R3, 5732 MHz) the buffer **tail** (from +24 KB) was **frozen** (0 % change between dumps) with the VTX's video inside, and the log showed `dschNum 1, dschErr 1`. In the baseline with no VTX or Vista (P0, 300 dumps, [radio-bench.md](radio-bench.md) §6) the tail **never** freezes and `dschNum` never goes above 0: both are specific to the VTX **[C]**. The buffer head at rms ~2 (36 dB lower), which I had attributed to the VTX, also appears without it **[C]**. The FM does not appear in the head.
- **[I]** With the stock firmware this buffer is no use for receiving analog in real time.
- **[C]** But the frozen area contains a 69 152-sample capture whose FM output has a video line period of 1951.2 samples (34 lines).
- **[I]** It is the VTX's video, in NTSC, and **fs = 30.72 Msps** (NTSC would give 30.70 MHz, ±0.15 %).
- **[C]** Passing it through `analog_rx` does not lock: only ~9.4 µs per line has strong amplitude (blanking, at the edge of the passband, −0.319 fs); the rest arrives 30–50 dB attenuated.
- **[I]** The VTX's FM excursion fell almost entirely outside the passband (~19 MHz). To receive analog, the radio has to be centred on the VTX.
- **[C]** With the VTX on A8 (5725) the signal disappears; on A7 (5745) a line appears at +0.252 fs, but weak and with no line structure.
- **[I]** The spectrum is not mirrored.
- **[I]** With the stock firmware no capture with the FM in band has been obtained, so the receiver is still not validated with a real signal. *(Later solved with `SILENT_IND=1` tuning, see [analog-status.md](analog-status.md) §2b.)*
- **[C]** At `0xF8000000` there are RF configuration registers: `nf`, bandwidth index (4), `30720`/`61440` kHz and 4 gain values (60 with noise, 20–21 with a link, **[I]** gain index). Next to them, the LTE table of sample rates (1920…61440 kHz) and FFT sizes (128…4096).
- **[I]** fs = 30.72 Msps, with high confidence: the table and the line-period measurement both say so.
- **[C]** While searching, the radio hops frequency (5745 and 5839 MHz seen). The log's `DlFreq` stays frozen after the link is lost and does not reflect the real frequency.
- **[C]** With the VTX on F6 (5840 MHz) the registers were at 1.4 MHz (1920 kHz), 5766 MHz and gain −10. That state **also happens with no VTX or Vista** (P0b: it is 1.40 s of each 3.07 s search cycle, 46 % of the time), so it is **not** a reaction to the interference **[C]**; **[I]** it is part of the search cycle.
- Details and next experiments: `analog/probe/README.md`.

## 6.5 How the R7 sends tuning to L1 (disassembly, 2026‑11‑29)

Tool: `arm-none-eabi-objdump -D -b binary -m arm --adjust-vma=0x10020000 cp_RTOSa.bin`.

| Fact | Certainty | Evidence |
|---|---|---|
| The R7 code (RTOSa) is **32-bit ARM**, not Thumb | [C] | jump tables and `ldr rX, [pc, #…]` loads only consistent in ARM mode |
| The logs do not reference their strings: they are emitted with a numeric identifier (`movw r0, #id` + `bl 0x100227d8`). That is why many strings have no references | [C] | e.g. id `0x210b` in the `SET_DEFINED_FREQ_BW` handler |
| `0x10038950` builds a **32-byte, type 10** message, with `nf` (from `ctx+0x7c`) at +24, bandwidth index (from `ctx+0x7e`) at +26 and an argument at +28, and sends it with `0x1005c114(ctx->byte0, msg)` | [C] instructions | |
| That message is the tuning order to L1 (X1643) | [I] | nf/bw fields; an `assert` requires bw ∈ {3, 4, 5} = 10/20/40 MHz |
| `0x10038a70` is the **search frequency-hopping routine**: walks a list of up to 40 entries (`ctx+0xa4` index, modulo 40), with u16 `nf` at `ctx+0xa8+2·i` and a u8 bandwidth code at `ctx+0x148+i`; copies the entry to `ctx+0x7c/+0x7e` and calls `0x10038950` | [C] instructions / [I] meaning | fits the 5745/5839 MHz hops seen in the RF registers |
| The `E_HLC_SET_DEFINED_FREQ_BW` handler (near `0x100558fc`) reads the requested bandwidth code (`+12`) and frequency (`+14`) from a global structure at `0x10C6E398`, compares them with `ctx+0x7e/+0x7c` and, if they change, calls `0x10037cb4` (frequency), `0x100379e8` (bandwidth) and `0x10038950` (send to L1) | [C] instructions / [I] names | |
| `0x10038548` prepares the search with **frequencies fixed in the code**: normal case A = 2653 (**5839 MHz**) and B = 2559 (**5745 MHz**), bandwidth code 2; if `0x100372f8() == 7`, only 5745; if `ctx[1] == 0` and not, only 5839; if `0x10038518()` (area 0xC01/0xC41), invalid; in the other band (`0x10036198() != 1`), 1010 and 1067/2550 with code 3 | [C] constants (`movw r0, #0xa5d` / `#0x9ff`) | |
| `0x10038490` fills the 40 entries choosing A or B with a pseudo-random generator (LFSR at `0x1003833c`, seed at `ctx+0x70`) | [C] instructions / [I] LFSR | |
| This matches what was measured on hardware: the RF registers alternate 5745 and 5839 MHz while the radio searches | [C] | section 6.4 |
| In the global structure `0x10C6E398`: **`+14` = nf (u16)** and **`+12` = bandwidth code (u8)**. Writers: initialisation at `0x10039454` (`+14 = ctx+0x98`), the handler at `0x1004f6c0` (copies a message's frequency to `+14` and directly to `ctx+0x7c`) and a TLV parser at `0x100511c8` (u16 frequency validated with `0x10065100`, which returns 0xFF if not allowed; element type 4 = bandwidth < 3) | [C] instructions / [I] meaning | |
| The TLV message is the channel configuration Linux sends when a channel is chosen (the path the low-band mod used) | [S] | |
| **(2026‑12‑08)** `SET_VT_CONFIG_INFO` TLV parser = `0x10050ff0` (called from `0x100530f0`). Tag 4: a value `< 3` is stored in `global+12` and marks "bandwidth changed"; a value `≥ 3` marks an error and **discards the whole message** | [C] | `0x10051288–0x100512f4`, exit at `0x100517bc` |
| The requested bandwidth is only applied if `ctx[1] == 0` (air unit): branch `0x100519c4` → code via `0x100375dc`/`0x100361cc` (1→5, 2→4, 3→3, 4→2 = 40/20/10/5 MHz) → `ctx+0x7e` → type 10 tuning order (`0x10038950`) | [C] instructions | |
| **(corrected 2026‑12‑14)** On the goggles (`ctx[1] != 0`) a silent tune calls `0x1004CDA8` → `0x10043600`, which sends L1 a 28-byte **type 81** message with the silence flag, `nf` and a **constant bandwidth index `4`** (20 MHz, set at `0x10043674`). The earlier attribution to `0x10050c80` → `0x10041114` (type 9) was wrong | [C] instructions / [I] meaning of the byte | explains the fixed `rate 30720 kHz, bw 4` in the `analog_tune --bw` tests; [session-2026-12-14-r7-silent-bw.md](session-2026-12-14-r7-silent-bw.md) |
| The search list uses code 3 (10 MHz) only in the other band (`0x10036198() != 1`); at 5.8 GHz always code 2 | [C] | `0x10038548` |
| Conclusion: **no tag of the silent tuning order puts the goggles at 10 MHz / 15.36 Msps**; the separate scan command `0x09/0x66` does (2026‑12‑14, [neonlightzz-comparison.md](neonlightzz-comparison.md)). For the silent tune, the only option left would be writing the R7's RAM (`DATA_WRITE_REQ`) at `ctx+0x7e` or in the `ctx+0x148` list, but `ctx` is a large structure (> 3 MB) passed on the stack, with no known static address, and the R7's RAM cannot be read live | [C] / [I] | |
| With a manual channel chosen and no Vista, the radio stops hopping 5745/5839 and stays on that channel | — | not testable: the goggles do not allow choosing a channel without the air unit linked |
| After losing the link, the radio leaves the channel within ≤ 3 s and goes back to hopping 5839/5745 | [C] | dump loop, `analog/probe/README.md` |
| The Vista, after losing the link, transmits on 5839 MHz (one of the fixed search frequencies) to find the goggles again | [I] | strong DJI-type signal at 5839 with the Vista on after losing the link due to interference |

**Warning [C]:** reading physical address `0x10420000` through `/dev/fmem` (where the R7 code was supposed to be loaded) **reboots the goggles** instantly (2026‑11‑29: uptime back to 9 s, the output file was never even created). The area is probably hardware-protected. Do not read addresses outside the regions `sdrs_log` dumps (section 6.3), which are safe. The R7's RAM (`0x10C6xxxx`) cannot be read live this way.

### 6.5.1 Looking for the AGC in the X1643 code (2026‑12‑08)

| Fact | Certainty | Evidence |
|---|---|---|
| `cp_X164a.bin` unpacked into segments: PTCM code `0x0..0x2FF80`, DDR code `0x11400000..0x11426D00`, DTCM data `0x1A00..0xE2C0`, DDR data `0x11604E40..`, SRAM `0xFAC62000` | [C] | 32-byte headers (§6.3) |
| AGC strings in DDR data: `agc can't get fine` `0x1164E42C`, `agc index out of range.` `0x1164EE58`, `DEBUG MGAP AGC` `0x1164FE88`. No address appears as-is in the code or in pointer tables: the CEVA encodes immediates spread across the instruction bits | [C] search / [I] cause | |
| The AGC state block (`0xF8004220..0x42A0`) is `.bss` (zeros in the image); there are no initial AGC parameters next to it | [C] | image ↔ live dump comparison |
| The 16-bit value `0x4238` appears 6 times in `0x1141C601..0x1141C78D` (DDR code): candidate for the AGC routine. Unconfirmed: with variable-length instructions, matches may be coincidental | [S] | |
| Attempt to deduce the encoding from the binary: 16-bit words; `0x3CA0` is almost certainly a NOP (most frequent word, in runs of 1–4); the sequence `5880 5820` followed by a NOP appears 323 times in the DDR code every 26–60 bytes, a candidate for function return (~600 functions) | [I] statistics | |
| Neither absolute addresses (`0x114xxxxx`, strings `0x1164xxxx`) nor function addresses appear as readable 16/32-bit fields: immediates are spread across bits. Without the ISA manual or CEVA's assembler the call instruction could not be identified | [C] search | |
| There is no public disassembler (Ghidra, IDA, binutils) for CEVA‑X1643; reading the routine requires first deducing the instruction encoding | [C] web search | |
| **(2026‑12‑09)** AGC gain tables located in `cp_X164a.bin`: `0x11610C74` (2.4 GHz) and **`0x11610E4C`** (5.8 GHz), entries `int16[4] = {gain_dB, lna_idx, tia_idx, pga_idx}` + `0x11611060` (6 B stride) | [C] binary | see [goggles3-references.md](goggles3-references.md) §3.1 |
| **(2026‑12‑09)** Live IQ capture descriptor in the X1643's Non‑Secure DTCM **`0xF800E4C0`** (mirrored at `+0x1820/+0x1840/+0xC0C4`): `{start_ptr, second word (varies, see [R1 descriptor tracking](#r1-descriptor-tracking-2026-12-14)), nf, gain[0..1]}`, with `start_ptr` rotating `0xFAD76780 → 0xFAD94780 → 0xFADB2780` every `1.000 ms`; IQ power per antenna at `0xF8004238..0x425C`, gains `g[0..3]` at `0xF8004268..0x4270` and NVRAM indices/pointers (`0x0B52B118/0x0B52B1D0`) at `0xF8009F10..0x9F2C` | [C] 314 hardware dumps | `analog/probe/captures/` |
| **(2026‑12‑09)** The 3 real AGC states in `SILENT_IND=1` (`RMS ≈ 4218`, `114.3` and `8.74`) contain coherent FM video + a full 40 IRE NTSC *colour burst*; there is no need to patch the AGC in the X1643 | [C] captures `slot_A/B/C.iq` | [goggles3-references.md](goggles3-references.md) §3.2 |

## 6.6 Test modes (AMT, factory) and paths to Linux (2026‑12‑02)

Motivation: a video shows other goggles (model not identifiable in the frames; **[S]** Goggles 3 with a mod) receiving analog with the internal radio, with an "ANALOG RECEIVER" panel that fixes 5880 MHz, chooses antenna A–D and adjusts gain. The V2 firmware was searched for a mode that fixes frequency/gain/antenna or outputs IQ in real time.

| Fact | Certainty | Evidence |
|---|---|---|
| `bin/amt_test_cmd` is not about the radio: it manages efuse and the RPMB key | [C] | strings `efuse_pro`, `rpmb_key_inject` |
| AMT is a **PC ↔ radio processor bridge**: `dji_hdvt_gnd` (and `dji_hg_wm150`) open `/dev/dmi_msg_amt_cmd`, forward commands arriving from the PC ("AMT forward cp command, cmdID=0x%x") and return the replies ("forward to pc") | [C] strings / [I] flow | |
| There is a factory mode on the Linux side: `SDR_AP_CMD_SDR_FACTORY_REQ`, "factory link test, fix band", "factory link test mode, reconfig sdr" | [C] strings | `dji_hdvt_gnd` |
| There is a frequency sweep request and result push: `hg_hdvt_sdr_scan freq req`, `chnl_freq_scan_stat_push` | [C] strings | `dji_hdvt_gnd` |
| On the R7: `FACTORY_MODE_REQ`, `FACTORY_MODE_SET_REQ: from %d to %d`, `RRC_FACTORY_MODE_SET`, states "to amt" / "amt to idle" and `DJI_MSG_AMT_EU_TEST_REQ` with `dl_freq`, `dl_bw`, `dl_mcs`, `ul_mcs`, `area_id`, `daa_flag` and **`forse_tx`** | [C] strings | |
| `DJI_MSG_AMT_EU_TEST_REQ` is a conformance test mode (CE) that fixes frequency and bandwidth | [I] | message fields |
| It includes forced transmission (`forse_tx`): **do not use** the transmit functions, which may emit out of compliance | [C] field / precaution | |
| The R7's `dji_amt.c` functions mostly allocate and forward messages to other tasks; the handling of RF tests would be in the X1643 (`AMT_MODE_CNF`), CEVA code with no disassembler | [C] structure / [I] split | disassembly `0x1003472c…` |
| **No trace of IQ capture or sending to Linux** in the strings of `dji_hdvt_gnd`, `dji_hg_wm150`, the R7 or the DSPs | [C] search | terms iq/capture/dump/snapshot/tone/rf_test |
| High-speed channels to Linux (`dmi_data_video`, 512 KB in 2 KB packets; `dmi_data_hs`, ion, 2 KB × 256) carry the already-compressed DJI video, on the order of tens of Mbit/s | [C] DTB / [I] throughput | |
| That throughput (≈ 6 MB/s or less) is not enough for raw IQ (≈ 123 MB/s) and only just enough for already-demodulated and decimated analog video, which would have to be produced in the radio | [I] | |

### Format of the AMT messages on the R7 (disassembly)

| Fact | Certainty | Evidence |
|---|---|---|
| AMT dispatcher at `0x10034b60`: type = u16 at `msg+26`, minus `0x602`, jump table of **12 cases (types `0x602`–`0x60D`)**; payload from `msg+32` | [C] | `sub r0, r0, #0x602; cmp r0, #12; addcc pc, pc, r0, lsl #2` |
| Replies with `0x1003432c(id, result)`, ids `0x652`, `0x655`, `0x656`, `0x657`, `0x65a`, `0x65d` | [C] instructions / [I] meaning | |
| **`0x60C` = `DJI_MSG_AMT_EU_TEST_REQ`**. Payload: 8 × u16 LE: `test`, `area_id`, `daa_flag`, `forse_tx`, `dl_mcs`, `ul_mcs`, `dl_freq` (nf), `dl_bw` | [C] | `printf` argument order at `0x10035154–0x10035194` |
| `0x60C` is only accepted if `ctx[1] == 0` and `0x1005d2c4(ctx+6) == 2`; otherwise it replies `0x652` with result 0 | [C] | `0x10035198–0x100351b0`, branch `0x10035394` |
| On the goggles `ctx[1] != 0` (they search on two frequencies, section 6.5), so **the goggles would reject `0x60C`**: the EU test mode belongs to the air unit | [I] | |
| If accepted and `test == 0`: `global+14 = dl_freq`, `global+12 = f(dl_bw) − 1`, `ctx+0x7c = dl_freq`, `dl_bw` valid 3 or 4 → `ctx+0x7e`, and it sends the tuning order (`0x10038950`); `area_id`, `forse_tx`, MCS are stored in globals | [C] | `0x1003527c–0x10035344` |
| **`0x609`**: u16 payload = nf; classifies it into band 0–5 with the table at `0x1018592c`, stores nf and band in globals and calls `0x100417e0(ctx, band)` (or `0x1003450c` if out of range). **It does not check `ctx[1]`** | [C] | `0x10034f9c–0x100350d4` |
| `0x100417e0(ctx, band)` **does not tune**: it sends a type 16 message (28 bytes) with a single datum, `1 << band` (band mask) | [C] | `0x100417e0–0x1004187c` |
| `0x609` is a factory **per-band measurement** (RSSI or occupancy): it enables the band, waits for 4 results from that band (`0x1003449c`) and replies with a 137-byte report (`0x1003450c`), after which it clears the requested band | [I] | flow of `0x1003449c`, `0x100346f0`, `0x1003450c` |
| `0x609` and `0x60C` cannot leave **the goggles** tuned to an arbitrary frequency | [I] | `0x60C` requires `ctx[1] == 0`; `0x609` only uses a band mask |
| **Other AMT types** (summary of `0x10034bf4–0x10034f9c`, `0x100350d8–0x10035150`, `0x100353a4–0x10035444`): | | |
| `0x602`: enters or leaves AMT mode (`u16 +0 == 1` → AMT state via `0x1005cc6c(3)` / `0x1005d2d4(ctx, 6)`); depending on `u16 +2`, calls `0x10034260` or `0x10033fd8` with `u16 +4`, `u16 +6`; replies `0x652` | [C] instructions / [I] meaning | |
| `0x603`, `0x604`: build and send internal messages (`0x1003488c`, `0x10034930`) | [C] | |
| **`0x605`**: passes the payload's 12 bytes to `0x1005cd8c`, which sends them to the physical layer as an **internal type 24 message** (36 bytes); the log prints `u16 +2` and `u16 +4`; replies `0x655`. **It does not check `ctx[1]`** | [C] | `0x10034dd8–0x10034e10`, `0x1005cd8c` |
| `0x606`: stores two u32 from the payload at `ctx+100/104/112` (`ctx+0x70` is the hop list seed) and calls `0x10039e80`, `0x10039e70`, `0x10041290` | [C] / [S] pairing identifiers | |
| **`0x607`**: payload `u8 channel`, `u8 band` (channel ≤ 13 if band 0, ≤ 28 if band 1); cancels timers and calls `0x1005ce40(ctx, band, channel)`: `nf = base[band] + channel × step[band]`, `ctx+0x7c = nf`, `ctx+0x7e = bw(band+1)`. On the air unit it tunes directly; **on the goggles** it waits 2 s and sends the type 24 message with `{0, nf, bw, 0x7FFF, 1, 0x7FFF}`. It does not reject on the goggles | [C] | `0x10034ea8–0x10034f20`, `0x1005ce40–0x1005cfd8` |
| Payload format of `0x605` = 6 × u16 `{unused, nf, bw_index, unused, unused, gain}`; `0x607` builds `{0, nf, bw, 0x7FFF, 1, 0x7FFF}` on the goggles, where the last `0x7FFF` leaves the gain as it is | [C] | X1643 handler `0x1140B4A6` (2026‑12‑28) |
| Initial values of `base`/`step` (`0x10185900`): `911, 906` / `20, 10`; they do not fit a 5.8 GHz nf. Nearby there are lists that look like channels: `2081…2361` (step 40), `1009…1064`, `2545, 2652, 2601, 2641, 2561` | [C] values / [?] meaning | maybe overwritten at run time |
| `0x608`: status query (`0x1005d314`, `0x100343e8`) | [I] | |
| `0x60A`/`0x60B`/`0x60D`: internal calls and factory mode changes (`0x60D` with values 16, 17, 8, 0 → `0x1005d608` / `0x1005d584`) | [C] instructions / [I] meaning | |
| **(2026‑12‑28)** The X1643 stores `nf`, bandwidth and gain from the type 24 message. It does not read the fields `0x7FFF` and `1`, writes no transmit field and leaves the silence mark as it is. Not tried on the goggles: [to-try-on-goggles.md](to-try-on-goggles.md#setting-the-gain-ourselves) | [C] instructions / [I] stays silent after a silent tune | `0x1140B4A6` |
| **`0x605` (or `0x607`) was the best candidate for fixing the goggles' receive frequency** | [S] | Testing it would require sending AMT commands to the radio (enter with `0x602`, then `0x605`) and checking with the RF registers. Nothing was sent. It would first have to be ensured that it does not enable transmission. *(Superseded by `SILENT_IND=1` tuning, §6.3; AMT commands are kept out of the code.)* |
| Band table `0x1018592c` (entries start, step, count, end): 2.4 GHz nf 1001–1083; 5 GHz nf 2084–2183, 2184–2283, … up to 2738 | [C] values | |
| At 2.4 GHz nf = MHz − 1400 (1001–1083 → 2401–2483 MHz); at 5 GHz nf = MHz − 3186 (2084–2738 → 5270–5924 MHz) | [I] 2.4 GHz / [C] 5 GHz | |
| **AMT frame on Linux** (`dji_hdvt_gnd`, Thumb): the message arriving from the PC carries an AMT header at `+20`: u16 magic = **`0x4D54`** ("TM"), u16 `amt_id`, u32 `payload_len`, then the payload | [C] | `0xa352–0xa3f0`: `ldrh r2,[r1,#20]; cmp r2,#0x4D54`; `ldrh r0,[r5,#22]`; `ldr [r5,#24]` |
| If `amt_id − 0x600 ≤ 79` (**`0x600`–`0x64F`**), it is forwarded **as-is** to the radio processor: `write(fd_dmi_msg_amt_cmd, header, payload_len + 8)` | [C] | `0xa3f0–0xa402` → `0x33460`, `write@plt` at `0x3359a` |
| The other `amt_id`s are handled by Linux (`DJI_AP_AMT_STATE_REQ`, `DJI_AP_GET_BOARD_ID_REQ`, `DJI_AP_GET_VERSION_REQ`, …) | [C] strings / [I] split | branch `0xa460` with `tbh` |
| The forwarded `amt_id`s are the same types the R7 dispatches (`0x602`–`0x60D`); on the R7 the type appears at `msg+26` and the payload at `msg+32` (ICC header in front) | [I] | matching numbering |

### What `0x602` does

Read in `cp_RTOSa.bin` (V01.07) on 2026-12-28; never sent. It switches the radio's program into and out of its factory state (state 6).

| Fact | Certainty | Evidence |
|---|---|---|
| Payload, u16 each: `+0` 1 = enter, anything else = leave; `+2` 1 = also set the link up again; `+4`, `+6` two values that go into the configuration | [C] instructions / [I] meaning | `0x10034bf8`-`0x10034cd8` |
| Entering: the state becomes 6 ("to amt") and the physical layer gets a **whole new configuration** (message type 1, 180 bytes). With `+2` = 1 the link's counters are cleared too, and the answer `0x652` comes only once the physical layer has replied | [C] | `0x1005d2d4(6)`, `0x10033fd8`, `0x10034260`, `0x10056684` |
| Leaving works only from state 6: state 0 ("amt to idle"), and the normal configuration is sent again | [C] | `0x10034cec`-`0x10034d58`, `0x100366a4` |
| All these commands are ignored in states 4 and 5; none but `0x60C` was seen to ask for state 6 first. So `0x605` does not need `0x602` | [C] for the dispatcher / [I] that it works | `0x10034b84`-`0x10034ba8` |
| Every one of these commands, `0x605` too, sets a mark that is only read in state 6, to delay that answer. Outside it, no effect | [C] for the direct reads found | `0x10034b80`, `0x10056684`-`0x100566b4` |
| Whether the new configuration ends our silent tuning, and whether the factory state transmits | [?] | not followed into the X1643 |

What the factory state changes in the radio's program (the R7), read the same day:

| Fact | Certainty | Evidence |
|---|---|---|
| Eight routines return at once in state 6. One of them otherwise moves the link from state 2 to 3 | [C] | `0x10043aa0`, `0x10049bf8`, `0x10049d20`, `0x10049ed8`, `0x1004a014`, `0x1004a150`, `0x1004a20c`, `0x1004a890` |
| They look after the normal link, so the factory state keeps DJI's own logic from acting on the radio | [I] | the link states they test and set |
| Our silent tuning (`0x1004cda8`, `0x10043600`) does not set state 6: it sends the silence flag and one frequency | [C] | no change of state in those two routines |
| Entering is not an order to transmit, but no promise of silence either: a test command of the same group, `0x60C`, has a field for forced transmission | [C] field / [I] the goggles would refuse it | see the table above |

We do not need it: the silent tuning already gives one frequency and asks for silence, and the search is parked on the DSP. Think of it again only if
`0x605` does not work outside the factory state, or if DJI's logic ever takes the channel away in flight. Before that, find out whether it keeps the silence mark.

So it is of no use for the gain, and it could undo the silent tuning: it stays out of the code.

**Balance [I]:**

- V2 has stock mechanisms to **fix frequency and bandwidth** (EU test mode, factory mode). They would serve to keep the radio still on the VTX's frequency during captures like those of 6.4.
- **None outputs IQ or analog video in real time** to Linux. Receiving analog on V2 with the internal radio still requires custom code in the radio (DSP) that demodulates and delivers the video. *(Later superseded: a Linux kernel module reads the IQ ring directly, see [analog-status.md](analog-status.md) §2c.)*
- What the reference video does cannot be carried over without knowing how that platform does it **[?]**.

## 7. Analog receiver prototype

In the [`analog/`](../analog/README.md) folder: FM demodulator + composite video decoder in integer C, designed for a CEVA DSP.

- **[C] (measured on the Mac)** It works with a synthetic signal: PSNR 29–38 dB, including C/N 15 dB.
- **[?]** Integration with the chip was unresolved at the time: IQ input, tuning, picture output through the R7, boot and toolchain.

Details in `analog/README.md`.

## 8. Pending

- [ ] Disassemble `dji_hlc_x1643_intf.c` (R7, ARM) to get the format of the R7 → X1643 messages (frequency, bandwidth, MCS).
- [x] Locate the AGC table (`cp_X164a.bin` `0x11610C74` / `0x11610E4C`, §2.3 and §6.5.1).
- [x] Interpret the base structure of `RFNV` (`int8` tables with sentinel `0x9c = -100`, §2.3).
- [ ] Identify the RF transceiver.
- [ ] Confirm whether the RX decoder is also in the BRP.
- [ ] Repeat with the O3 (`d`) and FPV (no letter) images.
- [ ] Measure the DFE filter width and the ADC sample rate (does an FM video channel fit in 20/40 MHz mode?).
- [ ] See what memory `DUMP_MEM_REQ` can read and where it can be invoked from.
- [x] Dump the DSP memories with `analog/probe/iq_probe.sh` while the radio receives and locate the IQ buffer (`0xFAD76780`, section 6.4).
- [x] Measure the IQ buffer's sample rate with an analog VTX: 30.70 MHz if NTSC, consistent with 30.72 Msps (6.4).
- [x] Look at the IQ buffer with an active link (no time-domain IQ with a link, 6.4).
- [ ] Find out where the buffer ends and which frequency the radio tunes during the search.
- [ ] Check whether `dmi_display_tx` lets Linux send images to the screens.
- [x] Format of `DJI_MSG_AMT_EU_TEST_REQ` (type `0x60C`, 8 × u16; the goggles would reject it) and of `0x609` (nf → band), section 6.6.
- [x] `0x100417e0` (does not tune: band mask) and Linux's AMT frame (magic `0x4D54`, `amt_id` `0x600`–`0x64F` forwarded to the radio processor), section 6.6.
- [x] Review the remaining AMT types: candidates `0x605`/`0x607` (internal type 24 message with nf and bandwidth, applicable to the goggles), section 6.6.
- [x] Whether the type 24 message implies transmission: its handler writes no transmit field (section 6.6). Not measured on the goggles. Never use `forse_tx`.
- [ ] Identify which connector pins carry the ADV7280's AV input on the Goggles V2.

### R1 descriptor tracking, 2026-12-14

NTSC VTX on R1, LO at +1 MHz.

- **[C]** 3,000 reads of the two words at `0xF800E4C0`. In 2,936 the second word was the first plus
  `0x5A000`, for all three known slot starts; in 48 the first word was `0x0000FFFF`. The second
  word varies, so the earlier reading of it as a fixed end pointer was wrong.
- **[C]** A second IQ header sits at `0xFADD0780`. Over 3,000 observations in 1.037 s it changed
  299 times, 270 of them in the same interval as the first ring header. In 24 pauses (median
  3.369 ms) it stayed still, like the known headers; in 13 of them the descriptor's first word
  moved on to the next slot.
- **[C]** 100 pairs of 512 IQ samples from `0xFAD76780` and `0xFADD0780`: the median normalised
  complex correlation was 0.934, and 0.043 when one series was shifted by one capture.
- **[I]** Both areas hold closely related views of the same signal, so this may be a second
  receive branch. **[?]** Whether they are two antennas, and what happens during the pauses.
- **[C]** Offline trial: combining the two branches after phase alignment (91 of 100 pairs with
  coherence above 0.8) lowered the median change between consecutive phase steps from 0.183 to
  0.139 rad. **[?]** Effect on the picture and CPU cost. Each window lasts ~16.7 µs, less than one
  video line.
