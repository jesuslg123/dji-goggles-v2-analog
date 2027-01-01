/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sim_gain_flight: made-up flights, to compare gain rules: a fixed gain, DJI's rule as read from its firmware
 * (docs/gain-control.md, simplified) and ours, the real xc_gain.h fed with records.
 *
 * The level comes from distance, two-path fading, turns of the head and obstacles; the radio clips at 4,000. The
 * absolute level is not known: each flight is made at several. This shows how the rules behave, not how pictures look.
 * DJI's rule aims lower on purpose, for another kind of signal: only its number of changes says something here. The ideal
 * knows each ms beforehand and changes for free: more than that the limits of the gain do not allow.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "xc_gain.h"

#define SECONDS 120
#define FLIGHTS 6
#define OFFSETS 5
enum { FIXED_0, FIXED_20, FIXED_40, DJI_FAST, DJI_SLOW, OURS, IDEAL, RULES };
static const char *NAME[RULES] = {"fixed 0", "fixed 20", "fixed 40", "DJI, fast mode", "DJI, slow mode", "ours", "ideal (cheats)"};
typedef struct { double clipped, high, low, good; uint32_t changes, ms, most_per_minute; int deaf; } result_t;

static uint32_t seed;
static double rnd(void)
{
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) / 16777216.0;
}
static double normal(void) { return sqrt(-2 * log(rnd() + 1e-9)) * cos(6.2831853 * rnd()); }

/* dB for each ms at gain 0, without the offset. */
static void fly(double *db, int flight)
{
    double gx[2] = {0, 0}, turn = 0, wall = 0;
    int turn_ms = 0, wall_ms = 0;
    seed = 1234567u + (uint32_t)flight * 7919u;
    for (int ms = 0; ms < SECONDS * 1000; ms++) {
        double t = ms / 1000.0, far = 40.0 + 80.0 * flight, d;
        /* on the table for 10 s, then out and back twice, passing close by */
        d = t < 10 ? 2 : 3 + far * pow(sin((t - 10) / (SECONDS - 10) * 6.2831853), 2);
        double speed = t < 10 ? 0.05 : 15, keep = exp(-speed / 0.052 / 1000 * 3);
        for (int i = 0; i < 2; i++)
            gx[i] = keep * gx[i] + sqrt(1 - keep * keep) * normal();
        double k = d < 30 ? 8 : 3; /* direct against reflected */
        double re = sqrt(k / (k + 1)) + gx[0] * sqrt(0.5 / (k + 1)), im = gx[1] * sqrt(0.5 / (k + 1));
        if (turn_ms-- <= 0) {
            turn = turn > 0 ? 0 : 6 + 12 * rnd();
            turn_ms = (int)(turn > 0 ? 300 + 1700 * rnd() : 1500 + 6000 * rnd());
        }
        if (wall_ms-- <= 0) {
            wall = wall > 0 || t < 12 ? 0 : 10 + 15 * rnd();
            wall_ms = (int)(wall > 0 ? 200 + 1500 * rnd() : 4000 + 12000 * rnd());
        }
        db[ms] = -20 * log10(d) + 10 * log10(re * re + im * im + 1e-6) - turn - wall;
    }
}

/* What the radio gives for a carrier of this mean square before clipping: mean square, and the share of clipped pairs. */
static void clip_level(double p, double *power, double *share)
{
    static double cosines[16], sines[16];
    double a = sqrt(2 * p), sum = 0;
    int over = 0;
    for (int i = 0; i < 16 && cosines[0] == 0; i++)
        sines[i] = sin((i + 0.5) * 1.5707963 / 16);
    for (int i = 0; i < 16 && cosines[15 - i] == 0; i++)
        cosines[15 - i] = sines[i];
    if (a < 3900) {
        *power = p;
        *share = 0;
        return;
    }
    for (int i = 0; i < 16; i++) {
        double c = a * cosines[i], s = a * sines[i];
        over += c >= 3900 || s >= 3900;
        c = c > 4000 ? 4000 : c;
        s = s > 4000 ? 4000 : s;
        sum += c * c + s * s;
    }
    *power = sum / 32;
    *share = over / 16.0;
}

static int dji(int gain, double power, int fast)
{
    double e = 10 * log10(16000.0) - 10 * log10(power + 1); /* its target is about 16 thousand */
    int error = (int)lrint(e), step;
    if (fast)
        step = error < -18 ? -30 : error;
    else
        step = error >= 6 ? 3 : error >= 3 ? 1 : error >= -2 ? 0 : error >= -5 ? -3 : -6;
    gain += step;
    return gain > 60 ? 60 : gain < -45 ? -45 : gain;
}

