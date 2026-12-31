/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Where the viewer's time goes when the second XC4500 draws. Replays the records that the last run left in
 * the shared memory and measures the CPU time of each part. It writes only the slot ring of xc_draw.h. Run it when neither
 * DSP loop runs: it does not touch the radio, the DSPs or their words.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "cvbs_decoder.h"
#include "xc_draw.h"
#include "xc_feed.h"
#include "xc_park.h"

enum { PULL = 4352, ROUNDS = 5, MOST = 2200000 };
static cvbs_decoder_t dec;
static int16_t video[MOST], chunk[PULL];
static xc_draw_slot_t slot, ring[XC_DRAW_SLOTS];
static xc_draw_writer_t writer;
static uint32_t words[16], lines, frames;

static double cpu(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void nothing(const cvbs_line_job_t *j, const int16_t *s, void *u) { (void)j; (void)s; (void)u; lines++; }
static void pack(const cvbs_line_job_t *j, const int16_t *s, void *u)
{
    (void)u;
    lines += (uint32_t)xc_draw_pack(&slot, j, s, cvbs_sine_q14(), 1, XC_DRAW_FRAMES_PHYS, 48);
}
static void put(const cvbs_line_job_t *j, const int16_t *s, void *u)
{
    (void)u;
    words[XC_DRAW_DONE] = words[XC_DRAW_WRITTEN];
    lines += (uint32_t)xc_draw_put(&writer, j, s, cvbs_sine_q14());
}
static void field(const uint8_t *l, int w, int h, void *u) { (void)l; (void)w; (void)h; (void)u; frames++; }

static void report(const char *name, double s, double seconds)
{
    printf("%-34s %5.1f %% of the CPU\n", name, 100 * s / seconds);
}

/* The decoder locks in the first third; the rest is measured. */
static void decode(const char *name, uint32_t n, cvbs_job_cb job, int skip)
{
    double all = 0;
    uint32_t i, from = n / 3;
    lines = 0;
    for (int r = 0; r < ROUNDS; r++) {
        cvbs_decoder_init(&dec, XC_FEED_FS_HZ, CVBS_NTSC, field, NULL);
        cvbs_decoder_set_low_latency(&dec, 1, NULL);
        cvbs_decoder_set_jobs(&dec, job);
        for (i = 0; i + PULL <= from; i += PULL)
            cvbs_decoder_process(&dec, video + i, PULL);
        dec.skip_render = skip;
        double t = cpu();
        for (; i + PULL <= n; i += PULL)
            cvbs_decoder_process(&dec, video + i, PULL);
        all += cpu() - t;
    }
    report(name, all, (double)(n - from) / XC_FEED_FS_HZ * ROUNDS);
    printf("    lines per round, with the start: %u, locked %d\n", lines / ROUNDS, dec.locked);
}

int main(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    uint8_t *map = fd < 0 ? MAP_FAILED : mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, XC_FEED_PHYS);
    if (map == MAP_FAILED)
        return puts("no memory"), 1;
    uint32_t count = *(volatile uint32_t *)(map + XC_FEED_COUNT_OFF), n = 0, got;
    xc_feed_reader_t feed;
    if (count < XC_FEED_RECORDS)
        return puts("no recording"), 1;
    double t = 0, u;
    for (int r = 0; r < ROUNDS; r++) {
        xc_feed_attach(&feed, map, &count);
        feed.next = count - XC_FEED_RECORDS + 600;
        n = 0;
        while (n + PULL <= MOST) {
            u = cpu();
            got = xc_feed_pull(&feed, chunk, PULL);
            t += cpu() - u;
            if (!got)
                break;
            memcpy(video + n, chunk, got * 2);
            n += got;
        }
    }
    /* The same samples, byte by byte. */
    uint32_t wrong = 0;
    for (uint32_t k = 0; k < n && !feed.clock.missing; k++) {
        const volatile xc_feed_record_t *rec = (const volatile xc_feed_record_t *)map + (count - XC_FEED_RECORDS + 600 + k / 64) % XC_FEED_RECORDS;
        int v = rec->video[k % 64];
        wrong += video[k] != (v == -128 ? -127 : v) * 256;
    }
    printf("samples %u, read wrong %u\n", n, wrong);
    double seconds = (double)n / XC_FEED_FS_HZ;
    printf("recording %.0f ms, missing %u\n", seconds * 1e3, feed.clock.missing);
    report("read the records", t, seconds * ROUNDS);
    decode("find lines, no jobs", n, nothing, 1);
    decode("+ levels, colour phase, job", n, nothing, 0);
    decode("+ make the slot", n, pack, 0);
    xc_draw_open(&writer, words, (uint8_t *)ring, XC_DRAW_FRAMES_PHYS, 48);
    decode("+ write it, ordinary memory", n, put, 0);
    xc_draw_open(&writer, words, map + (XC_DRAW_SLOTS_PHYS - XC_FEED_PHYS), XC_DRAW_FRAMES_PHYS, 48);
    decode("+ write it, shared memory", n, put, 0);

    /* The loop around it: 1750 turns per second were measured live. */
    xc_park_t park = {0};
    struct timespec now, start;
    volatile uint32_t *slow = (volatile uint32_t *)(map + (XC_DRAW_SLOTS_PHYS - XC_FEED_PHYS));
    uint32_t sum = 0, turns = 0;
    clock_gettime(CLOCK_MONOTONIC, &start);
    u = cpu();
    do {
        park.hold = xc_park_step(&park, (const volatile xc_feed_record_t *)map, count - 1000 + turns % 1000, 1);
        for (int i = 0; i < 6; i++)
            sum += slow[i];         /* as many words as the loop reads and writes */
        for (int i = 0; i < 3; i++)
            clock_gettime(CLOCK_MONOTONIC, &now);
        usleep(500);
        turns++;
    } while (now.tv_sec - start.tv_sec + (now.tv_nsec - start.tv_nsec) / 1e9 < 2);
    t = cpu() - u;
    printf("turns per second %u, %.1f us each (%u)\n", turns / 2, t / turns * 1e6, sum & 1);
    report("the loop around, 1750 per second", t / turns * 1750, 1);
    return 0;
}
