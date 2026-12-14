/* SPDX-License-Identifier: GPL-2.0-only */
#include "fm_demod.h"

/* round(atan(2^-i) / pi * 32768) */
static const int16_t cordic_atan_q15[15] = {
    8192, 4836, 2555, 1297, 651, 326, 163, 81, 41, 20, 10, 5, 3, 1, 1,
};

int16_t cordic_atan2_q15(int32_t y, int32_t x)
{
    int32_t angle = 0;
    int i;

    if (x == 0 && y == 0)
        return 0;

    /* Rotate into the right half-plane. */
    if (x < 0) {
        x = -x;
        y = -y;
        angle = (y > 0) ? -32768 : 32768; /* y already negated: original y < 0 -> -pi */
    }

    /* Vectoring mode: drive y to zero, accumulate the rotation. */
    for (i = 0; i < 15; i++) {
        int32_t xs = x >> i;
        int32_t ys = y >> i;
        if (y > 0) {
            x += ys;
            y -= xs;
            angle += cordic_atan_q15[i];
        } else {
            x -= ys;
            y += xs;
            angle -= cordic_atan_q15[i];
        }
    }

    /* Wrap to [-32768, 32767]; +pi and -pi are the same angle. */
    return (int16_t)(uint16_t)(uint32_t)angle;
}

void fm_demod_init(fm_demod_t *d, int invert)
{
    d->prev_i = 0;
    d->prev_q = 0;
    d->invert = invert;
}

void fm_demod_process(fm_demod_t *d, const int16_t *iq, int16_t *out, int n)
{
    int32_t pi_ = d->prev_i;
    int32_t pq = d->prev_q;
    int k;

    for (k = 0; k < n; k++) {
        int32_t i = iq[2 * k];
        int32_t q = iq[2 * k + 1];
        /*
         * z * conj(prev) = (i*pi + q*pq) + j(q*pi - i*pq).
         * Each product is < 2^30; >>2 keeps |re|,|im| < 2^29 so the CORDIC
         * gain (1.647) cannot overflow int32.
         */
        int32_t re = ((i * pi_) >> 2) + ((q * pq) >> 2);
        int32_t im = ((q * pi_) >> 2) - ((i * pq) >> 2);
        int16_t a = cordic_atan2_q15(im, re);
        out[k] = d->invert ? (int16_t)-a : a;
        pi_ = i;
        pq = q;
    }

    d->prev_i = (int16_t)pi_;
    d->prev_q = (int16_t)pq;
}

/* ---- Division-free, loop-free discriminator (default) ------------------------------ */

#include "fm_tables.h"

#if defined(__GNUC__) || defined(__clang__)
#define FM_CLZ32(x) __builtin_clz(x)
#else
static int fm_clz32_soft(uint32_t x)
{
    int n = 0;
    while (!(x & 0x80000000u)) {
        x <<= 1;
        n++;
    }
    return n;
}
#define FM_CLZ32(x) fm_clz32_soft(x)
#endif

/*
 * atan2(y, x) in Q15 (32768 == pi) without loops or division:
 *   t = min(|x|,|y|) / max(|x|,|y|) via a 256-entry reciprocal table on the normalised max,
 *   atan(t) via a 257-entry table with linear interpolation, then octant/quadrant fix-up.
 * Max error 9 LSB = 0.05 deg (test_fast_atan2). |x|, |y| must be < 2^31.
 */
int16_t fast_atan2_q15(int32_t y, int32_t x)
{
    uint32_t ax = (uint32_t)(x < 0 ? -x : x);
    uint32_t ay = (uint32_t)(y < 0 ? -y : y);
    uint32_t mx = ax > ay ? ax : ay;
    uint32_t mn = ax > ay ? ay : ax;
    int32_t a, t, i, s;
    uint32_t v, w;

    if (mx == 0)
        return 0;

    /* Normalise mx into [2^14, 2^15) and shift mn by the same amount. */
    s = (31 - FM_CLZ32(mx)) - 14;
    if (s >= 0) {
        v = mx >> s;
        w = mn >> s;
    } else {
        v = mx << -s;
        w = mn << -s;
    }
    t = (int32_t)((w * fm_recip_q14[(v >> 6) - 256]) >> 14); /* Q15, 0..~32768 */

    if (t >= 32768) {
        a = 8192; /* atan(1) */
    } else {
        i = t >> 7;
        a = fm_atan_q15[i] + (((fm_atan_q15[i + 1] - fm_atan_q15[i]) * (t & 127)) >> 7);
    }
    if (ay > ax)
        a = 16384 - a; /* pi/2 - atan(x/y) */
    if (x < 0)
        a = 32768 - a;
    if (y < 0)
        a = -a;
    return (int16_t)(uint16_t)(uint32_t)a;
}

void fm_demod_process_fast(fm_demod_t *d, const int16_t *iq, int16_t *out, int n)
{
    int32_t pi_ = d->prev_i;
    int32_t pq = d->prev_q;
    int k;

    for (k = 0; k < n; k++) {
        int32_t i = iq[2 * k];
        int32_t q = iq[2 * k + 1];
        int32_t re = ((i * pi_) >> 2) + ((q * pq) >> 2);
        int32_t im = ((q * pi_) >> 2) - ((i * pq) >> 2);
        int16_t a = fast_atan2_q15(im, re);
        out[k] = d->invert ? (int16_t)-a : a;
        pi_ = i;
        pq = q;
    }

    d->prev_i = (int16_t)pi_;
    d->prev_q = (int16_t)pq;
}
