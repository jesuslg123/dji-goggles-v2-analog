/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_video_ring.c: Real-time producer/consumer test for the Phase 4 bridge:
 *   30.72 Msps IQ (NTSC 240p, +2 MHz offset) -> r7_fm_bridge -> video_ring (7.68 MB/s int8)
 *   -> Linux consumer -> cvbs_decoder (7.68 Msps, low_latency=1).
 */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#include "r7_fm_bridge.h"
#include "video_ring.h"

static uint8_t g_ring_mem[VRING_TOTAL_BYTES];
static r7_fm_bridge_t g_bridge;
static cvbs_decoder_t g_cvbs;
static volatile int g_prod_done = 0;

struct cap_state {
    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    int w, h, count;
};
static struct cap_state g_cap;

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    struct cap_state *c = (struct cap_state *)user;
    memcpy(c->frame, luma, (size_t)w * (size_t)h);
    c->w = w;
    c->h = h;
    c->count++;
}

static void *producer_thread(void *arg)
{
    static int16_t iq[2 * R7_BRIDGE_BLOCK_MAX];
    gen_t g;
    long total = (long)(30.72e6 * 0.14); /* ~8.4 NTSC fields */
    long done = 0;
    (void)arg;

    gen_init(&g, 30.72e6);
    g.snr_db = 22.0;
    g.offset_hz = 2.0e6;
    g.ntsc = 1;
    g.progressive = 1;

    while (done < total) {
        int n = R7_BRIDGE_BLOCK_MAX;
        gen_iq(&g, iq, n);
        r7_bridge_process_to_ring(&g_bridge, iq, n, g_ring_mem);
        done += n;
    }
    g_prod_done = 1;
    return NULL;
}

int main(void)
{
    pthread_t th;
    video_ring_consumer_t cons;
    static int16_t vid[2048];
    int failures = 0;
    double se = 0.0, psnr = 0.0;
    long n_pix = 0;
    int x, y;

    memset(g_ring_mem, 0, sizeof(g_ring_mem));
    memset(&g_cap, 0, sizeof(g_cap));

    vring_producer_init(g_ring_mem, 7680000u, -2000000, 0);
    r7_bridge_init(&g_bridge, 30720000, -2000000, 0);

    if (vring_consumer_attach(&cons, g_ring_mem) != 0) {
        fprintf(stderr, "FAIL: vring_consumer_attach\n");
        return 1;
    }
    if (cvbs_decoder_init(&g_cvbs, 7680000, CVBS_NTSC, on_field, &g_cap) != 0) {
        fprintf(stderr, "FAIL: cvbs_decoder_init(7.68 MHz)\n");
        return 1;
    }
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

    if (pthread_create(&th, NULL, producer_thread, NULL) != 0) {
        fprintf(stderr, "FAIL: pthread_create\n");
        return 1;
    }

    for (;;) {
        uint32_t got = vring_consumer_pull_i16(&cons, vid, 2048);
        if (got > 0) {
            cvbs_decoder_process(&g_cvbs, vid, (int)got);
        } else if (g_prod_done) {
            break;
        } else {
            usleep(100);
        }
    }
    pthread_join(th, NULL);

    for (y = 0; y < g_cap.h; y += 2) {
        for (x = 0; x < g_cap.w; x++) {
            double ref = 255.0 * gen_picture((double)x / g_cap.w, (double)y / g_cap.h);
            double e = g_cap.frame[y * g_cap.w + x] - ref;
            se += e * e;
            n_pix++;
        }
    }
    if (n_pix > 0 && se > 0.0)
        psnr = 10.0 * log10(255.0 * 255.0 / (se / (double)n_pix));

    printf("video_ring (7.68 MB/s int8): fields=%d progressive=%d overruns=%u heartbeat=%u PSNR=%.1f dB\n",
           g_cap.count, g_cvbs.progressive, cons.overruns, cons.hdr->heartbeat, psnr);

    if (cons.overruns != 0) {
        fprintf(stderr, "FAIL: expected 0 overruns, got %u\n", cons.overruns);
        failures++;
    }
    if (g_cap.count < 6) {
        fprintf(stderr, "FAIL: expected >=6 fields, got %d\n", g_cap.count);
        failures++;
    }
    if (g_cvbs.progressive != 1) {
        fprintf(stderr, "FAIL: expected progressive=1\n");
        failures++;
    }
    if (psnr < 25.0) {
        fprintf(stderr, "FAIL: PSNR %.1f dB < 25.0 dB\n", psnr);
        failures++;
    }
    if (failures == 0) {
        printf("video_ring ok\n");
        return 0;
    }
    return 1;
}
