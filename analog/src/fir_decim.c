/* SPDX-License-Identifier: GPL-2.0-only */
#include "fir_decim.h"

#include "fir_taps_default.h"

int fir_decim_init(fir_decim_t *f, const int16_t *taps, int ntaps, int decim)
{
    int i;

    if (!taps) {
        taps = fir_taps_default;
        ntaps = FIR_TAPS_DEFAULT_N;
    }
    if (ntaps < 1 || ntaps > FIR_MAX_TAPS || decim < 1)
        return -1;

    f->taps = taps;
    f->ntaps = ntaps;
    f->decim = decim;
    f->phase = 0;
    f->pos = 0;
    f->symmetric = 1;
    for (i = 0; i < ntaps / 2; i++)
        if (taps[i] != taps[ntaps - 1 - i])
            f->symmetric = 0;
    for (i = 0; i < 2 * FIR_MAX_TAPS; i++)
        f->hist[i] = 0;
    return 0;
}

int fir_decim_process(fir_decim_t *f, const int16_t *in, int n, int16_t *out)
{
    const int nt = f->ntaps;
    int produced = 0;
    int k, j;

    for (k = 0; k < n; k++) {
        /* Store each sample twice so hist[pos .. pos+nt-1] is always contiguous. */
        f->hist[f->pos] = in[k];
        f->hist[f->pos + nt] = in[k];
        if (++f->pos == nt)
            f->pos = 0;

        if (f->phase == 0) {
            /* Oldest sample is at hist[pos]. This is a correlation; equal to the convolution for symmetric taps. */
            const int16_t *h = &f->hist[f->pos];
            int32_t acc = 1 << 14; /* rounding */
            if (f->symmetric) {
                /* Pair samples with equal taps first: nt/2 (+1) MACs instead of nt. */
                for (j = 0; j < nt / 2; j++)
                    acc += ((int32_t)h[j] + h[nt - 1 - j]) * f->taps[j];
                if (nt & 1)
                    acc += (int32_t)h[nt / 2] * f->taps[nt / 2];
            } else {
                for (j = 0; j < nt; j++)
                    acc += (int32_t)h[j] * f->taps[j];
            }
            acc >>= 15;
            if (acc > 32767)
                acc = 32767;
            else if (acc < -32768)
                acc = -32768;
            out[produced++] = (int16_t)acc;
            f->phase = f->decim;
        }
        f->phase--;
    }
    return produced;
}
