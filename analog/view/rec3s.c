/*
 * rec3s.c: 3-second continuous capture + profiler + raw video recorder from /dev/analog_fm.
 *
 * With the kthread-fed 64 ms ring in analog_dma.ko, read() returns whatever is available
 * (>= 1 ms). This tool measures:
 *   - stream continuity: bytes received vs the expected rate (2 B x FM_FS_HZ) (a shortfall = lost slots)
 *   - decode cost: CVBS decode time per ms of signal (must stay well below 1.0 to keep up)
 *   - field cadence: fields/s and the min/max interval between consecutive fields
 * and writes /blackbox/rec3s.raw (720x288 bobbed luma fields) for offline inspection.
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

#define READ_MS      4u
#define FM_FS_HZ     3840000u /* must match FM_DECIM in kmod/analog_dma.c */
#define READ_SAMPS   (FM_FS_HZ / 1000u * READ_MS)
#define READ_BYTES   (READ_SAMPS * sizeof(int16_t))
#define MAX_FRAMES   160
#define FS_BYTES_PER_S (FM_FS_HZ * 2.0)

static int16_t g_buf[READ_SAMPS];
static cvbs_decoder_t g_cvbs;
static uint8_t g_rec[MAX_FRAMES][720 * 288];
static int g_rec_n = 0;
static int g_fields = 0, g_pal = 0, g_ntsc = 0;
static double g_last_field_ms = 0, g_min_gap = 1e9, g_max_gap = 0;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    double t = now_ms();
    int parity = (g_cvbs.field == 2) ? 1 : 0;
    (void)user;

    if (g_cvbs.locked) {
        if (g_cvbs.cur_k >= 300 && g_cvbs.cur_k <= 320)
            g_pal++;
        else if (g_cvbs.cur_k >= 250 && g_cvbs.cur_k <= 270)
            g_ntsc++;
    }
    if (g_last_field_ms > 0) {
        double gap = t - g_last_field_ms;
        if (gap < g_min_gap)
            g_min_gap = gap;
        if (gap > g_max_gap)
            g_max_gap = gap;
    }
    g_last_field_ms = t;
    g_fields++;

    if (g_rec_n < MAX_FRAMES && w == 720) {
        int y;
        for (y = 0; y < 288 && 2 * y + parity < h; y++)
            memcpy(g_rec[g_rec_n] + y * 720, luma + (size_t)(2 * y + parity) * 720, 720);
        g_rec_n++;
    }
}

int main(int argc, char **argv)
{
    cvbs_standard_t std = (argc > 1 && !strcmp(argv[1], "ntsc")) ? CVBS_NTSC : CVBS_PAL;
    int fd = open("/dev/analog_fm", O_RDONLY);
    double t_start, t_end, sum_read = 0, sum_cvbs = 0, max_read = 0;
    uint64_t bytes = 0;
    int reads = 0, errors = 0;

    if (fd < 0) {
        perror("/dev/analog_fm");
        return 1;
    }

    cvbs_decoder_init(&g_cvbs, (int32_t)FM_FS_HZ, std, on_field, NULL);
    printf("std=%s (usage: rec3s [pal|ntsc])\n", std == CVBS_NTSC ? "NTSC" : "PAL");
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

    t_start = now_ms();
    while (now_ms() - t_start < 3000.0) {
        double t0, t1, t2;
        ssize_t got;

        t0 = now_ms();
        got = read(fd, g_buf, READ_BYTES);
        t1 = now_ms();
        if (got <= 0) {
            errors++;
            continue;
        }
        cvbs_decoder_process(&g_cvbs, g_buf, (int)(got / 2));
        t2 = now_ms();

        bytes += (uint64_t)got;
        sum_read += t1 - t0;
        sum_cvbs += t2 - t1;
        if (t1 - t0 > max_read)
            max_read = t1 - t0;
        reads++;
    }
    t_end = now_ms();
    close(fd);

    {
        double elapsed = (t_end - t_start) / 1000.0;
        double signal_ms = (double)bytes / FS_BYTES_PER_S * 1000.0;
        printf("3s summary (%.2fs): reads=%d errors=%d avg read=%.2fms (max %.1fms)\n",
               elapsed, reads, errors, reads ? sum_read / reads : 0.0, max_read);
        printf("  continuity: %.2f MB/s of %.2f expected (%.1f%% of signal received)\n",
               (double)bytes / elapsed / 1e6, FS_BYTES_PER_S / 1e6, 100.0 * (double)bytes / (elapsed * FS_BYTES_PER_S));
        printf("  decode: %.1f ms CPU for %.1f ms of signal (load %.2f, must be < 1)\n",
               sum_cvbs, signal_ms, signal_ms > 0 ? sum_cvbs / signal_ms : 0.0);
        printf("  fields: %d (%.1f/s) gap min=%.1fms max=%.1fms | std votes PAL=%d NTSC=%d\n",
               g_fields, g_fields / elapsed, g_min_gap < 1e9 ? g_min_gap : 0.0, g_max_gap, g_pal,
               g_ntsc);
        printf("  decoder: locked=%d relocks=%u lock_losses=%u coasted=%u recorded=%d\n",
               g_cvbs.locked, g_cvbs.relocks, g_cvbs.lock_losses, g_cvbs.coasted_lines, g_rec_n);
    }

    if (g_rec_n > 0) {
        FILE *fp = fopen("/blackbox/rec3s.raw", "wb");
        if (fp) {
            fwrite(g_rec, 720 * 288, (size_t)g_rec_n, fp);
            fclose(fp);
            printf("  wrote /blackbox/rec3s.raw (%d fields, 720x288)\n", g_rec_n);
        }
    }
    return 0;
}
