/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * bench_r7_bridge.c: Measure r7_bridge_process_fast() (SIMD32) and
 * r7_bridge_process_neon() (NEON 4-wide) throughput on real Cortex-A7 hardware
 * over N synthetic 1 ms slots (30,720 IQ samples/slot -> 7,680 int8/slot).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "r7_fm_bridge.h"
#include "video_ring.h"

#define IQ_PER_MS     30720
#define OUT_PER_MS    (IQ_PER_MS / 4)
#define DEFAULT_SLOTS 6000

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int main(int argc, char **argv) {
    int slots = (argc > 1) ? atoi(argv[1]) : DEFAULT_SLOTS;
    if (slots <= 0) slots = DEFAULT_SLOTS;

    static int16_t iq_slot[IQ_PER_MS * 2];
    static int8_t out_fast[OUT_PER_MS];
    static int8_t out_neon[OUT_PER_MS];
    static r7_fm_bridge_t b_fast, b_neon;

    for (int i = 0; i < IQ_PER_MS; i++) {
        int ph = (i * 13 + (i / 64)) & 3;
        iq_slot[2 * i]     = (ph == 0) ? 12000 : (ph == 2 ? -12000 : 0);
        iq_slot[2 * i + 1] = (ph == 1) ? 12000 : (ph == 3 ? -12000 : 0);
    }

    r7_bridge_init(&b_fast, 30720000, 0, 0);
    r7_bridge_init(&b_neon, 30720000, 0, 0);

    /* Accuracy check: compare SIMD32 vs NEON output */
    r7_bridge_process_fast(&b_fast, iq_slot, IQ_PER_MS, out_fast, 0);
    r7_bridge_process_neon(&b_neon, iq_slot, IQ_PER_MS, out_neon, 0);
    int max_diff = 0;
    for (int i = 0; i < OUT_PER_MS; i++) {
        int d = abs((int)out_fast[i] - (int)out_neon[i]);
        if (d > max_diff) max_diff = d;
    }
    printf("accuracy: max_abs_diff(fast vs neon) = %d LSB\n", max_diff);

    /* Benchmark SIMD32 */
    for (int w = 0; w < 20; w++)
        r7_bridge_process_fast(&b_fast, iq_slot, IQ_PER_MS, out_fast, 0);
    uint64_t t0 = now_ns();
    int64_t chk1 = 0;
    for (int s = 0; s < slots; s++) {
        int n = r7_bridge_process_fast(&b_fast, iq_slot, IQ_PER_MS, out_fast, 0);
        chk1 += out_fast[s % n];
    }
    uint64_t t1 = now_ns();
    printf("r7_bridge_process_fast (SIMD32): slots=%d total=%.1f ms  %.1f us/slot (%.2f Msps in) chk=%lld\n",
           slots, (double)(t1 - t0) / 1e6, (double)(t1 - t0) / 1e3 / slots,
           ((double)IQ_PER_MS * slots) / ((double)(t1 - t0) / 1e3), (long long)chk1);

    /* Benchmark NEON */
    for (int w = 0; w < 20; w++)
        r7_bridge_process_neon(&b_neon, iq_slot, IQ_PER_MS, out_neon, 0);
    uint64_t t2 = now_ns();
    int64_t chk2 = 0;
    for (int s = 0; s < slots; s++) {
        int n = r7_bridge_process_neon(&b_neon, iq_slot, IQ_PER_MS, out_neon, 0);
        chk2 += out_neon[s % n];
    }
    uint64_t t3 = now_ns();
    printf("r7_bridge_process_neon (NEON4):  slots=%d total=%.1f ms  %.1f us/slot (%.2f Msps in) chk=%lld\n",
           slots, (double)(t3 - t2) / 1e6, (double)(t3 - t2) / 1e3 / slots,
           ((double)IQ_PER_MS * slots) / ((double)(t3 - t2) / 1e3), (long long)chk2);

    return 0;
}
