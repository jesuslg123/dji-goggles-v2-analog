/* SPDX-License-Identifier: GPL-2.0-only */
/* test_xc_gain: the rule of xc_gain.h against a carrier of constant amplitude that clips at 4,000. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xc_gain.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)
static xc_feed_record_t *g_rec;
static uint32_t g_n;
static int g_radio;   /* the gain the radio has */
static int g_ignores; /* the radio does not obey */
static uint32_t g_last_change;

static int16_t clip(double v)
{
    return (int16_t)lrint(v > 4000 ? 4000 : v < -4000 ? -4000 : v);
}

/* ms of a signal with this level in dB (10 log10 of the mean square) at gain 0. Returns the changes made. */
static int run(xc_gain_t *g, double level, int ms)
{
    uint32_t before = g->changes;
    while (ms-- > 0) {
        double r = sqrt(2 * pow(10, (level + g_radio) / 10));
        g_n += 80; /* the rule looks only at the last ones */
        for (int k = 0; k < 40; k++, g_n++)
            for (int s = 0; s < 2; s++) {
                double a = 6.2831853 * rand() / RAND_MAX;
                g_rec[g_n % XC_FEED_RECORDS].iq[2 * s] = clip(r * cos(a));
                g_rec[g_n % XC_FEED_RECORDS].iq[2 * s + 1] = clip(r * sin(a));
            }
        if (xc_gain_step(g, g_rec, g_n)) {
            if (!g_ignores)
                g_radio = g->gain;
            g_last_change = g_n;
        }
    }
    return (int)(g->changes - before);
}

static void begin(xc_gain_t *g)
{
    memset(g, 0, sizeof(*g));
    g_n = 1000;
    g_ignores = 0;
    xc_gain_start(g, g_n);
    g_radio = g->gain;
}

static int in_zone(double level)
{
    double p = pow(10, (level + g_radio) / 10);
    return p >= XC_GAIN_LOW * 0.97 && p <= XC_GAIN_HIGH * 1.03;
}

