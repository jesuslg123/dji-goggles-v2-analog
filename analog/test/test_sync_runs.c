/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The decoder takes most samples in runs (take_run() in cvbs_decoder.c). Here it gets the same samples as a second copy of
 * itself built with CVBS_PLAIN_SYNC, which takes one at a time. After every call the whole decoder must be the same, every byte, and so
 * must the jobs. Without arguments: made-up video with all that can go wrong. With them: recordings.
 *
 * usage: test_sync_runs [FILE.raw FS_HZ [pal]]      16-bit samples, as fm_offline takes them
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"

/* The second copy: see the Makefile. */
int plain_init(cvbs_decoder_t *d, int32_t fs_hz, cvbs_standard_t std, cvbs_frame_cb cb, void *user);
void plain_process(cvbs_decoder_t *d, const int16_t *v, int n);

static cvbs_decoder_t runs, plain;
static uint32_t sum[2], jobs[2];
static int which, fails;

static uint32_t seed = 1;
static uint32_t rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
static void add(const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--)
        sum[which] = (sum[which] ^ *b++) * 16777619u;
}
static void on_job(const cvbs_line_job_t *job, const int16_t *sample, void *user)
{
    (void)user;
    jobs[which]++;
    add(job, sizeof(*job));
    if (!(job->flags & CVBS_JOB_COPY))
        add(sample, 32);
}
static void on_frame(const uint8_t *luma, int w, int h, void *user)
{
    (void)user, (void)luma;
    add(&w, sizeof(w));
    add(&h, sizeof(h));
}

static void start(int fs, cvbs_standard_t std, int draw, int live)
{
    memset(&runs, 0, sizeof(runs));
    memset(&plain, 0, sizeof(plain));
    cvbs_decoder_init(&runs, fs, std, on_frame, NULL);
    plain_init(&plain, fs, std, on_frame, NULL);
    for (int k = 0; k < 2; k++) {
        cvbs_decoder_t *d = k ? &plain : &runs;
        cvbs_decoder_set_low_latency(d, live, NULL);
        if (!draw)
            cvbs_decoder_set_jobs(d, on_job);
        sum[k] = jobs[k] = 0;
    }
}

/* All but the picture, which takes long to compare. */
static int same_state(void)
{
    const size_t from = offsetof(cvbs_decoder_t, frame), to = offsetof(cvbs_decoder_t, stale_t);
    return !memcmp(&runs, &plain, from) && !memcmp((char *)&runs + to, (char *)&plain + to, sizeof(runs) - to) &&
           sum[0] == sum[1] && jobs[0] == jobs[1];
}

static int feed(const int16_t *v, long n, int most, const char *name)
{
    static int16_t part[8192];
    for (long i = 0; i < n;) {
        int m = 1 + (int)(rnd() % (uint32_t)most);
        if (m > n - i)
            m = (int)(n - i);
        memcpy(part, v + i, (size_t)m * 2); /* so that a read past the end is not the next samples */
        for (int k = m; k < m + 64 && k < 8192; k++)
            part[k] = CVBS_GAP_SAMPLE;
        which = 0;
        cvbs_decoder_process(&runs, part, m);
        which = 1;
        plain_process(&plain, part, m);
        i += m;
        if (!same_state()) {
            printf("%s: FAIL in the call that ends at sample %ld\n", name, i);
            fails++;
            return 0;
        }
    }
    if (memcmp(&runs, &plain, sizeof(runs))) {
        printf("%s: FAIL, another picture\n", name);
        fails++;
        return 0;
    }
    return 1;
}

/* One field after the other, lines of the given standard, in 16 bits. No more than the sync needs. */
static void video(int16_t *v, long n, int fs, int ntsc, double size, double noise, int bytes)
{
    const double line_us = ntsc ? 63.5556 : 64.0, fsc = ntsc ? 3579545.45 : 4433618.75;
    for (long i = 0; i < n; i++) {
        double t = (double)i / fs, h = t * 1e6 / (line_us / 2), us, x = 0;
        long half = (long)h, f = half % (ntsc ? 525 : 625), k = f / 2;
        us = (h / 2 - (double)(long)(h / 2)) * line_us;
        if (f < 6)
            x = h - (double)half < 0.85 ? -8000 : 0;
        else if (us < 4.7)
            x = -8000;
        else if (us >= 5.3 && us < 7.8 && k > 8)
            x = -4000 * sin(2 * M_PI * fsc * t);
        else if (us >= 10.5 && us < 62 && k > 20)
            x = 9000 + 7000 * sin(us * 0.9 + (double)k * 0.05) + 4000 * sin(2 * M_PI * fsc * t + us * 0.1);
        x = size * (x + noise * ((double)(rnd() % 20001) / 10000 - 1)) - 1000;
        x = x > 32767 ? 32767 : x < -32767 ? -32767 : x;
        v[i] = (int16_t)(bytes ? (int)(x / 256) * 256 : x);
    }
}

