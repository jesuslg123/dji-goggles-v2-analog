/* SPDX-License-Identifier: GPL-2.0-only */
/* Host arithmetic model for Watch /4. No CEVA intrinsics or timing assumptions. */
#ifndef XC4500_IQ_H
#define XC4500_IQ_H
#include <stdint.h>

#if defined(FM_XC_MODEL) && (FM_RAW_PER_OUT != 4U || FM_CHUNK_OUT % 4U)
#error "XC4500 model requires Watch /4 and groups of four outputs"
#endif

/* Eight conjugate products include a ninth, carried input. Scaling both
 * operands by 128 converts >>16 into >>2. One more shift matches >>3.
 * Exclude -256 too, since (-32768,-32768) squared wraps at +2^31. */
static inline int xc_can_scale(const int16_t *i, const int16_t *q)
{
    unsigned j;
    for (j = 0; j < 9; ++j)
        if (i[j] < -255 || i[j] > 255 || q[j] < -255 || q[j] > 255)
            return 0;
    return 1;
}

static inline void xc_products(const int16_t *i, const int16_t *q,
                               int32_t *x, int32_t *y, unsigned lanes, int scale)
{
    unsigned j;
    for (j = 0; j < lanes; ++j) {
        int32_t a = i[j+1] * scale, b = q[j+1] * scale;
        int32_t c = i[j] * scale, d = q[j] * scale;
        int32_t re = (int32_t)((uint32_t)(a*c) + (uint32_t)(b*d));
        int32_t im = b*c - a*d;
        if (lanes == 8) {
            re = (int16_t)(re >> 16);
            im = (int16_t)(im >> 16);
            x[j] = scale == 128 ? re >> 1 : re * 8192;
            y[j] = scale == 128 ? im >> 1 : im * 8192;
        } else {
            x[j] = re >> 3;
            y[j] = im >> 3;
        }
    }
}

static inline void xc_filter8(const uint32_t *s, uint32_t *prev,
                             int32_t *px, int32_t *py, int32_t *fx, int32_t *fy)
{
    int16_t i[9], q[9];
    int32_t x[9], y[9];
    unsigned j;
    i[0] = (int16_t)*prev;
    q[0] = (int16_t)(*prev >> 16);
    x[0] = *px;
    y[0] = *py;
    for (j = 0; j < 8; ++j) {
        uint32_t a = s[2*j], b = s[2*j+1];
        i[j+1] = (int16_t)(((int16_t)a + (int16_t)b) >> 1);
        q[j+1] = (int16_t)(((int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1);
    }
#ifdef FM_XC_NARROW
    /* Deliberately lossy control, restore nominal magnitude after truncation. */
    xc_products(i, q, x+1, y+1, 8, 1);
#else
    if (xc_can_scale(i, q)) {
        xc_products(i, q, x+1, y+1, 8, 128);
    } else {
        for (j = 0; j < 8; j += 4)
            xc_products(i+j, q+j, x+j+1, y+j+1, 4, 1);
    }
#endif
    for (j = 0; j < 4; ++j) {
        fx[j] = x[2*j] + 2*x[2*j+1] + x[2*j+2];
        fy[j] = y[2*j] + 2*y[2*j+1] + y[2*j+2];
    }
    *prev = ((uint32_t)(uint16_t)q[8] << 16) | (uint16_t)i[8];
    *px = x[8];
    *py = y[8];
}
#endif
