/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_fm_bridge.h: Compact, integer-only, zero-dependency FM demodulator & /4 decimator
 * (30.72 Msps Q15 IQ -> 7.68 Msps int8 baseband video, 123 MB/s -> 7.68 MB/s).
 *
 * Designed to run on a bare-metal ARMv7-R core (arm-none-eabi-gcc) or DSP with no FPU,
 * no libm, and no heap allocation, writing directly into video_ring_t at 0x0B6DA000.
 */
#ifndef R7_FM_BRIDGE_H
#define R7_FM_BRIDGE_H

#include <stdint.h>

#include "fm_demod.h"

#define R7_BRIDGE_BLOCK_MAX 1024 /* max input complex samples per r7_bridge_process() call */

typedef struct {
    uint32_t nco_phase;
    uint32_t nco_step;
    int16_t iq_hist_i[6];
    int16_t iq_hist_q[6];
    int iq_phase;
    int16_t vid_prev;
    int vid_phase;
    fm_demod_t fm;
    int16_t scratch_iq[R7_BRIDGE_BLOCK_MAX];     /* up to R7_BRIDGE_BLOCK_MAX/2 complex samples */
    int16_t scratch_fm[R7_BRIDGE_BLOCK_MAX / 2]; /* 15.36 Msps FM output */
    int8_t scratch_out[R7_BRIDGE_BLOCK_MAX / 4]; /* 7.68 Msps int8 video output */
} r7_fm_bridge_t;

void r7_bridge_init(r7_fm_bridge_t *b, int32_t fs_in_hz, int32_t ddc_shift_hz, int invert);

/*
 * Process `n` interleaved Q15 IQ samples (n <= R7_BRIDGE_BLOCK_MAX, ideally a multiple of 4).
 * Writes ~n/4 int8 baseband samples to `out_i8` and returns the number of output samples.
 */
int r7_bridge_process(r7_fm_bridge_t *b, const int16_t *iq, int n, int8_t *out_i8);

/*
 * Convenience helper: process `n` IQ samples and push directly into a video_ring_t at `ring_base`.
 */
int r7_bridge_process_to_ring(r7_fm_bridge_t *b, const int16_t *iq, int n, void *ring_base);

#endif /* R7_FM_BRIDGE_H */
