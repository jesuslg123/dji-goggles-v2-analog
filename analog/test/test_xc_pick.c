/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_xc_pick: xc_pick.h alone, and then with a picture: a camera signal received twice, with fades at different moments,
 * through a floating-point copy of the demodulator's arithmetic and the real decoder. The fades and the noise are made up.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#include "xc_pick.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

static xc_feed_record_t g_rec[XC_FEED_RECORDS];
static uint32_t g_seed;

static double noise(void)
{
    double u[2];
    for (int i = 0; i < 2; i++) {
        g_seed = g_seed * 1664525u + 1013904223u;
        u[i] = (g_seed + 0.5) / 4294967296.;
    }
    return sqrt(-2 * log(u[0])) * cos(6.283185307 * u[1]);
}

/* A record as the DSP writes it: `ring` in use, amplitudes a[0] and a[1] of the rings, noise n. */
static void record(uint32_t count, uint32_t ring, const double *a, double n)
{
    xc_feed_record_t *r = &g_rec[count % XC_FEED_RECORDS];
    int s;
    for (s = 0; s < 3; s++) {
        uint32_t of = s < 2 ? ring : 3u - ring;
        double turn = 0.7 * count + s, x = a[of - 1] * cos(turn) + n * noise(), y = a[of - 1] * sin(turn) + n * noise();
        int16_t *to = s < 2 ? r->iq + 2 * s : r->other;
        if (s == 2 && count % XC_PICK_STEP)
            x = y = 32767; /* nobody may read these */
        to[0] = (int16_t)lrint(x);
        to[1] = (int16_t)lrint(y);
    }
    r->pick = count % XC_PICK_STEP ? 77u : ring;
}

/* ms of these levels, one call per ms. */
static uint32_t feed(xc_pick_t *p, uint32_t *count, double first, double second, int ms)
{
    double a[2] = {first, second};
    while (ms-- > 0) {
        uint32_t ring = p->pick ? p->pick : 1u;
        for (int k = 0; k < 120; k++)
            record((*count)++, ring, a, first / 10);
        xc_pick_step(p, g_rec, *count);
    }
    return p->pick;
}

static void test_rules(void)
{
    xc_pick_t p = {0};
    uint32_t n = 0;

    g_seed = 1;
    CHECK(xc_pick_step(&p, g_rec, 0) == 1, "the first ring comes first");
    CHECK(feed(&p, &n, 1000, 100, 50) == 1 && p.changes == 0, "left a stronger ring");
    /* Nearly equal: a change does no harm, but it should be rare. */
    feed(&p, &n, 1000, 1100, 500);
    CHECK(p.changes < 5, "%u changes in 500 ms for 0.8 dB", p.changes);
    CHECK(feed(&p, &n, 1000, 3000, 1) == 2, "stayed on a weak ring");
    CHECK(feed(&p, &n, 1000, 200, 1) == 1, "did not come back");
    n = 0;
    feed(&p, &n, 1000, 100, 1);
    CHECK(p.pick == 1 && p.changes == 0, "kept the state of an older run");
    /* A loop that does not know the second ring writes no 1 or 2: stay on the first. */
    p = (xc_pick_t){0};
    memset(g_rec, 0, sizeof(g_rec));
    CHECK(xc_pick_step(&p, g_rec, 1000) == 1 && xc_pick_step(&p, g_rec, 2000) == 1 && !p.power[1], "moved without levels");
    /* The largest values do not overflow. */
    for (n = 0; n < XC_FEED_RECORDS; n++) {
        memset(g_rec[n].iq, 0x80, sizeof(g_rec[n].iq));
        memset(g_rec[n].other, 0, sizeof(g_rec[n].other));
        g_rec[n].pick = 2;
    }
    p = (xc_pick_t){0};
    CHECK(xc_pick_step(&p, g_rec, 1000) == 2 && p.power[1] > 300000000u, "power %u", p.power[1]);
}

/* ---- with a picture ---- */
static double g_se;
static uint32_t g_px, g_fields;
static void score(const uint8_t *l, int w, int h, void *u)
{
    (void)u;
    if (++g_fields <= 2)
        return;
    for (int y = 16; y < h * 95 / 100; y++)
        for (int x = 20; x < w - 20; x++, g_px++) {
            double e = l[y * w + x] - 255 * gen_picture((double)x / w, (double)y / h);
            g_se += e * e;
        }
}

