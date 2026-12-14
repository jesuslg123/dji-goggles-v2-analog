/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * neon_bench: time the FM demodulators on the Goggles' Cortex-A7 in user space (NEON is always usable
 * there), on one real 1 ms IQ slot.
 *
 *   neon_bench IQ.bin [iterations=300] [word_offset=60000]
 *
 * Prints the time per 1 ms slot (budget: the kernel thread must stay well below 1000 us, ideally < 300).
 * Built by build.sh: the demod objects come from arm-none-eabi-gcc with the kernel module's flags.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "analog_neon.h"

#define SLOT_WORDS 30720U
#define PIECES 4U

void scalar_demod_slot(const uint32_t *iq32, int16_t *out, uint32_t *prev_z_io);

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void report(const char *name, double *t, int n)
{
    double mn = 1e30, sum = 0;
    for (int i = 0; i < n; i++) {
        sum += t[i];
        if (t[i] < mn)
            mn = t[i];
    }
    printf("%-22s min %7.1f us  mean %7.1f us per 1 ms slot\n", name, mn, sum / n);
}

int main(int argc, char **argv)
{
    static uint32_t buf[1 << 17];
    static int16_t out[SLOT_WORDS];
    int iters = argc > 2 ? atoi(argv[2]) : 300;
    long off = argc > 3 ? atol(argv[3]) : 60000;
    FILE *f = fopen(argv[1], "rb");
    size_t n;
    double *t = malloc(sizeof(double) * (size_t)iters);
    struct fm_neon_state st;
    uint32_t prev = 0;
    const uint32_t *iq;
    const uint32_t per = (SLOT_WORDS / FM_CHUNK_RAW) / PIECES;

    if (!f) {
        perror(argv[1]);
        return 1;
    }
    n = fread(buf, 4, sizeof(buf) / 4, f);
    fclose(f);
    if ((size_t)off + SLOT_WORDS > n) {
        fprintf(stderr, "file too short\n");
        return 1;
    }
    iq = buf + off;
    memset(&st, 0, sizeof(st));

    for (int i = 0; i < iters; i++) {
        double t0 = now_us();
        for (uint32_t p = 0; p < PIECES; p++)
            fm_neon_demod(iq + (size_t)p * per * FM_CHUNK_RAW, out + (size_t)p * per * FM_CHUNK_OUT, &st, per,
                          i == 0 && p == 0);
        t[i] = now_us() - t0;
    }
    printf("FM_DECIM=%u (%u outputs/slot)\n", (unsigned)FM_DECIM, SLOT_WORDS / FM_DECIM);
    report("neon demod", t, iters);

    for (int i = 0; i < iters; i++) {
        double t0 = now_us();
        scalar_demod_slot(iq, out, &prev);
        t[i] = now_us() - t0;
    }
    report("scalar (a72a664, /6)", t, iters);
    return 0;
}