int main(void)
{
    xc_gain_t g;
    int k, n;

    g_rec = calloc(XC_FEED_RECORDS, sizeof(*g_rec));
    if (!g_rec)
        return 1;

    for (k = 0; k <= 400; k++) { /* the dB against the real thing */
        double r = k / 10.0;
        int got = xc_gain_db(1000, (uint32_t)lrint(1000 * pow(10, r / 10)));
        CHECK(fabs(got - r) < 0.53 || (k > 395 && got == 40), "%.1f dB became %d", r, got);
    }
    CHECK(xc_gain_db(5000, 1000) == 0 && xc_gain_db(0, 4000000000u) == 40, "ends of the dB");

    /* Every level from the most to the least that the limits can reach: in the zone within 4 s, few changes, then rest. */
    for (double level = 96; level >= 14; level -= 0.5) {
        begin(&g);
        n = run(&g, level, 4500);
        CHECK(in_zone(level), "level %.1f ends at gain %d", level, g_radio);
        CHECK(n <= 3, "level %.1f took %d changes", level, n);
        CHECK(run(&g, level, 1000) == 0, "level %.1f: not at rest", level);
        CHECK(g.deaf == 0, "level %.1f: thought deaf", level);
    }

    /* In the zone nothing happens, at both edges and for long. */
    begin(&g);
    CHECK(run(&g, 65.8 - 20, 5000) == 0 && run(&g, 50.3 - 20, 5000) == 0, "changed inside the zone");

    /* How fast. Down: not under 40 ms, and within 80. Then not before 200 ms. */
    begin(&g);
    run(&g, 38, 500);
    CHECK(run(&g, 52, 38) == 0, "down after less than 4 measurements");
    CHECK(run(&g, 52, 42) == 1 && g_radio == 8, "not down by 12 in 80 ms: gain %d", g_radio);
    begin(&g);
    run(&g, 38, 500);
    k = 0;
    while (g.changes < 1 && k++ < 200)
        run(&g, 85, 1);
    uint32_t first = g_last_change;
    while (g.changes < 2 && k++ < 800)
        run(&g, 85, 1);
    CHECK(g_last_change - first >= 24000 && g_last_change - first <= 27000, "second step after %.1f ms", (g_last_change - first) / 120.0);
    /* Up: after a second. */
    begin(&g);
    run(&g, 38, 500);
    CHECK(run(&g, 24, 980) == 0, "up too early");
    /* The measurement on the edge of the fade counts as the highest: then it goes up by less, but into the zone. */
    CHECK(run(&g, 24, 60) == 1 && g_radio > 25 && g_radio <= 32 && in_zone(24), "not up after a second: gain %d", g_radio);

    /* Short things change nothing: peaks of 20 ms (they touch 3 measurements at most), and fades of 900 ms, again and again. */
    begin(&g);
    run(&g, 38, 500);
    for (k = 0; k < 20; k++) {
        CHECK(run(&g, 65, 20) == 0, "a peak of 20 ms");
        CHECK(run(&g, 38, 60) == 0, "after the peak");
    }
    for (k = 0; k < 10; k++) {
        CHECK(run(&g, 5, 900) == 0, "a fade of 900 ms");
        CHECK(run(&g, 38, 40) == 0, "after the fade");
    }

    /* The signal is gone: up to the limit, stay there without asking again. It comes back strong. */
    begin(&g);
    run(&g, 38, 500);
    n = run(&g, -20, 6000);
    CHECK(g_radio == XC_GAIN_MOST && n == 2, "lost: gain %d after %d changes", g_radio, n);
    CHECK(run(&g, -20, 5000) == 0, "asks again at the limit");
    run(&g, 60, 600);
    CHECK(in_zone(60), "back: gain %d", g_radio);
    /* Too strong even for the least gain. */
    begin(&g);
    run(&g, 120, 5000);
    CHECK(g_radio == XC_GAIN_LEAST && run(&g, 120, 2000) == 0, "lower limit: %d", g_radio);

    /* A radio that does not obey is noticed after three changes. One that does is not blamed. */
    begin(&g);
    g_radio = 0;
    g_ignores = 1;
    run(&g, 45, 6000);
    CHECK(g.deaf >= 2, "not noticed: %d", g.deaf);

    /* A new tuning: the gain of the start, nothing of before counts. */
    begin(&g);
    run(&g, 24, 990);
    n = (int)g.changes;
    xc_gain_start(&g, g_n);
    g_radio = g.gain;
    CHECK(g.gain == XC_GAIN_START && run(&g, 24, 990) == 0 && (int)g.changes == n, "the old second still counted");

    /* The loop starts again, its count goes back; and the count may wrap. */
    begin(&g);
    run(&g, 38, 300);
    g_n = 0;
    CHECK(run(&g, 38, 500) == 0 && fabs(10 * log10(g.power) - 58) < 0.3, "after a new start: power %u", g.power);
    g_n = 0xFFFFFFFFu - 60000u;
    xc_gain_start(&g, g_n);
    g_radio = g.gain;
    CHECK(run(&g, 38, 900) == 0 && run(&g, 24, 1100) == 1, "the count wrapped");
    /* The largest values. */
    memset(g_rec, 0x80, XC_FEED_RECORDS * sizeof(*g_rec));
    begin(&g);
    for (k = 0; k < 30; k++, g_n += 120)
        xc_gain_step(&g, g_rec, g_n);
    CHECK(g.power > 1000000000u && g.clipped == 160, "largest values: %u", g.power);

    /* Missing observations cannot count toward a continuous second of low level. */
    begin(&g);
    run(&g, 38, 500);
    g_n += 240000;
    CHECK(run(&g, 24, 50) == 0, "slept through the low interval");
    CHECK(run(&g, 24, 1010) == 1, "low interval after waking");

    /* But short sleeps, as a busy viewer has them, must not keep it from going up. */
    begin(&g);
    run(&g, 38, 500);
    for (k = 0; k < 12 && !g.changes; k++) {
        run(&g, 24, 200);
        g_n += 1800;
    }
    CHECK(g.changes == 1 && k >= 5 && k <= 7, "15 ms of sleep every 200 ms: %u changes after %d", g.changes, k);

    /* A radio that obeys 60 ms late is not blamed. */
    begin(&g);
    for (k = 0; k < 8; k++) {
        double level = k % 2 ? 46 - g.gain : 68 - g.gain; /* too low, too high */
        for (n = 0; n < 1500; n++) {
            uint32_t was = g.changes;
            int old = g_radio;
            run(&g, level, 1);
            if (g.changes != was) {
                int new_gain = g_radio;
                g_radio = old;
                run(&g, level, 60);
                g_radio = new_gain;
                break;
            }
        }
        run(&g, level, 200);
        CHECK(g.changes == (uint32_t)k + 1 && g.deaf == 0, "late radio blamed: change %d, deaf %d", k, g.deaf);
    }

    /* A viewer that sleeps for 50 ms now and then only measures less often. */
    begin(&g);
    for (k = 0; k < 200; k++) {
        g_n += 6000;
        run(&g, 38, 3);
    }
    CHECK(g.changes == 0, "sleeping changed the gain");
    free(g_rec);
    printf("xc_gain: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
