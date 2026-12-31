/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * cvbs_budget: measure the full RTA7 pipeline cost per 1 ms slot at the two
 * candidate offload rates, on host and (with the NDK) on the Cortex-A7:
 *
 *   gen_signal (30.72 Msps IQ, NTSC, +2 MHz offset)
 *     -> r7_fm_bridge (Watch/4: FM + decim -> 7.68 Msps int8 video ring)
 *     -> vring consumer -> cvbs_decoder (locked, rendering fields)
 *
 * The decoder runs exactly as the rta7 worker feeds it: contiguous 1 ms
 * blocks pulled from the ring. Because the same binary answers for both
 * rates (only FM_DECIM and the ring fs change), this is the number that
 * decides whether RTA7 can host FM + CVBS inside the slot budget or needs
 * the lower 5.12 Msps rate / a second chip for CVBS.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#include "r7_fm_bridge.h"
#include "video_ring.h"

#ifndef CVBS_BUDGET_FS
#define CVBS_BUDGET_FS 7680000
#endif

#define IQ_FS 30720000
#define SLOT_SAMPLES 30720          /* 1 ms of IQ */
#define SLOTS 3000

static void *g_ring;
static r7_fm_bridge_t g_bridge;
static video_ring_consumer_t g_cons;
static gen_t g_gen;

static int64_t ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    (void)luma; (void)w; (void)h;
    *(int *)user += 1;
}

int main(void)
{
    const int fs = CVBS_BUDGET_FS;
    const int per_slot = fs / 1000;
    static int16_t iq[SLOT_SAMPLES * 2];
    static int16_t fm[8192];
    static cvbs_decoder_t dec;
    int fields = 0, slot, locked_slots = 0;
    int64_t dec_ns = 0, dec_worst = 0;

    if ((int)(sizeof(fm) / sizeof(fm[0])) < per_slot) {
        fprintf(stderr, "slot too large\n");
        return 1;
    }

    g_ring = calloc(1, VRING_TOTAL_BYTES);
    if (!g_ring)
        return 1;
    vring_producer_init(g_ring, 7680000, -2000000, 0);
    r7_bridge_init(&g_bridge, IQ_FS, -2000000, 0);
    gen_init(&g_gen, IQ_FS);
    g_gen.snr_db = 22.0;
    g_gen.offset_hz = 2000000.0; /* classic bridge with DDC, as test_video_ring */
    g_gen.ntsc = 1;
    g_gen.progressive = 1;   /* 240p, like the bench CMOS cameras */
    g_gen.dev_hz = 6e6;      /* gen_init default: what the passing tests use */
    g_gen.audio_amp = 0.1;   /* gen_init default */
    if (vring_consumer_attach(&g_cons, g_ring) != 0) {
        fprintf(stderr, "ring attach failed\n");
        return 1;
    }
    if (cvbs_decoder_init(&dec, fs, CVBS_NTSC, on_field, &fields) != 0) {
        fprintf(stderr, "cvbs_decoder_init failed\n");
        return 1;
    }
    cvbs_decoder_set_low_latency(&dec, 1, NULL);

    for (slot = 0; slot < SLOTS; ++slot) {
        uint32_t got;
        int64_t t;
        {   /* Mirror the proven producer_thread pattern exactly: gen and
             * bridge in 1024-sample chunks, drain the ring with repeated
             * 2048-sample pulls. Timing covers cvbs_decoder_process only. */
            int done = 0;
            while (done < SLOT_SAMPLES) {
                int chunk = SLOT_SAMPLES - done;
                if (chunk > R7_BRIDGE_BLOCK_MAX)
                    chunk = R7_BRIDGE_BLOCK_MAX;
                gen_iq(&g_gen, iq, chunk);
                r7_bridge_process_to_ring(&g_bridge, iq, chunk, g_ring);
                done += chunk;
            }
            for (;;) {
                got = vring_consumer_pull_i16(&g_cons, fm, 2048);
                if (got == 0)
                    break;
                t = ns();
                cvbs_decoder_process(&dec, fm, (int)got);
                t = ns() - t;
                dec_ns += t;
                if (t > dec_worst)
                    dec_worst = t;
                if (dec.locked)
                    locked_slots++;
            }
        }
    }

    printf("fs=%d slots=%d fields=%d locked=%d avg=%.1f us/slot worst=%.1f us budget=1000 us %s\n",
           fs, SLOTS, fields, locked_slots,
           dec_ns / (double)SLOTS / 1000.0, dec_worst / 1000.0,
           (dec_worst / 1000.0 <= 1000.0) ? "FITS" : "OVER");
    printf("  diag: locked=%d relocks=%u losses=%u bad_fields=%u noise=%u lines=%u relearns=%u\n",
           dec.locked, dec.relocks, dec.lock_losses, dec.bad_fields, dec.noise_samples,
           dec.lines_rendered, dec.relearns);
    free(g_ring);
    return fields == 0;
}
