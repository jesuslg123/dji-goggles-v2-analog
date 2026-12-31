/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Hardware abstraction for running analog_rx on a Pigeon (Goggles V2) CEVA DSP.
 *
 * The signal processing in src/ is hardware-independent and tested on the host.
 * This header lists what the DSP firmware needs from the chip. Each item says
 * what is known and how sure we are:
 *   [C] confirmed in the firmware image (offsets refer to docs/radio-rx-chain.md)
 *   [I] inferred from strings / names, not disassembled
 *   [S] assumption
 *   [?] unknown: must be found before this can run on hardware
 *
 * Known facts that frame the problem:
 *   [C] DIY-mode DSP images and load addresses (cp_*.ini): X1643 0x13000000,
 *       XC4500_0 0x14000000, XC4500_1 0x15000000; R7 RTOS 0x10420000.
 *   [C] The stock X1643 owns the RF driver (PLL/synth, RC cal, AGC, Rx DFE config).
 *   [C] Frequency is passed as nf = MHz - 3186 (verified on hardware: DlFreq 2398 = 5584 MHz).
 *   [C] Cores talk through ICC ring buffers ("ICC MSG RING BUF ADDR INVALID" in every DSP image).
 *   [C] Each XC4500 expects a config message from the CPU at start ("DSP[%d] recv cpu cfg msg").
 *   [I] The display (LCDC/MIPI) is driven by the R7, not by any DSP.
 *   [?] Everything below marked [?].
 */
#ifndef PIGEON_HAL_H
#define PIGEON_HAL_H

#include <stdint.h>

/*
 * IQ input.
 *   [I] The Rx DFE delivers complex baseband per antenna path into DSP-visible memory.
 *   [S] 16-bit I/Q, 30.72 Msps in 20 MHz mode (LTE numerology).
 *   [?] Buffer address, layout (interleaved? per path?), bit width, DMA/interrupt that
 *       signals a full block, and the real sample rate.
 *   FOUND on hardware (2026-11-29, probe/README.md):
 *   [C] live IQ buffer at physical 0xFAD76780 (AP view), at least 301184 bytes up to
 *       0xFADC0000; interleaved I,Q int16 LE; channel-filtered (flat over 62 % of fs,
 *       -56 dB stopband) with a DC notch -> Rx DFE output, not raw ADC [I].
 *   [I] fs = 30.72 Msps: an analog NTSC VTX capture gives a 1951.2-sample line period
 *       = 30.70 MHz (+/-0.15 %). [S] sync shows as high frequency (invert or I/Q swap).
 *   [?] true end, ring/block structure, address
 *       as seen from the DSP, the "block ready" event.
 *   [C] Memory map from the Linux device tree (normal.img DTB2 "WM170 GLASS V2"):
 *       modem DDR 0x08000000-0x13F00000 and 0x1B700000-0x3D000000 (no-map),
 *       modem registers top_sys 0x60000000 (8 MB), shared SRAM top_share 0xFFFC1000.
 * Must block until the next block is ready and return a pointer to n interleaved
 * Q15 I/Q pairs from one antenna path.
 */
int hal_iq_next_block(const int16_t **iq, int *n);

/*
 * RF tuning.
 *   [C] The stock X1643 sets the synthesizer from nf ("synt freq set value err",
 *       "input nf err") and loads RF calibration from RFNV ("RF_NVRAM LOAD ERR").
 *   [C] RF config records in the 0xF8000000 region (probe/rfcfg.py): nf, bw index,
 *       30720/61440 kHz, 4 x gain index. Searching, the stock radio hops 5745/5839 MHz.
 *   [?] Register interface (SPI/I2C commands, timing via the TPU), or whether the stock
 *       X1643 can be kept running to tune and run AGC while another core demodulates.
 */
int hal_rf_tune(uint16_t nf);

