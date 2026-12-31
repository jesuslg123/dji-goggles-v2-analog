/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_xc_park: xc_park.h against a simulated radio. With the search on, the gain jumps every
 * 20 to 80 ms, as measured; parked, the level stays. The DSP obeys up to 13 ms late: it looks
 * once a lap, and a search in progress ends first.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xc_park.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

static xc_feed_record_t *g_rec;
static uint32_t g_n;

static double rnd(double a, double b)
{
    return a + (b - a) * (double)rand() / RAND_MAX;
}

/* One ms of records of a constant-envelope signal with this rms of I and Q. */
static void one_ms(double rms)
{
    int k, s;
    for (k = 0; k < 120; k++, g_n++)
        for (s = 0; s < 2; s++) {
            double a = rnd(0, 6.2831853), r = rms * 1.41421356;
            g_rec[g_n % XC_FEED_RECORDS].iq[2 * s] = (int16_t)lrint(r * cos(a));
            g_rec[g_n % XC_FEED_RECORDS].iq[2 * s + 1] = (int16_t)lrint(r * sin(a));
        }
}

/* Feed ms of a level. Returns the answer at the end. */
static uint32_t feed(xc_park_t *p, double rms, int ms, int locked)
{
    uint32_t hold = 0;
    while (ms-- > 0) {
        one_ms(rms);
        hold = xc_park_step(p, g_rec, g_n, locked);
    }
    return hold;
}

static void test_rules(void)
{
    xc_park_t p = {0};
    int k;

    g_n = 0;
    CHECK(xc_park_step(&p, g_rec, 0, 0) == 0, "no records");
    CHECK(feed(&p, 5, 200, 0) == 0, "parked at 5 rms");
    CHECK(feed(&p, 40, 200, 1) == 0, "parked at 40 rms");
    CHECK(feed(&p, 80, 1, 0) == 1, "not parked at 80 rms");
    CHECK(fabs(sqrt(p.power) - 80) < 2, "power %u", p.power);
    CHECK(feed(&p, 80, 20000, 1) == 1 && p.holds == 1, "let go at a good level");
    CHECK(feed(&p, 20, 2000, 1) == 1, "let go at 20 rms: still a picture");
    /* A short fade is not a loss. */
    for (k = 0; k < 100; k++) {
        CHECK(feed(&p, 3, 8, 1) == 1, "let go in a fade of 8 ms");
        feed(&p, 80, 2, 1);
    }
    CHECK(feed(&p, 3, 9, 1) == 1 && feed(&p, 3, 3, 1) == 0 && p.lows == 1, "kept a silent level");
    CHECK(feed(&p, 300, 2, 0) == 1, "a new good level is taken at once");
    /* A strong level without a picture: 1 s, then the search gets 100 ms. */
    CHECK(feed(&p, 300, 990, 0) == 1, "let go too early");
    CHECK(feed(&p, 300, 20, 0) == 0 && p.blinds == 1, "kept without a picture");
    CHECK(feed(&p, 300, 85, 0) == 0, "parked again before the search could work");
    CHECK(feed(&p, 300, 20, 0) == 1, "not parked again");
    /* The loop starts again: its count goes back. */
    g_n = 0;
    feed(&p, 5, 2, 0);
    CHECK(p.hold == 0 && p.holds == 0, "kept the state of an older run");
    /* The largest values do not overflow, and the count may wrap. */
    for (k = 0; k < (int)XC_FEED_RECORDS; k++)
        memset(g_rec[k].iq, 0x80, sizeof(g_rec[k].iq));
    p = (xc_park_t){0};
    CHECK(xc_park_step(&p, g_rec, 1000, 0) == 1 && p.power > 1000000000u, "power %u", p.power);
}

/* Some seconds with the radio. Returns the ms spent under 5 rms, where the kernel is silent. */
static int live(int use, int seed, double fade, int length, xc_park_t *p)
{
    double level = 3, next = 0;
    int ms, dsp = 0, due = -1, parked_at = 0, silent = 0, lock = 0;

    srand((unsigned)seed);
    *p = (xc_park_t){0};
    g_n = 0;
    for (ms = 0; ms < length; ms++) {
        int want;
        double now;
        if (!dsp && ms >= next) {
            /* The spread seen with the search on: 1 in 12 under 10 rms. */
            level = rnd(0, 12) < 1 ? rnd(2, 10) : exp(rnd(log(30), log(3000)));
            next = ms + rnd(20, 80);
        }
        /* The camera moves: a slow fade that a frozen gain does not follow. */
        now = level * (dsp ? exp(-fade * (ms - parked_at) / 7000) : 1);
        one_ms(now);
        lock = now >= 5 ? lock + 1 : 0;
        silent += now < 5;
        want = (int)xc_park_step(p, g_rec, g_n, lock > 40);
        if (!use)
            want = p->hold = ms > 100; /* parked once, blindly, as the first loop did */
        if (want != dsp && due < 0)
            due = ms + (int)rnd(0, 13);
        if (due >= 0 && ms >= due) {
            dsp = want;
            parked_at = ms;
            due = -1;
        }
    }
    return silent;
}

static void test_live(void)
{
    int seed, blind = 0;
    for (seed = 1; seed <= 20; seed++) {
        xc_park_t p;
        int still = live(1, seed, 0, 60000, &p), moving = live(1, seed, 6, 60000, &p);
        CHECK(still < 300, "seed %d: silent %d ms of 60 s", seed, still);
        CHECK(moving < 1500, "seed %d: silent %d ms of 60 s with fades", seed, moving);
    }
    for (seed = 1; seed <= 400; seed++) {
        xc_park_t p;
        blind += live(0, seed, 0, 1000, &p) > 800;
        CHECK(live(1, seed, 0, 1000, &p) < 200, "seed %d: a second mostly silent", seed);
    }
    CHECK(blind > 0, "the old way never failed: the simulation proves nothing");
    printf("parked blindly: %d of 400 runs stay silent; with xc_park.h none\n", blind);
}

int main(void)
{
    g_rec = calloc(XC_FEED_RECORDS, sizeof(*g_rec));
    if (!g_rec)
        return 1;
    test_rules();
    test_live();
    puts(g_fail ? "xc_park: FAILED" : "xc_park: ok");
    return g_fail != 0;
}
