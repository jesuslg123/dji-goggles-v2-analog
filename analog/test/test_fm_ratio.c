/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <string.h>
#include "fm_ratio.h"

static int check(int32_t n, int32_t d)
{
    int32_t got = fm_ratio(n, d);
    if (got == n * 8192 / d)
        return 0;
    fprintf(stderr, "ratio mismatch n=%d d=%d got=%d\n", n, d, got);
    return 1;
}

int main(int argc, char **argv)
{
    int all = argc == 2 && !strcmp(argv[1], "--all");
    int32_t d, n;
    for (d = 1; d <= 65536; d++) {
        if (all) {
            for (n = 1 - d; n < d; n++)
                if (check(n, d))
                    return 1;
        } else {
            for (n = 0; n < 16; n++) {
                int32_t x = (d - 1) * n / 15;
                if (check(x, d) || check(-x, d))
                    return 1;
            }
        }
    }
    printf("FM ratio matches signed division, %s\n", all ? "all 2^32 pairs" : "32 probes per denominator");
    return 0;
}