static void run(const double *db, double offset, int rule, result_t *r)
{
    static xc_feed_record_t rec[XC_FEED_RECORDS];
    xc_gain_t g = {0};
    uint32_t n = 1000, minute = 0, wait = 0;
    int gain = rule == FIXED_0 ? 0 : rule == FIXED_40 ? 40 : 20;

    xc_gain_start(&g, n);
    for (int ms = 0; ms < SECONDS * 1000; ms++) {
        double power, share, p = pow(10, (db[ms] + offset + gain) / 10);
        int new_gain = gain;
        if (rule == IDEAL) {
            gain = new_gain = (int)lrint(fmin(XC_GAIN_MOST, fmax(XC_GAIN_LEAST, 58 - db[ms] - offset)));
            p = pow(10, (db[ms] + offset + gain) / 10);
        }
        clip_level(p, &power, &share);
        r->ms++;
        r->clipped += share >= 0.1;
        r->high += share < 0.1 && power > XC_GAIN_HIGH;
        r->low += power < XC_GAIN_LOW;
        r->good += power >= XC_GAIN_LOW && share < 0.1 && power <= XC_GAIN_HIGH;
        n += 120;
        if (rule == OURS) {
            double a = sqrt(2 * p);
            for (uint32_t k = 0; k < XC_GAIN_LOOK_RECORDS; k++) { /* only those it reads */
                xc_feed_record_t *to = &rec[(n - 2 - 4 * k) % XC_FEED_RECORDS];
                for (int s = 0; s < 2; s++) {
                    double w = 6.2831853 * rnd(), i = a * cos(w) + 4 * normal(), q = a * sin(w) + 4 * normal();
                    to->iq[2 * s] = (int16_t)(i > 4000 ? 4000 : i < -4000 ? -4000 : i);
                    to->iq[2 * s + 1] = (int16_t)(q > 4000 ? 4000 : q < -4000 ? -4000 : q);
                }
            }
            if (xc_gain_step(&g, rec, n))
                new_gain = g.gain;
            if (g.deaf > r->deaf)
                r->deaf = g.deaf;
        } else if ((rule == DJI_FAST || rule == DJI_SLOW) && ms % 10 == 9 && ms >= (int)wait) {
            new_gain = dji(gain, power, rule == DJI_FAST);
            if (new_gain != gain)
                wait = (uint32_t)ms + 5;
        }
        if (new_gain != gain) {
            r->changes++;
            minute++;
            gain = new_gain;
        }
        if (ms % 60000 == 59999) {
            if (minute > r->most_per_minute)
                r->most_per_minute = minute;
            minute = 0;
        }
    }
}

int main(void)
{
    static double db[SECONDS * 1000];
    static result_t r[RULES], by_level[OFFSETS][RULES];
    /* Level at 1 m and gain 0, in dB: from nearly clipped by itself to 40 dB less. */
    static const double offset[OFFSETS] = {70, 60, 50, 40, 30};
    double best = 0;
    int bad = 0;

    for (int f = 0; f < FLIGHTS; f++) {
        fly(db, f);
        for (int o = 0; o < OFFSETS; o++)
            for (int k = 0; k < RULES; k++)
                {
                result_t was = r[k];
                run(db, offset[o], k, &r[k]);
                by_level[o][k].good += r[k].good - was.good;
                by_level[o][k].ms += r[k].ms - was.ms;
            }
    }
    printf("%d flights of %d s at %d levels each\n", FLIGHTS, SECONDS, OFFSETS);
    printf("%-16s %8s %8s %8s %8s %12s %8s %14s\n", "gain", "clipped", "high", "good", "low", "changes/min", "most", "lost at 5 ms");
    for (int k = 0; k < RULES; k++) {
        double ms = r[k].ms, per_minute = r[k].changes * 60000.0 / ms;
        printf("%-16s %7.1f%% %7.1f%% %7.1f%% %7.1f%% %12.1f %8u %13.2f%%\n", NAME[k], 100 * r[k].clipped / ms, 100 * r[k].high / ms,
               100 * r[k].good / ms, 100 * r[k].low / ms, per_minute, r[k].most_per_minute, per_minute * 5 / 600);
        if (k < OURS && r[k].good > best)
            best = r[k].good;
    }
    puts("\nTime in the good zone, by level at 1 m with gain 0:");
    for (int o = 0; o < OFFSETS; o++) {
        printf("%3.0f dB:", offset[o]);
        for (int k = 0; k < RULES; k++)
            printf("  %s %.0f%%", NAME[k], 100 * by_level[o][k].good / by_level[o][k].ms);
        puts("");
    }
    printf("\nours: most changes in a row that seemed not to work: %d (3 would end it)\n", r[OURS].deaf);
    if (r[OURS].deaf >= 3 || r[OURS].good < best || r[OURS].changes * 60000.0 / r[OURS].ms > 40 || r[OURS].clipped > 0.03 * r[OURS].ms)
        bad = 1;
    puts(bad ? "gain flight: FAILED" : "gain flight: ok");
    return bad;
}
