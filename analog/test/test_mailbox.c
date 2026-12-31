/* SPDX-License-Identifier: GPL-2.0-only */
/* Host test of include/frame_mailbox.h: a writer thread and a reader thread, no torn frames. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_mailbox.h"

static uint8_t *box;
static int done;

static void *writer(void *arg)
{
    static uint8_t frame[FM_WIDTH * FM_HEIGHT];
    int i;
    (void)arg;
    for (i = 1; i <= 3000; i++) {
        memset(frame, i & 255, sizeof(frame)); /* every byte of a frame carries the same value */
        fm_publish(box, frame, FM_WIDTH, FM_HEIGHT);
        fm_beat(box);
    }
    done = 1;
    return NULL;
}

/* Alternate NTSC/PAL and change both planes on every reuse of each slot. */
static int test_planes(void)
{
    static uint32_t mem[FM_NV12_BYTES / 4];
    static uint8_t y[FM_WIDTH * FM_HEIGHT], uv[FM_UV_BYTES];
    static uint8_t out[sizeof(y)], chroma[sizeof(uv)];
    uint32_t seq = 0;
    int rows, color, i;
    fm_init(mem);
    if (!fm_publish_planes(mem, FM_TOTAL_BYTES, y, uv, FM_WIDTH, 480) ||
        !fm_publish_planes(mem, sizeof(mem), y, uv, FM_WIDTH, 481) ||
        !fm_publish(mem, y, FM_WIDTH, -1))
        return 1;
    for (i = 1; i <= 8; i++) {
        int h = i & 1 ? 480 : 576;
        size_t n = (size_t)h * FM_WIDTH;
        memset(y, i, n);
        memset(uv, 190 - i, n / 2);
        if (fm_publish_planes(mem, sizeof(mem), y, uv, FM_WIDTH, h) ||
            !fm_read_planes(mem, sizeof(mem), out, chroma, &seq, &rows, &color) ||
            seq != (uint32_t)i || !color || rows != h ||
            memcmp(y, out, n) || memcmp(uv, chroma, n / 2))
            return 1;
    }
    if (fm_publish(mem, y, FM_WIDTH, 480) ||
        !fm_read_planes(mem, sizeof(mem), out, chroma, &seq, &rows, &color) ||
        color || rows != 480)
        return 1;
    return 0;
}

int main(void)
{
    static uint8_t got[FM_WIDTH * FM_HEIGHT];
    pthread_t t;
    uint32_t last = 0;
    int reads = 0, torn = 0, i, fails = 0;

    if (test_planes()) { printf("FAIL NV12 mailbox\n"); fails++; }
    box = calloc(1, FM_TOTAL_BYTES);
    if (fm_valid(box)) { printf("FAIL empty box reads as valid\n"); fails++; }
    fm_init(box);
    if (!fm_valid(box)) { printf("FAIL initialised box not valid\n"); fails++; }
    if (fm_read_latest(box, got, &last)) { printf("FAIL read before any frame\n"); fails++; }
    fm_log(box, "hello");
    fm_stats(box, 100, 5, 2, 0);
    pthread_create(&t, NULL, writer, NULL);
    while (!done || fm_read_latest(box, got, &last)) {
        if (fm_read_latest(box, got, &last)) {
            reads++;
            for (i = 1; i < FM_WIDTH * FM_HEIGHT; i++)
                if (got[i] != got[0]) { torn++; break; }
        }
    }
    pthread_join(t, NULL);
    printf("mailbox: %d frames read of 3000 published, %d torn, final seq %u, heartbeat %u\n", reads, torn,
           ((fm_header_t *)box)->seq, ((fm_header_t *)box)->heartbeat);
    if (torn) fails++;
    if (reads < 10) { printf("FAIL too few reads\n"); fails++; }
    if (((fm_header_t *)box)->seq != 3000 || ((fm_header_t *)box)->lines_rendered != 100) { printf("FAIL counters\n"); fails++; }
    printf(fails ? "mailbox FAILED\n" : "mailbox ok\n");
    free(box);
    return fails != 0;
}
