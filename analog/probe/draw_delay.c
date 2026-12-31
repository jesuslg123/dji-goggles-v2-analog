/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * How long after a line's last sample left core #0 is the line drawn? While the video runs, find the samples of a finished
 * slot in the records of core #0. The record and the slot's end both carry the radio's timer (3.25 MHz, down).
 * Only reads what the viewer maps. Ends by itself. usage: draw_delay [LOOKS]
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "xc_draw.h"
#include "xc_feed.h"

enum { RECORDS = 1500, MOST = 2000 };
static uint32_t copy[RECORDS][XC_FEED_LOAD / 4] __attribute__((aligned(16)));
static uint8_t video[RECORDS * 64];
static xc_draw_slot_t slot;
static double found[MOST];

static int up(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Time from the record with the line's last sample to the end of the slot, or below 0 if it is not there. */
static double delay(const xc_draw_slot_t *s, uint32_t end, uint32_t records)
{
    uint8_t line[256];
    uint32_t i, last;
    const uint8_t *p;
    for (i = 0; i < 8; i++)
        memcpy(line + 32 * i, s->sample[i][0], 32);
    p = memmem(video, records * 64, line + XC_DRAW_BEFORE, 200);
    if (!p)
        return -1;
    last = (uint32_t)(p - video) + XC_DRAW_COUNT + 29u;
    if (last >= records * 64)
        return -1;
    return (double)(int32_t)(copy[last / 64][17] - end) / 3.25; /* [17]: the header's timer */
}

int main(int argc, char **argv)
{
    int looks = argc > 1 ? atoi(argv[1]) : 300, n = 0, missed = 0, k;
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    const uint8_t *m = fd < 0 ? MAP_FAILED : mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ, MAP_SHARED, fd, XC_FEED_PHYS);
    if (m == MAP_FAILED || looks < 1 || looks > MOST)
        return puts("no memory"), 1;
    const volatile uint32_t *words = (const volatile uint32_t *)(const void *)(m + (XC_DRAW_WORDS_PHYS - XC_FEED_PHYS));
    const volatile uint32_t *times = (const volatile uint32_t *)(const void *)(m + (XC_DRAW_TIMES_PHYS - XC_FEED_PHYS));
    const volatile uint32_t *count = (const volatile uint32_t *)(const void *)(m + XC_FEED_COUNT_OFF);
    const volatile xc_feed_record_t *rec = (const volatile xc_feed_record_t *)(const void *)m;
    for (k = 0; k < looks; k++) {
        uint32_t done = words[XC_DRAW_DONE], at = (done - 1u) % XC_DRAW_SLOTS, i, end, newest;
        usleep(17300);
        done = words[XC_DRAW_DONE];
        at = (done - 1u) % XC_DRAW_SLOTS;
        for (i = 0; i < sizeof(slot) / 4; i++)
            ((uint32_t *)&slot)[i] = ((const volatile uint32_t *)(const void *)(m + (XC_DRAW_SLOTS_PHYS - XC_FEED_PHYS)))[at * 192u + i];
        end = times[2 * at + 1];
        newest = *count - 2u;
        for (i = 0; i < RECORDS; i++) {
            xc_feed_load(copy[i], &rec[(newest - RECORDS + 1u + i) % XC_FEED_RECORDS]);
            memcpy(video + 64 * i, copy[i], 64);
        }
        if (slot.number != done || slot.kind != XC_DRAW_LINE)
            continue;
        double d = delay(&slot, end, RECORDS);
        if (d < 0)
            missed++;
        else
            found[n++] = d;
    }
    qsort(found, (size_t)n, sizeof(found[0]), up);
    printf("lines %d, not found %d\n", n, missed);
    if (n)
        printf("us from the last sample's record to the drawn line: least %.0f, half %.0f, 95 %% %.0f, 99 %% %.0f, most %.0f\n", found[0],
               found[n / 2], found[n * 95 / 100], found[n * 99 / 100], found[n - 1]);
    return 0;
}