enum { FIRST, BEST, KNOWN };
/* cn: dB in 30.72 MHz. hz: fades per second, 0 none. Returns the PSNR in dB. */
static double picture(int how, double cn, double hz, uint32_t *changes)
{
    static cvbs_decoder_t dec;
    gen_t g;
    xc_pick_t p = {0};
    double n = 1000 * pow(10, -cn / 20) / sqrt(2), pi = 0, pq = 0, lx = 0, ly = 0;
    int16_t s0 = 0, s1 = 0;
    uint32_t ch, ring = 1, told = 1;

    g_seed = 99;
    g_se = g_px = g_fields = 0;
    gen_init(&g, 30.72e6);
    g.snr_db = 200;
    g.seed = 5;
    g.ntsc = 1;
    cvbs_decoder_init(&dec, 7680000, CVBS_NTSC, score, NULL);
    cvbs_decoder_set_low_latency(&dec, 1, NULL);
    for (ch = 0; ch < 120 * 150; ch++) {
        int16_t iq[512], vid[64];
        double t = ch / 120000., a[2] = {1000, 1000}, turn;
        if (hz > 0) {
            a[0] = 1000 * (fabs(cos(M_PI * hz * t)) + 0.03);
            a[1] = 1000 * (fabs(cos(M_PI * hz * t + 1.1)) + 0.03);
        }
        if (how == KNOWN)
            ring = a[1] > a[0] ? 2 : 1;
        turn = ring == 2 ? 1.7 + 6.283185307 * 3 * t : 0; /* the second ring has another phase */
        gen_iq(&g, iq, 256);
        for (int k = 0; k < 64; k++) {
            double x[2], y[2], angle;
            int16_t an, out = s1;
            for (int m = 0; m < 2; m++) {
                double i = 0, q = 0;
                for (int j = 0; j < 2; j++) {
                    double I = iq[2 * (4 * k + 2 * m + j)] / 16384., Q = iq[2 * (4 * k + 2 * m + j) + 1] / 16384.;
                    i += a[ring - 1] * (I * cos(turn) - Q * sin(turn)) + n * noise();
                    q += a[ring - 1] * (I * sin(turn) + Q * cos(turn)) + n * noise();
                }
                i = floor(i / 2);
                q = floor(q / 2);
                x[m] = pi * i + pq * q;
                y[m] = pi * q - pq * i;
                pi = i;
                pq = q;
            }
            angle = atan2(ly + 2 * y[0] + y[1], lx + 2 * x[0] + x[1]);
            lx = x[1];
            ly = y[1];
            an = (int16_t)lrint(angle / M_PI * 16384);
            if (abs(an - s1) > 6500) { /* despike: the middle one of three */
                int lo = s1 < an ? s1 : an, hi = s1 < an ? an : s1, mid = s0 < lo ? lo : s0 > hi ? hi : s0;
                if (abs(s1 - mid) > 6500)
                    out = (int16_t)mid;
            }
            s0 = s1;
            s1 = an;
            out = (int16_t)((out + 128) >> 8);
            vid[k] = (int16_t)((out > 127 ? 127 : out < -127 ? -127 : out) * 256);
        }
        cvbs_decoder_process(&dec, vid, 64);
        record(ch, ring, a, n);
        if (how == BEST) {
            if (ch % XC_PICK_STEP == 0) /* the DSP takes a new word at a look, for the next chunk */
                ring = told;
            if (ch % 120 == 119) /* the viewer comes by every ms at least */
                told = xc_pick_step(&p, g_rec, ch + 1);
        }
    }
    if (changes)
        *changes = p.changes;
    return g_px ? 10 * log10(255. * 255 * g_px / g_se) : 0;
}

int main(void)
{
    static const double cn[] = {8, 14}, hz[] = {0, 30, 60, 200};
    test_rules();
    printf("PSNR in dB       first ring   xc_pick.h   always the best one\n");
    for (int c = 0; c < 2; c++)
        for (int f = 0; f < 4; f++) {
            uint32_t changes;
            double first = picture(FIRST, cn[c], hz[f], NULL), best = picture(BEST, cn[c], hz[f], &changes);
            double known = picture(KNOWN, cn[c], hz[f], NULL);
            printf("C/N %2.0f, %2.0f fades/s %6.1f %12.1f %12.1f   (%u changes in 150 ms)\n", cn[c], hz[f], first, best, known, changes);
            if (hz[f] > 0 && hz[f] < 100) /* 200 is too fast for it: only shown */
                CHECK(best > first + 6 && best > known - 4, "the choice does not help enough");
            if (hz[f] == 0)
                CHECK(best > first - 0.2, "the choice costs quality without fades");
        }
    puts(g_fail ? "xc_pick: FAILED" : "xc_pick: ok");
    return g_fail != 0;
}
