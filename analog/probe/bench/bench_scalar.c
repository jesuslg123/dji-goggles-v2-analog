/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * bench_scalar.c: the committed scalar FM demod (SHADD16 + SMUAD/SMUSDX + SDIV pseudo-atan, FM_DECIM 6)
 * copied from analog_dma.c at a72a664, for timing comparisons in neon_bench. No squelch.
 */
#include <stdint.h>

#define SC_DECIM 6U
#define SC_SLOT_SAMPLES (30720U / SC_DECIM)

static inline int16_t fast_atan2_q14(int32_t y, int32_t x)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    uint32_t mag = (uint32_t)ax + (uint32_t)ay;

    if (mag == 0U)
        return 0;
    if (mag > 65535U) {
        int sh = 16 - __builtin_clz(mag);
        if (sh > 0) {
            x >>= sh;
            y >>= sh;
            ax >>= sh;
            ay >>= sh;
            mag = (uint32_t)ax + (uint32_t)ay;
        }
    }
    if (x >= 0) {
        return (int16_t)((y << 13) / (int32_t)(mag + 1U));
    } else {
        int32_t q = 8192 + ((ax << 13) / (int32_t)(mag + 1U));
        return (int16_t)(y >= 0 ? q : -q);
    }
}

void scalar_demod_slot(const uint32_t *iq32, int16_t *out, uint32_t *prev_z_io)
{
    uint32_t prev = *prev_z_io, k, j;

    for (k = 0; k < SC_SLOT_SAMPLES; k++) {
        const uint32_t *s = iq32 + k * SC_DECIM;
        int32_t xs = 0, ys = 0;
        for (j = 0; j < SC_DECIM; j += 2) {
            uint32_t z;
            int32_t x, y;
            __asm__("shadd16 %0, %1, %2" : "=r"(z) : "r"(s[j]), "r"(s[j + 1]));
            __asm__("smuad   %0, %1, %2" : "=r"(x) : "r"(prev), "r"(z));
            __asm__("smusdx  %0, %1, %2" : "=r"(y) : "r"(prev), "r"(z));
            xs += x >> 2;
            ys += y >> 2;
            prev = z;
        }
        out[k] = fast_atan2_q14(ys, xs);
    }
    *prev_z_io = prev;
}
