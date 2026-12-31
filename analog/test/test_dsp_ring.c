/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The whole DSP program against a simulated radio, in real time: a thread plays the Rx DFE (NTSC test signal
 * written continuously into a 301184-byte ring), hal/dsp_main.c follows the ring with include/iq_ring.h and
 * publishes frames through the mailbox, and the main thread reads them like the viewer does.
 * The simulated writer runs as fast as the host allows up to 30.72 Msps; the test passes if frames arrive. It lasts 4 s, and up to
 * 30 on a slow host, until the radio has written 2 s of signal: the first frames, still without lock, are no measure.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "frame_mailbox.h"
#include "gen_signal.h"

/* target configuration: the real defaults, but with host memory instead of physical addresses */
#define ANALOG_MAILBOX_BASE ((void *)test_mailbox)
#define ANALOG_IQ_BASE ((const int16_t *)test_ring)
#define ANALOG_IQ_BYTES 301184u
#define ANALOG_RX_NF (5745 - 3186)
extern uint8_t test_mailbox[];
extern int16_t test_ring[];
#define ANALOG_TARGET_CONFIG_DONE

uint8_t test_mailbox[FM_TOTAL_BYTES] __attribute__((aligned(4096)));
int16_t test_ring[2 * 75296];

#define main dsp_main
#include "../hal/dsp_main.c"
#undef main
#include "../hal/pigeon_hal.c"

static volatile int stop;
static volatile uint64_t produced;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void *radio(void *arg)
{
    static int16_t blk[2 * 256];
    gen_t g;
    double t0 = now();
    uint64_t pos = 0;
    (void)arg;
    gen_init(&g, 30.72e6);
    g.ntsc = 1;
    g.snr_db = 30;
    g.offset_hz = -5e6;
    while (!stop) {
        while ((double)produced + 256 > (now() - t0) * 30.72e6 && !stop)
            ;
        gen_iq(&g, blk, 256);
        { uint32_t k; for (k = 0; k < 256; k++) {
            uint32_t idx = (uint32_t)((pos + k) % 75296u);
            test_ring[2 * idx] = blk[2 * k];
            test_ring[2 * idx + 1] = blk[2 * k + 1];
        } }
        pos += 256;
        produced = pos;
    }
    return NULL;
}

static void *dsp(void *arg)
{
    (void)arg;
    dsp_main();
    return NULL;
}

int main(void)
{
    static uint8_t got[FM_WIDTH * FM_HEIGHT];
    pthread_t a, b;
    uint32_t seq = 0, shown = 0;
    double t0, se = 0;
    int x, y, n = 0, fails = 0;

    pthread_create(&a, NULL, radio, NULL);
    pthread_create(&b, NULL, dsp, NULL);
    t0 = now();
    while (now() - t0 < 4.0 || (produced < 61440000u && now() - t0 < 30.0)) {
        if (fm_valid(test_mailbox) && fm_read_latest(test_mailbox, got, &seq))
            shown++;
        usleep(2000);
    }
    stop = 1;
    {
        const fm_header_t *h = (const fm_header_t *)test_mailbox;
        printf("dsp ring: radio produced %.1f Msamples (%.1f Msps), frames published %u, shown %u, lines %u, relocks %u, laps %u\n",
               (double)produced / 1e6, (double)produced / 1e6 / (now() - t0), (unsigned)h->seq, shown, (unsigned)h->lines_rendered,
               (unsigned)h->relocks, iq_ring.laps);
    }
    if (shown < 3) {
        printf("dsp ring FAILED: fewer than 3 frames\n");
        fflush(stdout);
        _exit(1);
    }
    for (y = 0; y < 480; y++)
        for (x = 0; x < FM_WIDTH; x++) {
            double ref = 255.0 * gen_picture((double)x / FM_WIDTH, (double)y / 480), e = got[y * FM_WIDTH + x] - ref;
            se += e * e;
            n++;
        }
    printf("dsp ring: PSNR of the newest frame %.1f dB (min 20)\n", 10 * log10(255.0 * 255.0 / (se / n)));
    if (10 * log10(255.0 * 255.0 / (se / n)) < 20)
        fails++;
    printf(fails ? "dsp ring FAILED\n" : "dsp ring ok\n");
    fflush(stdout);
    _exit(fails != 0);
}
