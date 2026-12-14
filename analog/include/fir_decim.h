/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FIR_DECIM_H
#define FIR_DECIM_H

#include <stdint.h>

#define FIR_MAX_TAPS 64

/* Real Q15 FIR low-pass with integer decimation (only the kept outputs are computed). */
typedef struct {
    const int16_t *taps;
    int ntaps;
    int decim;
    int symmetric;                  /* taps[j] == taps[ntaps-1-j]: fold to halve the MACs */
    int phase;                      /* input samples until the next output */
    int pos;                        /* write index into hist */
    int16_t hist[2 * FIR_MAX_TAPS]; /* doubled ring so the dot product never wraps */
} fir_decim_t;

/* taps == NULL selects the default table (fs 30.72 MHz, fc 5 MHz, 47 taps). */
int fir_decim_init(fir_decim_t *f, const int16_t *taps, int ntaps, int decim);

/* Returns the number of output samples written to out (about n / decim). */
int fir_decim_process(fir_decim_t *f, const int16_t *in, int n, int16_t *out);

#endif
