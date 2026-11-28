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