enum { CLEAN, PAUSES, SHORT_GAPS, JUMPS, LOST, SLIPS, NEAR, KINDS };
static const char *const kind_name[KINDS] = {"clean", "pauses", "short gaps", "level jumps", "signal lost", "slips", "near the threshold"};

static void spoil(int16_t *v, long n, int fs, int kind, double size)
{
    long i, k;
    if (kind == PAUSES)
        for (i = fs / 97; i + fs / 300 < n; i += fs / 50)
            for (k = 0; k < fs / 333; k++)
                v[i + k] = CVBS_GAP_SAMPLE;
    if (kind == SHORT_GAPS)
        for (i = 5000; i + 200 < n; i += 1 + rnd() % 3000)
            for (k = rnd() % 60; k >= 0; k--)
                v[i + k] = CVBS_GAP_SAMPLE;
    if (kind == JUMPS)
        for (i = fs / 40; i < n; i++) {
            long step = i / (fs / 40) % 4;
            int32_t x = v[i];
            x = step == 1 ? x + 9000 : step == 2 ? x / 3 : step == 3 ? x - 9000 : x;
            if (v[i] != CVBS_GAP_SAMPLE)
                v[i] = (int16_t)(x > 32767 ? 32767 : x < -32767 ? -32767 : x);
        }
    if (kind == LOST)
        for (i = n / 4; i < n * 3 / 4; i++)
            v[i] = (int16_t)(i < n / 3 ? (int)(rnd() % 65535) - 32767 : i < n / 2 ? 3000 : -(int)(rnd() % 32767));
    if (kind == NEAR) { /* flat pieces and slow ramps a few steps from the threshold, where the filter just does or does not cross it */
        const int32_t thr = (int32_t)(-4000 * size) - 1000;
        for (i = fs / 60; i + 600 < n; i += 40 + rnd() % 900) {
            int32_t x = thr + (int32_t)(rnd() % 400) - 100, slope = (int32_t)(rnd() % 5) - 2;
            for (k = 20 + rnd() % 200; k >= 0; k--)
                v[i + k] = (int16_t)(x + slope * k / 2 + (int32_t)(rnd() % 7));
        }
    }
    if (kind == SLIPS)
        for (i = 20000; i + 9000 < n; i += 9000 + rnd() % 60000) {
            long cut = 1 + rnd() % 900;
            memmove(v + i, v + i + cut, (size_t)(n - i - cut) * 2);
        }
}

static int recording(const char *path, int fs, int pal)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f) / 2) <= 0 || fseek(f, 0, SEEK_SET))
        return printf("cannot read %s\n", path), 1;
    int16_t *v = malloc((size_t)n * 2);
    n = v ? (long)fread(v, 2, (size_t)n, f) : 0;
    fclose(f);
    start(fs, pal ? CVBS_PAL : CVBS_NTSC, 0, 1);
    if (feed(v, n, 8000, path))
        printf("%s: %ld samples the same, %u jobs, %u fields, %u locks lost\n", path, n, jobs[0], runs.fields, runs.lock_losses);
    free(v);
    return fails != 0 || n == 0;
}

int main(int argc, char **argv)
{
    static const int rates[] = {5120000, 7680000, 8000000 /* PAL lines of 512 samples */, 10240000, 15360000};
    static const double noises[] = {0, 1500, 5000, 14000};
    static const int chunks[] = {8000, 700, 9};
    static int16_t v[15360000 / 8];
    unsigned cases = 0, all_jobs = 0, unlocked = 0;

    if (argc >= 3)
        return recording(argv[1], atoi(argv[2]), argc > 3);
    for (int r = 0; r < 5; r++)
        for (int z = 0; z < 4; z++)
            for (int kind = 0; kind < KINDS; kind++) {
                char name[100];
                int ntsc = (r + z + kind) & 1 && rates[r] != 8000000, draw = (z + kind) % 5 == 0, live = (r + kind) % 7 != 0;
                long n = rates[r] / 8;
                snprintf(name, sizeof(name), "%s %.2f Msps noise %.0f, %s%s%s", ntsc ? "NTSC" : "PAL", rates[r] / 1e6,
                         noises[z], kind_name[kind], draw ? ", drawn" : "", live ? "" : ", not live");
                double size = z == 1 ? 1.6 : z == 2 ? 0.4 : 1;
                video(v, n, rates[r], ntsc, size, noises[z], kind & 1);
                spoil(v, n, rates[r], kind, size);
                start(rates[r], ntsc ? CVBS_NTSC : CVBS_PAL, draw, live);
                feed(v, n, chunks[(z + kind) % 3], name);
                cases++;
                all_jobs += jobs[0];
                unlocked += runs.lock_losses;
            }
    printf("%u cases, %u jobs, %u locks lost\n", cases, all_jobs, unlocked);
    if (all_jobs < 50000 || unlocked < 20)
        puts("FAIL: the cases test too little"), fails++;
    puts(fails ? "sync_runs: FAILED" : "sync_runs: ok");
    return fails != 0;
}
