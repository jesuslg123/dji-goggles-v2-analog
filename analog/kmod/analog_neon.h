/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_neon.h: Single-pass zero-spill ARMv7 SIMD32 FM demodulator for the 30.72 Msps IQ ring.
 */
#ifndef ANALOG_NEON_H
#define ANALOG_NEON_H

#include <stdint.h>

#ifndef FM_DECIM
#define FM_DECIM 3U /* 30.72 / 3 = 10.24 Msps (4 = 7.68 Msps) */
#endif
#define FM_CHUNK_OUT 64U
#define FM_CHUNK_RAW (FM_CHUNK_OUT * FM_DECIM)

/* Sentinel pread64 offset on /dev/analog_fm returning uint32_t sample_rate_hz (e.g. 10240000). */
#define ANALOG_FM_INFO_OFFSET 0x7FFF0000LL

#define FM_DEAD_ON  1100U
#define FM_DEAD_OFF 1900U

struct fm_neon_state {
    uint32_t prev_w;
    uint32_t prev_zf;
    int32_t px, py;     /* 1-tap polyphase overlap for [1,2,2,1] (D=3) or [1,2,2,2,1] (D=4) */
    int32_t prev_sh;
    uint32_t dead;
    uint32_t n_dead;
    int16_t last_ang;
    int16_t dsp_s0;
    int16_t dsp_s1;
    int16_t dsp_init;
};

void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset);

#endif
