/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * burst_test.c: Verify continuous 25 ms kernel-demodulated 7.68 Msps FM capture
 * from /dev/analog_fm + cvbs_decoder (low_latency=1) on live R1 VTX.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cvbs_decoder.h"

#define FM_SLOT_SAMPLES 7680u
#define CAPTURE_MS      35u
#define CAPTURE_SAMPLES (FM_SLOT_SAMPLES * CAPTURE_MS)
#define CAPTURE_BYTES   (CAPTURE_SAMPLES * sizeof(int16_t))

static int16_t vid_buf[CAPTURE_SAMPLES];
static cvbs_decoder_t g_cvbs;
static int g_fields;
static uint8_t g_last_frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
static int g_last_w, g_last_h;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    (void)user;
    memcpy(g_last_frame, luma, (size_t)w * (size_t)h);
    g_last_w = w;
    g_last_h = h;
    g_fields++;
}

int main(void)
{
    int fd = open("/dev/analog_fm", O_RDONLY);
    ssize_t n;
    double t0, t1, t2;

    if (fd < 0) {
        perror("/dev/analog_fm");
        return 1;
    }

    {
        struct sched_param sp = { .sched_priority = 80 };
        struct sched_param sp0 = { .sched_priority = 0 };
        sched_setscheduler(0, SCHED_FIFO, &sp);
        t0 = now_ms();
        n = read(fd, vid_buf, CAPTURE_BYTES);
        t1 = now_ms();
        sched_setscheduler(0, SCHED_OTHER, &sp0);
    }
    close(fd);

    if (n <= 0) {
        perror("read /dev/analog_fm");
        return 1;
    }

    {
        FILE *rf = fopen("/blackbox/fm_25ms.raw", "wb");
        if (rf) {
            fwrite(vid_buf, 1, (size_t)n, rf);
            fclose(rf);
        }
    }

    cvbs_decoder_init(&g_cvbs, 7680000, CVBS_PAL, on_field, NULL);
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);
    cvbs_decoder_process(&g_cvbs, vid_buf, (int)(n / 2));
    t2 = now_ms();

    printf("fm_test: read %zd B (%.1f ms) in %.2f ms | cvbs: %.2f ms | total: %.2f ms\n",
           n, (double)(n / 2) / 7680.0, t1 - t0, t2 - t1, t2 - t0);
    printf("         locked=%d fields=%d lines=%u relocks=%u progressive=%d tip=%d blank=%d\n",
           g_cvbs.locked, g_fields, g_cvbs.lines_rendered, g_cvbs.relocks, g_cvbs.progressive,
           g_cvbs.tip, g_cvbs.blank);

    if (g_fields > 0) {
        FILE *fp = fopen("/blackbox/full_frame.pgm", "wb");
        if (fp) {
            fprintf(fp, "P5\n%d %d\n255\n", g_last_w, g_last_h);
            fwrite(g_last_frame, 1, (size_t)g_last_w * (size_t)g_last_h, fp);
            fclose(fp);
            printf("         wrote /blackbox/full_frame.pgm (%dx%d)\n", g_last_w, g_last_h);
        }
    }
    return 0;
}
