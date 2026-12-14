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

int main(void)
{
    static uint8_t got[FM_WIDTH * FM_HEIGHT];
    pthread_t t;
    uint32_t last = 0;
    int reads = 0, torn = 0, i, fails = 0;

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
