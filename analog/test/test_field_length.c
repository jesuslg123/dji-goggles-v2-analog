/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * One field with a line less must not leave a mark. The decoder learns how long each field is, to end one whose vertical
 * sync is missing. Once it had learnt a line too few, it ended every such field just before its sync, never measured it
 * again, and took the source for a progressive one in every second field: those lines were drawn in two rows, over the other field.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main

enum { CHUNK = 384, CUT = 8 };
static const double FRAMES = 24;
static long lines_late, doubled;
static double line_samples, late_from;

static void job(const cvbs_line_job_t *j, const int16_t *sample, void *user)
{
    (void)sample;
    (void)user;
    if ((double)j->t < late_from || (j->flags & CVBS_JOB_COPY))
        return;
    lines_late++;
    doubled += !!(j->flags & CVBS_JOB_PAIR);
}

/* half: half lines since the start. frame: half lines after which the picture repeats; both fields start with the vertical sync. */
static double grey_at(double half, int field, int n)
{
    long h = (long)half;
    double us = (half - (double)h) * 32;
    long f = h % field;
    if (f < 3 * n)
        return us < (f >= n && f < 2 * n ? 27.3 : 2.3) ? -4800 : 0;
    return h % 2 == 0 && us < 4.7 ? -4800 : h % 2 == 0 && us < 10 ? 0 : 6000;
}

/* cut: the field, 0 or 1, that loses a line once; -1 for none */
static void run(int ntsc, int field, int cut, int want_doubled)
{
    static int16_t chunk[CHUNK];
    const int fs = 7680000, n = ntsc ? 6 : 5;
    const double cut_at = (double)((CUT * 2 + cut) * field) + 300;
    int bad;
    line_samples = fs * (ntsc ? 63.5556e-6 : 64e-6);
    late_from = line_samples / 2 * (double)(field * 2 * (CUT + 4));
    lines_late = doubled = 0;
    cvbs_decoder_init(&fast, fs, ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
    cvbs_decoder_set_low_latency(&fast, 1, NULL);
    cvbs_decoder_set_jobs(&fast, job);
    for (long i = 0; (double)i < line_samples / 2 * field * 2 * FRAMES; i += CHUNK) {
        for (int k = 0; k < CHUNK; k++) {
            double half = (double)(i + k) * 2 / line_samples;
            if (cut >= 0 && half >= cut_at)
                half += 2;
            chunk[k] = (int16_t)grey_at(half, field, n);
        }
        cvbs_decoder_process(&fast, chunk, CHUNK);
    }
    bad = lines_late < 4000 || (want_doubled ? doubled < lines_late * 99 / 100 : doubled != 0);
    printf("%s, %d half lines per field, line lost in %2d: %ld of %ld lines in two rows, lengths %d %d%s\n", ntsc ? "NTSC" : "PAL ",
           field, cut, doubled, lines_late, fast.len_k[0], fast.len_k[1], bad ? " FAIL" : "");
    fails += bad;
}

int main(void)
{
    for (int ntsc = 0; ntsc < 2; ntsc++) {
        for (int cut = -1; cut < 2; cut++) {
            run(ntsc, ntsc ? 525 : 625, cut, 0);
            run(ntsc, ntsc ? 524 : 624, cut, 1); /* progressive: every line belongs in two rows */
        }
    }
    puts(fails ? "field_length: FAILED" : "field_length: ok");
    return fails != 0;
}
