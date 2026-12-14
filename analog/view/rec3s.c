/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rec3s.c: 3-second continuous /dev/analog_fm (3.84 Msps) profiler + video recorder.
 * Reads continuously in 4 ms chunks, decodes with persistent cvbs_decoder_t, prints exact
 * FPS / CPU load / relocks / lock_losses / noise_samples, and saves /blackbox/rec3s.raw
 * (720x288 8-bit luma fields) so we can inspect a real 3-second MP4 video.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cvbs_decoder.h"

#define FM_FS_HZ     3840000u
#define READ_MS      4u
#define READ_SAMPS   (FM_FS_HZ / 1000u * READ_MS)
#define READ_BYTES   (READ_SAMPS * sizeof(int16_t))
#define MAX_FRAMES   180

static int16_t g_buf[READ_SAMPS];
static cvbs_decoder_t g_cvbs;
static uint8_t g_rec[MAX_FRAMES][720 * 288];
static int g_rec_n = 0;
static int g_rec_h = 288;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    (void)user;
    if (g_rec_n < MAX_FRAMES && w == 720 && h >= 480) {
        int rows = h / 2;
        int y;
        if (rows > 288) rows = 288;
        g_rec_h = rows;
        for (y = 0; y < rows; y++)
            memcpy(g_rec[g_rec_n] + (size_t)y * 720, luma + (size_t)(y * 2) * 720, 720);
        g_rec_n++;
    }
}

int main(int argc, char **argv)
{
    int fd = open("/dev/analog_fm", O_RDONLY);
    cvbs_standard_t std = CVBS_PAL;
    double t_start, sum_cvbs = 0.0;
    uint64_t total_bytes = 0;

    if (argc > 1 && strcmp(argv[1], "ntsc") == 0)
        std = CVBS_NTSC;
    if (fd < 0) {
        perror("/dev/analog_fm");
        return 1;
    }

    cvbs_decoder_init(&g_cvbs, (int32_t)FM_FS_HZ, std, on_field, NULL);
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

    t_start = now_ms();
    while (now_ms() - t_start < 3000.0 && g_rec_n < MAX_FRAMES) {
        ssize_t got = read(fd, g_buf, READ_BYTES);
        double t0, t1;
        if (got <= 0)
            continue;
        total_bytes += (uint64_t)got;
        t0 = now_ms();
        cvbs_decoder_process(&g_cvbs, g_buf, (int)(got / 2));
        t1 = now_ms();
        sum_cvbs += (t1 - t0);
    }
    close(fd);

    {
        double elapsed = (now_ms() - t_start) / 1000.0;
        double mb_s = (double)total_bytes / (elapsed * 1e6);
        double expected_mb_s = (double)FM_FS_HZ * 2.0 / 1e6;
        printf("3s continuous (%s, %.2fs): %.2f MB/s (%.0f%% of %.2f) | cvbs_load=%.2f\n",
               std == CVBS_PAL ? "PAL" : "NTSC", elapsed, mb_s,
               mb_s * 100.0 / expected_mb_s, expected_mb_s,
               sum_cvbs / (elapsed * 1000.0));
        printf("  fields=%u (%.1f fps) lines=%u relocks=%u lock_losses=%u false_vsync=%u noise=%u relearns=%u tip=%d blank=%d\n",
               g_cvbs.fields, g_cvbs.fields / elapsed, g_cvbs.lines_rendered,
               g_cvbs.relocks, g_cvbs.lock_losses, g_cvbs.false_vsyncs,
               g_cvbs.noise_samples, g_cvbs.relearns, g_cvbs.tip, g_cvbs.blank);
    }

    if (g_rec_n > 0) {
        FILE *fp = fopen("/blackbox/rec3s.raw", "wb");
        if (fp) {
            int i;
            for (i = 0; i < g_rec_n; i++)
                fwrite(g_rec[i], 720, (size_t)g_rec_h, fp);
            fclose(fp);
            printf("  wrote /blackbox/rec3s.raw (%d frames, 720x%d)\n", g_rec_n, g_rec_h);
        }
    }
    return 0;
}
