/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The vertical sync in noise: each line must go to the row that it has in the clean picture. Without noise the look at the
 * means (find_weak_vsync) must change nothing. The picture is plain grey: with black next to white, noise breaks the
 * horizontal lock first, and that is another matter. One stretch of noise says little, from 40 to 99 %, so each case is the mean of
 * SEEDS stretches, with our own random numbers: the same on every computer. Before this look at the means: 86, 30, 14 and 94 %.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main

enum { LINES = 4096, CHUNK = 384, SEEDS = 12 };
static int row[LINES], truth[LINES];
static double line_samples;

static void job(const cvbs_line_job_t *j, const int16_t *sample, void *user)
{
    long i = (long)(j->t / line_samples);
    (void)sample;
    (void)user;
    if (!(j->flags & CVBS_JOB_COPY) && i < LINES)
        row[i] = j->row + 1;
}

/* Interlaced, with the short pulses before and after the long ones */
static double grey_at(double t, int ntsc)
{
    double x = t * 2e6 / (ntsc ? 63.5556 : 64.0), us;
    long h = (long)x, f = h % (ntsc ? 525 : 625);
    int n = ntsc ? 6 : 5;
    us = (x - (double)h) * 32;
    if (f < 3 * n)
        return us < (f >= n && f < 2 * n ? 27.3 : 2.3) ? -4800 : 0;
    /* from here on whole lines; they start at the even half lines of the frame */
    return h % 2 == 0 && us < 4.7 ? -4800 : h % 2 == 0 && us < 10 ? 0 : 6000;
}

static uint32_t random_state;
static double gauss(void)
{
    double a = -6;
    for (int i = 0; i < 12; i++) {
        random_state = random_state * 1664525u + 1013904223u;
        a += random_state / 4294967296.0;
    }
    return a;
}

static void run(int fs, int ntsc, double noise, uint32_t seed)
{
    static int16_t chunk[CHUNK];
    long n = (long)(line_samples * (double)LINES);
    memset(row, 0, sizeof(row));
    random_state = seed;
    cvbs_decoder_init(&fast, fs, ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
    cvbs_decoder_set_low_latency(&fast, 1, NULL);
    cvbs_decoder_set_jobs(&fast, job);
    for (long i = 0; i + CHUNK <= n; i += CHUNK) {
        for (int k = 0; k < CHUNK; k++) {
            double v = grey_at((double)(i + k) / (double)fs, ntsc) + (noise > 0 ? noise * gauss() : 0);
            chunk[k] = (int16_t)(v > 32512 ? 32512 : v < -32512 ? -32512 : v);
        }
        cvbs_decoder_process(&fast, chunk, CHUNK);
    }
}

int main(void)
{
    static const struct { int fs, ntsc, noise, least; } cases[] = {
        {7680000, 1, 3000, 80}, {7680000, 1, 4500, 60}, {7680000, 1, 5000, 65}, {9600000, 0, 4500, 90}};
    for (int z = 0; z < 4; z++) {
        int all = 0, right = 0;
        line_samples = cases[z].fs * (cases[z].ntsc ? 63.5556e-6 : 64e-6);
        run(cases[z].fs, cases[z].ntsc, 0, 0);
        memcpy(truth, row, sizeof(row));
        for (uint32_t seed = 1; seed <= SEEDS; seed++) {
            run(cases[z].fs, cases[z].ntsc, cases[z].noise, seed);
            for (int i = LINES / 4; i < LINES - 1; i++) {
                if (truth[i]) {
                    all++;
                    right += row[i - 1] == truth[i] || row[i] == truth[i] || row[i + 1] == truth[i];
                }
            }
        }
        right = all ? 100 * right / all : 0;
        printf("%s noise %d: %d %% of %d lines in their row%s\n", cases[z].ntsc ? "NTSC" : "PAL ", cases[z].noise, right, all,
               right < cases[z].least || all < 2000 * SEEDS ? " FAIL" : "");
        fails += right < cases[z].least || all < 2000 * SEEDS;
    }
    puts(fails ? "weak_vsync: FAILED" : "weak_vsync: ok");
    return fails != 0;
}
