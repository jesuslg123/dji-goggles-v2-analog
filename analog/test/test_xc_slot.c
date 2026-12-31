/* SPDX-License-Identifier: GPL-2.0-only */
/* Same six IQ slots and three missing slots as test_dsp_fm.c. */
#include <stdio.h>
#include "xc_watch4.c"

static struct xc_stream stream;
static uint32_t iq[30720];
static int8_t video[7680];

int main(void)
{
    unsigned count = 0;
    uint32_t seed = 1, hash = 2166136261U;
    for (unsigned k = 0; k < 6; ++k) {
        for (unsigned i = 0; i < 30720; ++i) {
            seed = seed * 1664525U + 1013904223U;
            iq[i] = k == 2 ? 0 : k == 4 ? 0x80008000U : seed;
        }
        for (unsigned gap = 0; gap < (k == 1 ? 4U : 1U); ++gap) {
            xc_slot(&stream, gap ? NULL : iq, video, k == 1 && !gap);
            for (unsigned i = 0; i < sizeof(video); ++i) {
                if ((gap || (k == 1 && i >= 6144)) && video[i] != -128) return 1;
                hash = (hash ^ (uint8_t)video[i]) * 16777619U;
                ++count;
            }
        }
    }
    printf("Standalone packed stream: %u bytes, FNV-1a %08lx\n", count, (unsigned long)hash);
    return count != 69120 || hash != 0xc0d4a7e2U;
}
