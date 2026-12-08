/*
 * cvbs_bench.c: offline CVBS decoder benchmark on a recorded /dev/analog_fm capture.
 *   cvbs_bench <capture.raw> [pal|ntsc] [fs_hz] [passes] [dump.raw]
 * Reports decode time per ms of signal (load; must be < 1 to keep up in real time),
 * fields and a checksum of every published field, so optimizations can be checked bit-exact.
 * Record a capture with:  dd if=/dev/analog_fm of=/blackbox/fm_cap.raw bs=7680 count=1000
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cvbs_decoder.h"

static cvbs_decoder_t g_d;
static uint32_t g_fields, g_hash, g_locked_chunks;
static FILE *g_dump; /* optional: raw dump of every published field (720 x height) */

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    uint32_t hsh = g_hash, i, n = (uint32_t)(w * h);
    (void)user;
    for (i = 0; i < n; i += 4) /* FNV-1a over every 4th pixel: fast, still catches changes */
        hsh = (hsh ^ luma[i]) * 16777619u;
    g_hash = hsh;
    g_fields++;
    if (getenv("KH"))
        fprintf(stderr, "k=%d hs=%d\n", g_d.cur_k, g_d.field);
    if (getenv("SKIP_ALT"))
        g_d.skip_render = !g_d.skip_render;
    if (g_dump)
        fwrite(luma, 1, n, g_dump);
}

int main(int argc, char **argv)
{
    FILE *f;
    int16_t *buf;
    long bytes;
    int n, passes, p, chunk = 4 * 3840;
    cvbs_standard_t std;
    int32_t fs;
    double best = 1e9;

    if (argc < 2) {
        fprintf(stderr, "usage: %s capture.raw [pal|ntsc] [fs_hz] [passes]\n", argv[0]);
        return 1;
    }
    std = (argc > 2 && !strcmp(argv[2], "pal")) ? CVBS_PAL : CVBS_NTSC;
    fs = argc > 3 ? atoi(argv[3]) : 3840000;
    passes = argc > 4 ? atoi(argv[4]) : 3;
    f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)bytes);
    if (!buf || fread(buf, 1, (size_t)bytes, f) != (size_t)bytes)
        return 1;
    fclose(f);
    n = (int)(bytes / 2);

    for (p = 0; p < passes; p++) {
        int k;
        g_dump = (argc > 5 && p == passes - 1) ? fopen(argv[5], "wb") : NULL;
        double t0, t;
        cvbs_decoder_init(&g_d, fs, std, on_field, NULL);
        cvbs_decoder_set_low_latency(&g_d, 1, NULL);
        g_fields = 0;
        g_hash = 2166136261u;
        t0 = now_ms();
        g_locked_chunks = 0;
        for (k = 0; k < n; k += chunk) {
            cvbs_decoder_process(&g_d, buf + k, n - k < chunk ? n - k : chunk);
            g_locked_chunks += g_d.locked ? 1u : 0u;
            if (getenv("LV") && (k / chunk) % 25 == 0)
                fprintf(stderr, "t=%5.0fms locked=%d tip=%d blank=%d thr=%d\n", k * 1000.0 / fs,
                        g_d.locked, g_d.tip, g_d.blank, g_d.thr);
        }
        t = now_ms() - t0;
        if (g_dump)
            fclose(g_dump);
        else if (t < best)
            best = t;
    }
    printf("signal=%.1f ms decode=%.1f ms load=%.3f fields=%u hash=%08x relocks=%u lines=%u "
           "locked=%.0f%% lock_losses=%u false_vsyncs=%u noise=%u relearns=%u\n",
           (double)n * 1000.0 / fs, best, best / ((double)n * 1000.0 / fs), g_fields, g_hash,
           g_d.relocks, g_d.lines_rendered, 100.0 * g_locked_chunks / ((n + chunk - 1) / chunk),
           g_d.lock_losses, g_d.false_vsyncs, g_d.noise_samples, g_d.relearns);
    return 0;
}
