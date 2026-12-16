/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <string.h>
#include "xc_angle.h"

int main(int argc, char **argv)
{
    int all = argc == 2 && !strcmp(argv[1], "--all");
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
