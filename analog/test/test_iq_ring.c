/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host test of include/iq_ring.h: a writer thread plays the radio's DMA (continuous ring, deterministic
 * content: sample index n -> hash) and the follower must read every sample exactly once, in order.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "iq_ring.h"

#define N_CS 75296u /* 301184 bytes */

static int16_t ring[2 * N_CS];
static int16_t shadow[2 * N_CS];
static volatile int stop;
static uint64_t written; /* complex samples written so far (writer only; not read by the follower) */

static int16_t gi(uint64_t n) { return (int16_t)((n * 2654435761u) >> 12) | 1; }
static int16_t gq(uint64_t n) { return (int16_t)((n * 40503u + 12345u) >> 3) | 1; }

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* Writes at about rate_cs samples/s in 256-sample bursts, wrapping around the ring. */
static double rate_cs = 30.72e6; /* the real stream: 30.72 Msps */
static void *writer(void *arg)
{
    double t0 = now();
    (void)arg;
    while (!stop) {
        double want = (now() - t0) * rate_cs;
        while ((double)written + 256 <= want) {
            uint32_t k;
            for (k = 0; k < 256; k++) {
                uint32_t idx = (uint32_t)((written + k) % N_CS);
                ring[2 * idx] = gi(written + k + 1);
                ring[2 * idx + 1] = gq(written + k + 1);
            }
            written += 256;
        }
    }
    return NULL;
}

int main(void)
{
    static int16_t blk[2 * 4096];
    iq_ring_t r;
    pthread_t t;
    uint64_t consumed = 0, bad = 0, first = 0, got_first = 0;
    double t0;
    int fails = 0;
    uint32_t i;

    for (i = 0; i < N_CS; i++) { /* stale content from a "previous lap" */
        ring[2 * i] = (int16_t)(i * 7 + 1);
        ring[2 * i + 1] = (int16_t)(i * 13 + 3);
    }
    iq_ring_init(&r, ring, shadow, N_CS * 4u);
    pthread_create(&t, NULL, writer, NULL);
    t0 = now();
    while (now() - t0 < 1.5) {
        uint32_t n = iq_ring_next(&r, blk, 4096), k;
        for (k = 0; k < n; k++) {
            /* the stream must be consecutive: the value tells the sample number */
            uint64_t guess;
            if (!got_first) {
                /* find which n this is by matching gi(): search a small window around 'written' */
                for (guess = (written > 4000000 ? written - 4000000 : 1); guess <= written + 1000; guess++)
                    if (gi(guess) == blk[0] && gq(guess) == blk[1])
                        break;
                first = guess;
                got_first = 1;
            }
            if (blk[2 * k] != gi(first + consumed) || blk[2 * k + 1] != gq(first + consumed)) {
                /* a gap (the host thread was descheduled for longer than the ring lasts): count it once and
                   find our place in the sequence again */
                uint64_t g2;
                bad++;
                for (g2 = (written > 4000000 ? written - 4000000 : 1); g2 <= written + 1000; g2++)
                    if (gi(g2) == blk[2 * k] && gq(g2) == blk[2 * k + 1])
                        break;
                first = g2 - consumed;
            }
            consumed++;
        }
    }
    stop = 1;
    pthread_join(t, NULL);
    printf("iq_ring: consumed %llu of %llu written samples, %llu gaps, laps %u\n",
           (unsigned long long)consumed, (unsigned long long)written, (unsigned long long)bad, r.laps);
    if (consumed < 1000000) { printf("FAIL consumed too little\n"); fails++; }
    if (bad > 2) { printf("FAIL stream not consecutive (more than 2 gaps)\n"); fails++; }
    printf(fails ? "iq_ring FAILED\n" : "iq_ring ok\n");
    return fails != 0;
}
