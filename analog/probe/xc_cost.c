/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_cost: CPU time of each part of the Linux reader of the XC4500's records.
 *
 * Reads the records that the last run left in shared DDR (0x0B6E0000, xc_feed.h), read only,
 * with the DSP loop stopped. It touches neither the radio nor the DSP. With a file name it
 * reads a recording instead, to test it on the PC.
 *
 * Build: armv7a-linux-androideabi23-clang with the NEON_FLAGS of view/build.sh, -Iinclude -Isrc,
 * this file and src/cvbs_decoder.c.
 *
 * Prints microseconds per record. At 120,000 records a second, 8.33 us is the whole core.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "cvbs_decoder.h"
#include "xc_feed.h"

#define BYTES (XC_FEED_RECORDS * sizeof(xc_feed_record_t))
#define CHUNK (4u * XC_FEED_FS_HZ / 1000u) /* 4 ms, as in the viewer */

static int16_t g_out[CHUNK], *g_pcm;
static uint32_t g_samples, g_first, g_fields;
static cvbs_decoder_t g_dec;
static volatile uint32_t g_sink;

static double cpu(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3;
}

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    (void)luma; (void)w; (void)h; (void)user;
    g_fields++;
}

/* The reader as it is. Returns the records handed out. */
static uint32_t pull_all(const void *ring, int keep)
{
    static xc_feed_reader_t r;
    volatile uint32_t started = g_first + XC_FEED_RECORDS - 600u;
    uint32_t got, total = 0;

    xc_feed_attach(&r, ring, &started);
    r.next = g_first;
    while ((got = xc_feed_pull(&r, g_out, CHUNK)) != 0) {
        if (keep && total + got <= g_samples)
            memcpy(g_pcm + total, g_out, got * 2u);
        total += got;
    }
    return total / XC_FEED_VIDEO;
}

static uint32_t copy_all(const void *ring, int how)
{
    static uint8_t buf[96 * 64] __attribute__((aligned(64)));
    const uint8_t *p = ring;
    uint32_t i;

    for (i = 0; i + 64 <= XC_FEED_RECORDS; i += 64) {
        const uint8_t *s = p + i * 96u;
        if (how == 0) {
            memcpy(buf, s, sizeof(buf));
        } else {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            uint32_t k;
            for (k = 0; k < sizeof(buf); k += 32) {
                uint8x16_t a = vld1q_u8(s + k), b = vld1q_u8(s + k + 16);
                vst1q_u8(buf + k, a);
                vst1q_u8(buf + k + 16, b);
            }
#endif
        }
        g_sink += buf[5];
    }
    return XC_FEED_RECORDS;
}

static uint32_t decode_all(int skip)
{
    uint32_t i;
    cvbs_decoder_init(&g_dec, (int32_t)XC_FEED_FS_HZ, CVBS_NTSC, on_field, NULL);
    cvbs_decoder_set_low_latency(&g_dec, 1, NULL);
    for (i = 0; i + CHUNK <= g_samples; i += CHUNK) {
        g_dec.skip_render = skip;
        cvbs_decoder_process(&g_dec, g_pcm + i, (int)CHUNK);
    }
    return i / XC_FEED_VIDEO;
}

enum { PULL, COPY, NEON, DECODE, SKIP };

static void measure(const char *name, int what, const void *ring)
{
    double best = 1e9, sum = 0, t;
    int i, n = 5;

    for (i = 0; i < n; i++) {
        uint32_t done;
        g_fields = 0;
        t = cpu();
        done = what == PULL ? pull_all(ring, 0) : what == COPY ? copy_all(ring, 0) :
               what == NEON ? copy_all(ring, 1) : decode_all(what == SKIP);
        t = (cpu() - t) / done;
        sum += t;
        if (t < best)
            best = t;
    }
    printf("%-34s %6.2f us (best %5.2f) = %3.0f %% of the core", name, sum / n, best, sum / n * 12.0);
    if (what >= DECODE)
        printf("  fields=%u locked=%d color=%d relocks=%u", g_fields, g_dec.locked, g_dec.color_locked,
               g_dec.relocks);
    printf("\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const xc_feed_record_t *sync, *plain;
    void *cached = NULL;
    uint32_t i, bad = 0;

    if (argc > 1) {
        int fd = open(argv[1], O_RDONLY);
        sync = plain = mmap(NULL, BYTES, PROT_READ, MAP_PRIVATE, fd, 0);
    } else {
        int a = open("/dev/mem", O_RDONLY | O_SYNC), b = open("/dev/mem", O_RDONLY);
        sync = mmap(NULL, BYTES, PROT_READ, MAP_SHARED, a, (off_t)XC_FEED_PHYS);
        plain = mmap(NULL, BYTES, PROT_READ, MAP_SHARED, b, (off_t)XC_FEED_PHYS);
    }
    if (sync == MAP_FAILED || plain == MAP_FAILED || posix_memalign(&cached, 4096, BYTES)) {
        fprintf(stderr, "error: cannot map the records\n");
        return 1;
    }
    memcpy(cached, sync, BYTES);
    g_first = ((const xc_feed_record_t *)cached)[0].header.count;
    for (i = 0; i < XC_FEED_RECORDS; i++) /* the ring wraps: find the oldest record */
        if ((int32_t)(((const xc_feed_record_t *)cached)[i].header.count - g_first) < 0)
            g_first = ((const xc_feed_record_t *)cached)[i].header.count;
    for (i = 0; i < XC_FEED_RECORDS; i++)
        bad += ((const xc_feed_record_t *)cached)[(g_first + i) % XC_FEED_RECORDS].header.count != g_first + i;
    printf("records from %u, out of place %u\n", g_first, bad);
    if (bad) {
        fprintf(stderr, "error: not a whole ring of records\n");
        return 1;
    }
    g_samples = (XC_FEED_RECORDS - 601u) / 480u * CHUNK;
    if (!(g_pcm = malloc(g_samples * 2u)))
        return 1;
    pull_all(cached, 1);

    measure("reader, uncached (as now)", PULL, sync);
    measure("reader, map without O_SYNC", PULL, plain);
    measure("reader, from normal memory", PULL, cached);
    measure("copy, uncached, memcpy", COPY, sync);
    measure("copy, uncached, NEON 32 bytes", NEON, sync);
    measure("copy, no O_SYNC, NEON", NEON, plain);
    measure("copy, normal memory, NEON", NEON, cached);
    measure("decoder", DECODE, NULL);
    measure("decoder without drawing", SKIP, NULL);
    return 0;
}
