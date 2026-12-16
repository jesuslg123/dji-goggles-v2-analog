/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <string.h>
#include "analog_neon.h"

void xc_demod(const uint32_t *, int16_t *, struct fm_neon_state *, uint32_t, int);

#ifdef TEST_XC_PACKED
void xc_packed(const uint32_t *, int8_t *, struct fm_neon_state *, uint32_t, int);
#endif

static uint32_t seed = 41;
static uint32_t sample(unsigned range)
{
    seed = seed * 1664525U + 1013904223U;
    return (uint16_t)((seed >> 8) % (2*range+1) - range);
}

int main(void)
{
    static const unsigned ranges[] = {0, 9, 115, 255, 256, 4200, 32767};
    struct fm_neon_state ref = {0}, model = {0};
#ifdef TEST_XC_PACKED
    struct fm_neon_state packed = {0};
    int8_t bytes[3*FM_CHUNK_OUT];
#endif
    uint32_t iq[3*FM_CHUNK_RAW];
    int16_t a[3*FM_CHUNK_OUT], b[3*FM_CHUNK_OUT];
    unsigned n, j, total = 0;

    for (n = 0; n < 4096; ++n) {
        unsigned chunks = 1 + n % 3;
        for (j = 0; j < chunks*FM_CHUNK_RAW; ++j) {
            unsigned group = (n + j/16) % 9;
            if (group == 7)
                iq[j] = 0x80008000U; /* positive dot overflow, then carried */
            else if (group == 8)
                iq[j] = 0xff000100U; /* just outside scaling range */
            else {
                uint32_t i = sample(ranges[group]);
                iq[j] = i | (sample(ranges[group]) << 16);
            }
        }
#ifdef TEST_XC_PACKED
        /* Force multi-chunk silence, recovery and large gain steps. */
        if (n % 23 == 0) memset(iq, 0, sizeof(iq));
        if (n % 23 == 1 || n % 23 == 2)
            for (j = 0; j < chunks*FM_CHUNK_RAW; ++j)
                iq[j] = n % 23 == 1 ? 0x00100010U : 0x10001000U;
#endif
        fm_neon_demod(iq, a, &ref, chunks, n % 31 == 0);
        xc_demod(iq, b, &model, chunks, n % 31 == 0);
        if (memcmp(a, b, chunks*FM_CHUNK_OUT*sizeof(*a)) ||
            memcmp(&ref, &model, sizeof(ref))) {
            fprintf(stderr, "XC model output or state mismatch at batch %u\n", n);
            return 1;
        }
#ifdef TEST_XC_PACKED
        xc_packed(iq, bytes, &packed, chunks, n % 31 == 0);
        if (memcmp(&ref, &packed, sizeof(ref))) {
            fprintf(stderr, "packed state mismatch at batch %u\n", n);
            return 1;
        }
        for (j = 0; j < chunks*FM_CHUNK_OUT; ++j) {
            if (bytes[j] != (a[j]+32896)/256-128) {
                fprintf(stderr, "packed sample mismatch at %u/%u\n", n, j);
                return 1;
            }
        }
#endif
        total += chunks*FM_CHUNK_OUT;
    }
    printf("XC model matched %u FM samples and %u state snapshots\n", total, n);
    return 0;
}
