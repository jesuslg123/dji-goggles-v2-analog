/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <string.h>
#include "xc_angle.h"

/* Independent scalar oracle for the integer polynomial, before tiny-vector fallback. */
static int check_angles(void)
{
    uint32_t seed = 4500;
    for (unsigned j = 0; j < 1048576U/XC_ANGLE_LANES; ++j) {
        int32_t x[XC_ANGLE_LANES], y[XC_ANGLE_LANES], angles[XC_ANGLE_LANES];
        uint32_t mags[XC_ANGLE_LANES];
        seed = 1664525U*seed + 1013904223U;
        uint32_t sum = j < 128 ? (1U << (j/4)) + j%4 - 1U : seed & 0x7fffffffU;
        if (sum > 0x80000000U) sum = 0x80000000U;
        uint32_t low = sum > 0x40000000U ? sum - 0x40000000U : 0U;
        uint32_t high = sum - low;
        uint32_t a = low + (seed >> 1) % (high-low+1U), b = sum-a;
        for (unsigned k = 0; k < XC_ANGLE_LANES; ++k) {
            int32_t xx = (int32_t)(k < 4 ? a : b), yy = (int32_t)(k < 4 ? b : a);
            x[k] = (k & 1) ? -xx : xx;
            y[k] = (k & 2) ? -yy : yy;
        }
        xc_angle_batch(x, y, angles, mags);
        uint32_t scaled = sum;
        while (scaled > 65535U) {
            scaled >>= 1;
            a >>= 1;
            b >>= 1;
        }
        int32_t ratio = ((int32_t)a - (int32_t)b)*8192 / (int32_t)(a+b+1U);
        int32_t ar = ratio < 0 ? -ratio : ratio;
        for (unsigned k = 0; k < XC_ANGLE_LANES; ++k) {
            int32_t r = k < 4 ? ratio : -ratio;
            int32_t angle = 4096 - ((r * (11003 - ((ar * 2811) >> 13))) >> 14);
            int32_t expected = x[k] < 0 ? 16384-angle : angle;
            if (y[k] < 0) expected = -expected;
            if (mags[k] != sum || angles[k] != expected) {
                fprintf(stderr, "phase mismatch x=%d y=%d expected=%d got=%d\n",
                        x[k], y[k], expected, angles[k]);
                return 1;
            }
        }
    }
    puts("1048576 quadrant and magnitude checks passed");
    return 0;
}

int main(int argc, char **argv)
{
    if (check_angles()) return 1;
    int all = argc == 2 && !strcmp(argv[1], "--all");
#ifndef XC_PHASE_REPLAY_H
    uint32_t worst = 0;
    for (uint32_t d = 32768; d <= 65536; ++d) {
        xc_u4 den = {d, d, d, d};
        uint32_t r = xc_inverse4(den)[0];
        uint64_t product = (uint64_t)r*d;
        /* n < d implies error in n*r/2^18 is strictly less than one. */
        if (product > 0x80000000U || 0x80000000U - product >= (1U << 18)) {
            fprintf(stderr, "reciprocal bound failed at %u\n", d);
            return 1;
        }
        uint32_t residual = 0x80000000U - (uint32_t)product;
        if (residual > worst) worst = residual;
    }
    printf("Maximum normalized residual %u, limit 262144\n", worst);
#endif
    unsigned long long total = 0;
    for (int32_t d = 1; d <= 65536; ++d) {
        uint32_t u = (uint32_t)d;
        xc_u4 den = {u, u, u, u};
        int32_t count = all ? 2*d-1 : 32;
        for (int32_t j = 0; j < count; j += 4) {
            xc_s4 delta;
            for (int32_t k = 0; k < 4; ++k) {
                int32_t t = j+k;
                delta[k] = t >= count ? 0 : (all ? t+1-d : (2*t-31)*(d-1)/31);
            }
            xc_s4 q = xc_ratio4(delta, den);
            for (int32_t k = 0; k < 4 && j+k < count; ++k) {
                if (q[k] != delta[k]*8192/d) {
                    fprintf(stderr, "mismatch n=%d d=%d got=%d\n", delta[k], d, q[k]);
                    return 1;
                }
                ++total;
            }
        }
    }
    printf("Exact signed vector quotients: %llu\n", total);
    return 0;
}
