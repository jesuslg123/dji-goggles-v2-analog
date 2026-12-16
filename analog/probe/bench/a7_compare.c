/* SPDX-License-Identifier: GPL-2.0-only */
/* User-space only. Compare two Watch /4 implementations on the same IQ. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "analog_neon.h"

void xc_demod(const uint32_t *, int16_t *, struct fm_neon_state *, uint32_t, int);
enum { SLOTS = 8, WARM = 16, RUNS = 400 };
static uint32_t iq[SLOTS][IQ_SLOT_SAMPLES];
static int16_t output[2][FM_SLOT_SAMPLES];
static struct fm_neon_state state[2];
static double wall[2][RUNS], cpu[2][RUNS];

static double us(clockid_t clock)
{
    struct timespec ts;
    if (clock_gettime(clock, &ts)) {
        perror("clock_gettime");
        exit(2);
    }
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static int order(const void *p, const void *q)
{
    double a = *(const double *)p, b = *(const double *)q;
    return (a > b) - (a < b);
}

int main(void)
{
    uint32_t seed = 41;
    for (unsigned n = 0; n < SLOTS; ++n)
        for (unsigned k = 0; k < IQ_SLOT_SAMPLES; ++k) {
            seed = 1664525U * seed + 1013904223U;
            iq[n][k] = seed;
        }
    for (unsigned n = 0; n < RUNS+WARM; ++n) {
        const uint32_t *src = iq[n % SLOTS];
        for (unsigned j = 0; j < 2; ++j) {
            unsigned i = j ^ ((n / SLOTS) & 1);
            double c = us(CLOCK_THREAD_CPUTIME_ID), w = us(CLOCK_MONOTONIC);
            (i ? xc_demod : fm_neon_demod)(src, output[i], &state[i], FM_SLOT_CHUNKS, !n);
            double elapsed = us(CLOCK_MONOTONIC) - w;
            double used = us(CLOCK_THREAD_CPUTIME_ID) - c;
            if (n >= WARM) {
                wall[i][n-WARM] = elapsed;
                cpu[i][n-WARM] = used;
            }
        }
        if (memcmp(output[0], output[1], sizeof(output[0])) ||
            memcmp(&state[0], &state[1], sizeof(state[0]))) {
            fprintf(stderr, "mismatch at slot %u\n", n);
            return 1;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        unsigned late = 0;
        for (unsigned n = 0; n < RUNS; ++n) late += wall[i][n] > 1000;
        qsort(cpu[i], RUNS, sizeof(double), order);
        qsort(wall[i], RUNS, sizeof(double), order);
        printf("%s us/slot CPU p50 %.2f wall p50 %.2f p95 %.2f >1ms %u/%d\n",
               i ? "generated" : "SIMD32", cpu[i][RUNS/2], wall[i][RUNS/2],
               wall[i][RUNS*95/100-1], late, RUNS);
    }
    return 0;
}
