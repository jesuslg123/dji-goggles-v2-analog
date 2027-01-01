/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * gain_set: look at the radio's gain, or set it once, for the trials of docs/gain-control.md.
 *
 *   gain_set look [SECONDS]                 only reads: a line whenever something changed, and one each second
 *   gain_set send GAIN NF S0 S1 S2 S3       with DJI's command 0x605; NF and the four state words: what `look` showed before
 *   gain_set set GAIN NF S0 S1 S2 S3        by writing the four gain words
 *
 * Then it watches for a second what the change does. It changes nothing but the gain, at most 12 away from the gain that is there, and only if the viewer runs with the
 * link search parked, the radio is silent and on NF, and the state is the one given. Needs a go-ahead on the goggles.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gain_radio.h"
#include "xc_feed.h"

#ifndef FOLLOW_MS
#define FOLLOW_MS 1000
#endif

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static uint32_t level(const volatile uint8_t *map)
{
    const volatile xc_feed_record_t *r = (const volatile xc_feed_record_t *)(const volatile void *)map;
    uint32_t started = *(const volatile uint32_t *)(const volatile void *)(map + XC_FEED_COUNT_OFF), n, i;
    uint64_t sum = 0;
    if (started < 512)
        return 0;
    for (n = 0; n < 80; n++)
        for (i = 0; i < 4; i++) {
            int32_t v = r[(started - 2u - 4u * n) % XC_FEED_RECORDS].iq[i];
            sum += (uint32_t)(v * v);
        }
    return (uint32_t)(sum / 320);
}

static void show(double t, const gain_table_t *g, uint32_t hold, uint32_t power)
{
    printf("%8.3f nf %u bandwidth %u silent %u state %u %u %u %u wait %u gain %d %d %d %d parked %u power %u\n", t, g->nf,
           g->bandwidth, g->silent, g->state[0], g->state[1], g->state[2], g->state[3], g->wait, g->gain[0], g->gain[1],
           g->gain[2], g->gain[3], hold, power);
    fflush(stdout);
}

/* What the change does: 0 if the radio took the gain and is still silent. */
static int follow(const volatile uint32_t *page, const volatile uint32_t *words, const volatile uint8_t *map, int gain)
{
    double t0 = now_s(), at = 0, took = -1, waited = 0, before = 0;
    uint32_t least = level(map), now;
    gain_table_t t;
    do {
        usleep(1000);
        at = now_s() - t0;
        t = gain_radio_read(page);
        now = level(map);
        least = now < least ? now : least;
        if (t.wait)
            waited += at - before;
        before = at;
        if (took < 0 && t.gain[0] == gain && t.gain[1] == gain)
            took = at;
        if (t.silent != 1) {
            show(at, &t, words[XC_FEED_HOLD_OFF / 4], now);
            fputs("gain_set: THE SILENCE MARK IS NOT 1. SWITCH THE GOGGLES OFF NOW.\n", stderr);
            return 1;
        }
    } while (at < FOLLOW_MS / 1000.0);
    show(at, &t, words[XC_FEED_HOLD_OFF / 4], now);
    if (took < 0) {
        fputs("gain_set: the gain words did not change\n", stderr);
        return 1;
    }
    printf("gain there after %.0f ms, radio busy for %.0f ms, lowest power %u\n", took * 1000, waited * 1000, least);
    if (t.gain[0] != gain || t.gain[1] != gain) {
        fputs("gain_set: somebody else changed the gain again\n", stderr);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    int send = argc == 8 && strcmp(argv[1], "send") == 0;
    int set = send || (argc == 8 && strcmp(argv[1], "set") == 0), look = (argc == 2 || argc == 3) && strcmp(argv[1], "look") == 0;
    long v[6] = {0};
    int i, fd, was;
    gain_radio_t r = {0};
    gain_table_t t;
    volatile uint8_t *map;
    volatile uint32_t *words;
    uint32_t count;
    void *m;

    for (i = 2; i < argc && (set || look); i++) {
        char *end;
        v[i - 2] = strtol(argv[i], &end, 10);
        if (end == argv[i] || *end)
            set = look = 0;
    }
    if (look && (v[0] < 0 || v[0] > 600))
        look = 0;
    for (i = 1; i < 6 && set; i++)
        if (v[i] < 0 || v[i] > 65535)
            set = 0;
    if (!set && !look) {
        fputs("usage: gain_set look [SECONDS] | gain_set send|set GAIN NF S0 S1 S2 S3\n", stderr);
        return 2;
    }
    r.page = gain_radio_map();
    fd = open(GAIN_MEMORY, O_RDONLY | O_SYNC);
    m = fd < 0 ? MAP_FAILED : mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ, MAP_SHARED, fd, (off_t)XC_FEED_PHYS);
    if (!r.page || m == MAP_FAILED) {
        fputs("gain_set: cannot map the memory\n", stderr);
        return 1;
    }
    map = (volatile uint8_t *)m;
    words = (volatile uint32_t *)(volatile void *)map;

    if (look) {
        double t0 = now_s(), last = -1;
        gain_table_t before;
        memset(&before, 0, sizeof(before));
        do {
            double at = now_s() - t0;
            t = gain_radio_read(r.page);
            if (last < 0 || at - last >= 1 || memcmp(t.gain, before.gain, sizeof(t.gain)) || memcmp(t.state, before.state, sizeof(t.state)) ||
                t.nf != before.nf || t.silent != before.silent) {
                show(at, &t, words[XC_FEED_HOLD_OFF / 4], level(map));
                last = at;
            }
            before = t;
            usleep(2000);
        } while (now_s() - t0 < (double)v[0]);
        return 0;
    }

    r.nf = (uint16_t)v[1];
    r.two = send;
    for (i = 0; i < 4; i++)
        r.state[i] = (uint16_t)v[2 + i];
    count = words[XC_FEED_COUNT_OFF / 4];
    usleep(20000);
    t = gain_radio_read(r.page);
    was = t.gain[0];
    if (words[XC_FEED_COUNT_OFF / 4] == count)
        r.why = "the DSP writes no records: is the viewer running?";
    else if (words[XC_FEED_HOLD_OFF / 4] != 1)
        r.why = "the link search is not parked";
    else if (v[0] < GAIN_SET_LEAST || v[0] > GAIN_SET_MOST)
        r.why = "outside the limits";
    else if (was < GAIN_SET_LEAST || was > GAIN_SET_MOST)
        r.why = "original gain cannot be restored by this tool";
    else if (v[0] - was > 12 || was - v[0] > 12)
        r.why = "more than 12 away from the gain that is there";
    else {
        show(0, &t, 1, level(map));
        if ((send ? gain_radio_send : gain_radio_set)(&r, (int)v[0], &was) == GAIN_OK) {
            printf("%s. To undo: gain_set %s %d %ld %ld %ld %ld %ld\n", send ? "sent" : "written", argv[1], was, v[1], v[2], v[3],
                   v[4], v[5]);
            fflush(stdout);
            return follow(r.page, words, map, (int)v[0]);
        }
    }
    fprintf(stderr, "gain_set: refused: %s\n", r.why);
    return 1;
}
