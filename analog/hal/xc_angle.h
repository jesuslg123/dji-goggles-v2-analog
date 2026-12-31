/* SPDX-License-Identifier: GPL-2.0-only */
/* Host vector model. Four Watch /4 outputs, no reciprocal table or division. */
#ifndef XC_ANGLE_H
#define XC_ANGLE_H
#include <stdint.h>
#define XC_ANGLE_LANES 4U
#define xc_angle_batch xc_angle4
typedef uint32_t xc_u4 __attribute__((vector_size(16)));
typedef int32_t xc_s4 __attribute__((vector_size(16)));

static inline xc_u4 xc_abs4(xc_s4 x)
{
    xc_s4 sign = x >> 31;
    return (xc_u4)((x ^ sign) - sign);
}

/* d in [32768,65536]. Two lower tangents to 2^31/d, slopes -1 and -1/2.
 * Round each refinement down. test_xc_angle verifies the residual bound. */
static inline xc_u4 xc_inverse4(xc_u4 d)
{
    xc_u4 a = 92681U - d, b = 65536U - ((d + 1U) >> 1);
    xc_u4 r = b + ((a - b) & (xc_u4)(a > b));
    for (unsigned j = 0; j < 2; ++j) {
        xc_u4 error = 0x80000000U - r*d;
        r += (r*(error >> 15)) >> 16;
    }
    return r;
}

static inline xc_s4 xc_ratio4(xc_s4 delta, xc_u4 den)
{
    xc_u4 sh;
    for (unsigned j = 0; j < 4; ++j)
        sh[j] = den[j] < 32768U ? (uint32_t)__builtin_clz(den[j]) - 16U : 0U;
    xc_u4 d = den << sh, n = xc_abs4(delta) << sh;
    xc_u4 q = (n * xc_inverse4(d)) >> 18;
    /* A vector true comparison is all ones, so subtract to add one. */
    q -= (xc_u4)(((n << 13) - q*d) >= d);
    xc_s4 sign = delta >> 31;
    return ((xc_s4)q ^ sign) - sign;
}

static inline void xc_angle4(const int32_t *fx, const int32_t *fy,
                             int32_t *angles, uint32_t *magnitudes)
{
    xc_s4 x, y;
    __builtin_memcpy(&x, fx, sizeof(x));
    __builtin_memcpy(&y, fy, sizeof(y));
    xc_u4 ax = xc_abs4(x), ay = xc_abs4(y), sum = ax + ay, sh;
    __builtin_memcpy(magnitudes, &sum, sizeof(sum));
    for (unsigned j = 0; j < 4; ++j)
        sh[j] = sum[j] > 65535U ? 16U - (uint32_t)__builtin_clz(sum[j]) : 0U;
    ax >>= sh;
    ay >>= sh;
    xc_s4 r = xc_ratio4((xc_s4)ax - (xc_s4)ay, ax + ay + 1U);
    xc_s4 ang = 4096 - ((r * (11003 - (((xc_s4)xc_abs4(r) * 2811) >> 13))) >> 14);
    ang += (16384 - 2*ang) & (x >> 31);
    ang = (ang ^ (y >> 31)) - (y >> 31);
    __builtin_memcpy(angles, &ang, sizeof(ang));
}
#endif
