/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FM_DEMOD_H
#define FM_DEMOD_H

#include <stdint.h>

/*
 * Quadrature FM discriminator: out[n] = arg(z[n] * conj(z[n-1])).
 * Output is the phase step in Q15 where 32768 == pi, so it is proportional to
 * the instantaneous frequency: f = out * fs / 65536.
 * The angle is computed with an integer CORDIC (no division, no tables beyond 15 words).
 */
typedef struct {
    int16_t prev_i;
    int16_t prev_q;
    int invert;
} fm_demod_t;

void fm_demod_init(fm_demod_t *d, int invert);
/* Reference discriminator (15-iteration CORDIC). */
void fm_demod_process(fm_demod_t *d, const int16_t *iq, int16_t *out, int n);
/* Default: table-based atan2, no loops or division; max error 0.05 deg (see test). */
void fm_demod_process_fast(fm_demod_t *d, const int16_t *iq, int16_t *out, int n);

/* atan2(y, x) in Q15 (32768 == pi). Exposed for tests. */
int16_t cordic_atan2_q15(int32_t y, int32_t x);
int16_t fast_atan2_q15(int32_t y, int32_t x);

#endif