/*
 * Gain control.
 *   [C] AGC is a software loop in the stock X1643 with an indexed gain table.
 *   [S] A fixed gain may be enough for a first test at short range; the CVBS decoder
 *       tolerates any amplitude as long as the ADC does not clip.
 *   [?] Gain table location and how to set an index.
 */
int hal_rf_set_gain_index(int index);

/*
 * Picture output.
 *   [I] Only the R7 can put pixels on the panels (LCDC). A DSP can at best hand a
 *       frame over through shared memory + an ICC message.
 *   [?] ICC channel/message format, a shared-memory region both sides can use, and
 *       R7-side code to display it (the R7 RTOS is signed as well).
 *   [C] The device tree declares AP<->R7 display channels: "dmi_display_tx"
 *       (ICC ap0-ap1-8.0) and "dmi_display_rx" (ap1-ap0-8.0), type "high speed raw type2".
 *   [C] Linux already has a frame-push API to the display service on the R7:
 *       libduml_hal.so duss_hal_display_{open,aquire_plane,plane_src_set,push_frame,
 *       register_frame_cycle_callback,...} + duss_hal_attach_ion_mem, carried over the
 *       dmi_display_tx/rx ICC channels ("DISPSRVE: fail to push frame vop %d, plane %d").
 *   [C] bin/test_disp uses it to stream frames from a file to a plane
 *       ("datapath: %s, plane_id: %d, pixfmt: %d, w: %d, h: %d"), with YUV420/422 and ARGB
 *       patterns and ion frame buffers.
 *   [C] Hardware test 2026-12-02: /dev/dmi_display_tx is held exclusively by the GUI
 *       (dji_gls_wm150_original). With the GUI stopped (setprop dji.glasses_wm150_service 0),
 *       test_disp opens the display, acquires the video plane and registers the frame-cycle
 *       callback, but panel_set_power fails and push_frame returns -1001 / blocks; the
 *       panels keep showing the last GUI frame (frozen), no test colour appears.
 *       Video plane 1440x1520; pixfmt enum: 0 YUV8 SP420 (NV12), 1 YUV10 SP420, 2 YUV8 SP422,
 *       3 YUV10 SP422, 4 YUV8 P444, 5 YUV10 P444, 6 RGBA8888, 7 RGB101010, 8 RAW8, 9 RGB8888,
 *       10 BGR888_I32, 11 ABGR8_I32.
 *   [C] Working output path (view/analog_view.c, msp-osd method): code loaded inside
 *       dji_gls_wm150 interposes duss_hal_mem_alloc / duss_hal_display_aquire_plane to get the
 *       GUI's ion + display handles, acquires plane 6 (mode 6 on V2), 2 ion buffers of
 *       1440x810 RGBA (pixfmt 20012, bytes B,G,R,~A), push_frame once, then update in place.
 *       Verified on hardware 2026-12-02 (receiver test card visible).
 *   [C] Plane accepts NV12 (pixfmt 2) 720x576 stride 768 unscaled; luma-only 40000 rejected.
 *   [C] Linux can mmap modem DDR read-only via /dev/mem (~54 MB/s memcpy).
 *   [S] Handoff design: radio writes luma frames + header (magic, seq) into its own DDR ring;
 *       Linux mod maps it, copies the newest frame into the displayed NV12 Y plane.
 *   [?] Which modem-DDR address the custom radio firmware will use for that ring.
 */
int hal_frame_out(const uint8_t *luma, int width, int height);

/* Debug output, e.g. into the DDR log areas the stock firmware uses
 *   [C] (SYS_DDR_LOG_X1643_DL_BASE / SYS_DDR_LOG_XC4500_0_UL_BASE in RTOSa).
 *   [?] Their addresses and format. */
void hal_log(const char *msg);

/* Decoder counters and a liveness tick for the Linux side (see include/frame_mailbox.h). */
void hal_report(uint32_t lines_rendered, uint32_t coasted_lines, uint32_t relocks, uint32_t lock_losses);
void hal_heartbeat(void);

#endif
