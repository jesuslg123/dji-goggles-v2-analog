/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_neon.h: NEON FM demodulator shared between analog_dma.c (soft-float kernel TU) and
 * analog_neon.c (compiled with -mfpu=neon-vfpv4, only ever executed between kernel_neon_begin() and
 * kernel_neon_end()).
 */
#ifndef ANALOG_NEON_H
#define ANALOG_NEON_H

#include <stdint.h>

#ifndef FM_DECIM
#define FM_DECIM 3U /* 30.72 / 3 = 10.24 Msps */
#endif
#define FM_FIR_LEN 12U                       /* low-pass taps at 30.72 Msps (must be a multiple of FM_DECIM) */
#define FM_HIST (FM_FIR_LEN - FM_DECIM)      /* products carried over between calls */
#define FM_CHUNK_OUT 64U                     /* outputs per NEON chunk */
#define FM_CHUNK_RAW (FM_CHUNK_OUT * FM_DECIM)

/*
 * Dead-carrier detector: env tracks the mean |Re| + |Im| of the filtered conj-product vectors over ~16
 * outputs (one update per 4 outputs). It scales with IQ amplitude squared: the X1643 dead-LNA state
 * (IQ RMS ~3, pure noise) sits at env ~6, the lowest gain step that still carries video (IQ RMS ~8)
 * at ~80. Hysteresis keeps the decision from chattering, so a dropout becomes ONE contiguous gap run
 * instead of hundreds of 1-sample holes.
 */
#define FM_DEAD_ON  32.0f /* env below this: carrier dead */
#define FM_DEAD_OFF 48.0f /* env above this: carrier back */

struct fm_neon_state {
    float hx[FM_HIST]; /* last conj-product vectors (real / imaginary) of the previous call */
    float hy[FM_HIST];
    float env;         /* dead-carrier envelope (see above) */
    uint32_t dead;     /* current dead/alive decision */
    uint32_t n_dead;   /* running count of samples written as dead (caller may read and clear) */
    uint32_t prev_raw; /* last raw IQ word (I = low 16 bits, Q = high 16 bits) */
};

/*
 * Demodulate `nchunks` chunks (FM_CHUNK_RAW raw IQ words -> FM_CHUNK_OUT int16 samples each).
 * out = atan2(Im, Re) of the FIR-filtered conj-product vectors in Q14 (pi == 16384); stretches where
 * the carrier is dead are written as -32768 (CVBS_GAP_SAMPLE).
 * reset != 0 starts a new continuous stream at iq[0] (zero filter history, fresh envelope); `st` needs
 * no initialisation before the first reset call.
 *
 * This is the ONLY entry point of analog_neon.o: it uses NEON/VFP everywhere (including the reset), so
 * it must only ever be called between kernel_neon_begin() and kernel_neon_end().
 */
void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset);

#endif
