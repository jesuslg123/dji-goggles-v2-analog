/* SPDX-License-Identifier: GPL-2.0-only */
/* cvbs_line_draw.c: draw one line job. Plain integers, one value at a time: see cvbs_line_job.h and cvbs_big.h. */
#include "cvbs_big.h"

/* An array element after the mixer is up to 10 samples late, and the filters run in blocks of 8. */
enum { ROOM = CVBS_JOB_SAMPLES + 48 };

static int32_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static int32_t sat8(int32_t v) { return v > 127 ? 127 : v < -128 ? -128 : v; }
static int32_t byte(int32_t v) { return v > 255 ? 255 : v < 0 ? 0 : v; }
/* Q15 product, rounded, and cut. The factors here are never both -32768. */
static int32_t mulr(int32_t a, int32_t b) { return (a * b + 16384) >> 15; }
static int32_t mulc(int32_t a, int32_t b) { return (a * b) >> 15; }

/* a + (b - a) * f / 256 */
static int32_t blend(int32_t a, int32_t b, int32_t f) { return (a * (256 - f) + b * f + 128) >> 8; }

/* Where the pixels are. The places are rounded to 1/256 sample from the first pixel of each group. */
typedef struct { int width, split, group; int32_t step; } grid_t;

/* Sample of a pixel, Q16. Big pictures have no step: their width takes CVBS_BIG_SAMPLES. */
static int32_t place(const grid_t *g, int i)
{
    int32_t n = i * CVBS_BIG_SAMPLES;
    return g->step ? i * g->step : (n / g->width) * 65536 + (n % g->width) * 65536 / g->width;
}

/* Pixels i to i + apart * (n - 1), between two levels each. */
static void between(const grid_t *g, const cvbs_line_job_t *j, const uint8_t *level, int i, int n, int apart, uint8_t *out)
{
    int32_t start = place(g, i), pos = j->sub + start;
    int k;
    for (k = 0; k < n; k++) {
        int32_t p = ((pos >> 8) & 255) + ((place(g, i + k * apart) - start + 128) >> 8);
        const uint8_t *l = &level[(pos >> 16) + (p >> 8)];
        out[k] = (uint8_t)blend(l[0], l[1], p & 255);
    }
}

/* Pixels of the group that starts at i: a group ends where the line's first part ends, and with the line. */
static int group(const grid_t *g, int i, int n)
{
    int end = i < g->split ? g->split : g->width;
    return i + n > end ? end - i : n;
}

static void luma(const cvbs_line_job_t *j, const grid_t *g, const int16_t *x, uint8_t *out)
{
    uint8_t level[ROOM];
    int32_t before = 0, cur = 0, next, m = j->notch_apart;
    int i, n;

    /* `cur` is the luma at sample i, with its neighbours for the peaking. */
    for (i = -2; i <= j->count + 1; i++) {
        next = x[i + 1];
        next = sat16(next - mulr(sat16(next - ((x[i + 1 - m] + x[i + 1 + m]) >> 1)), j->notch_side));
        if (i >= 0) {
            int32_t y = sat16(cur + mulc(sat16(cur - ((before + next) >> 1)), 6144));
            level[i] = (uint8_t)byte(mulc((y - j->blank) >> 1, j->gain));
        }
        before = cur;
        cur = next;
    }
    for (i = 0; i < g->width; i += n) {
        n = group(g, i, g->group);
        between(g, j, level, i, n, 1, out + i);
    }
}

/* Without the notch the subcarrier is still there, and it swings past 0..255. So the levels stay wide until
 * the end. This follows render_line_fast_buf() in cvbs_decoder.c. */
static void luma_plain(const cvbs_line_job_t *j, const grid_t *g, const int16_t *x, uint8_t *out)
{
    int16_t level[ROOM];
    int i;
    for (i = 0; i <= j->count; i++) {
        int32_t v = ((x[i < j->count ? i : j->count - 1] - j->blank) * j->gain) >> 16;
        level[i] = (int16_t)(v > 8192 ? 8192 : v < -8192 ? -8192 : v);
    }
    for (i = 0; i < g->width; i++) {
        int32_t pos = j->sub + place(g, i);
        const int16_t *l = &level[pos >> 16];
        out[i] = (uint8_t)byte(l[0] + mulc(l[1] - l[0], (pos & 0xffff) >> 1));
    }
}

/* Two phasors turn eight samples at a time, so eight pairs go round. */
static void mix(const cvbs_line_job_t *j, const int16_t *x, const int16_t *sine, int16_t *u, int16_t *v)
{
    int32_t s[8], c[8], sr, cr, m = j->notch_apart;
    int i, n = (j->count + 11 + 7) & ~7;

    cvbs_job_sincos(sine, 8u * j->turn, &sr, &cr);
    for (i = 0; i < n; i++) {
        const int16_t *p = x - 5 + i;
        int32_t chroma = mulr(sat16(p[0] - ((p[-m] + p[m]) >> 1)), j->notch_side);
        int32_t *sn = &s[i & 7], *cs = &c[i & 7], t;
        if (i < 8 || (i >= CVBS_JOB_RESEED && i < CVBS_JOB_RESEED + 8))
            cvbs_job_sincos(sine, j->phase + (uint32_t)i * j->turn, sn, cs);
        u[i] = (int16_t)mulr(chroma, *sn);
        v[i] = (int16_t)mulr(chroma, *cs);
        t = sat16(mulr(*sn, cr) + mulr(*cs, sr));
        *cs = sat16(mulr(*cs, cr) - mulr(*sn, sr));
        *sn = t;
    }
}

/* 8x4 box as five means of two, 1, 1, 2, 2 and 4 apart. Then notch, gain, and bytes around 128. */
static void chroma(const cvbs_line_job_t *j, int16_t *x, int32_t gain, uint8_t *out)
{
    static const int apart[5] = {1, 1, 2, 2, 4};
    int i, k, m = j->image_apart, n = j->count + 1, all = (n + 10 + 7) & ~7;
    int16_t *z = x + 10;

    for (k = 0; k < 5; k++)
        for (i = all - 1; i >= 0; i--)
            x[i] = (int16_t)((x[i] + (i < apart[k] ? 0 : x[i - apart[k]]) + (k & 1)) >> 1);
    for (i = 0; i < n; i++) {
        int32_t c = z[i];
        if (m) {
            int32_t around = (z[i < m ? i + m : i - m] + z[i + m < n ? i + m : i - m]) >> 1;
            c = sat16(c - mulr(sat16(c - around), j->image_side));
        }
        out[i] = (uint8_t)(128 + sat8(mulr(c, gain)));
    }
}

static void color(const cvbs_line_job_t *j, const grid_t *g, const uint8_t *in, uint8_t *before, uint8_t *out)
{
    int i, k, n;
    for (i = 0; i < g->width; i += 2 * n) {
        uint8_t c[8];
        n = group(g, i, 16) / 2;
        between(g, j, in, i, n, 2, c);
        for (k = 0; k < n; k++) {
            int32_t o = j->flags & CVBS_JOB_COMB ? (c[k] + before[i / 2 + k]) >> 1 : c[k];
            before[i / 2 + k] = c[k];
            out[i + 2 * k] = (uint8_t)(o < 16 ? 16 : o > 240 ? 240 : o);
        }
    }
}

/* luma and uv: one row of each. */
static void line(const cvbs_line_job_t *job, const grid_t *g, const int16_t *sample, const int16_t *sine,
                 uint8_t *before_u, uint8_t *before_v, uint8_t *row, uint8_t *uv)
{
    int i;
    if (job->flags & CVBS_JOB_COLOR) {
        int16_t u[ROOM], v[ROOM];
        uint8_t b[ROOM];
        luma(job, g, sample, row);
        mix(job, sample, sine, u, v);
        chroma(job, u, job->scale_cb, b);
        color(job, g, b, before_u, uv);
        chroma(job, v, job->scale_cr, b);
        color(job, g, b, before_v, uv + 1);
    } else {
        luma_plain(job, g, sample, row);
        for (i = 0; i < g->width; i++)
            uv[i] = 128;
    }
}

void cvbs_job_draw(const cvbs_line_job_t *job, const int16_t *sample, const int16_t *sine,
                   cvbs_job_state_t *state, uint8_t *frame, uint8_t *frame_uv, int stride)
{
    uint8_t *row = frame + (long)job->row * stride, *pair = frame + (long)(job->row ^ 1) * stride;
    uint8_t *uv = frame_uv + (long)(job->row >> 1) * stride;
    const grid_t g = {CVBS_JOB_WIDTH, CVBS_JOB_WIDTH, 16, job->step};
    int i;

    if (job->flags & CVBS_JOB_COPY) {
        for (i = 0; i < CVBS_JOB_WIDTH; i++)
            row[i] = pair[i];
        return;
    }
    if (job->count < 1 || job->count > CVBS_JOB_SAMPLES)
        return;
    line(job, &g, sample, sine, state->u, state->v, row, uv);
    if (job->flags & CVBS_JOB_PAIR)
        for (i = 0; i < CVBS_JOB_WIDTH; i++)
            pair[i] = row[i];
}

/* part quarters of `now`, and the rest of `old`, as means of two, each rounded down. */
static uint8_t mean(uint8_t old, uint8_t now, int part)
{
    int half = (old + now) >> 1;
    return (uint8_t)(part == 0 ? old : part == 1 ? (old + half) >> 1 : part == 2 ? half : part == 3 ? (half + now) >> 1 : now);
}

void cvbs_big_draw(const cvbs_line_job_t *job, const int16_t *sample, const int16_t *sine, cvbs_big_state_t *state,
                   int size, const cvbs_big_rows_t *rows, uint8_t *frame, uint8_t *frame_uv, int stride)
{
    const grid_t g = {CVBS_BIG_PIXELS(size), cvbs_big_split[size], 8, 0};
    uint8_t row[CVBS_BIG_WIDTH], uv[CVBS_BIG_WIDTH];
    int i, k;

    if (job->count < 1 || job->count > CVBS_JOB_SAMPLES)
        return;
    line(job, &g, sample, sine, state->u, state->v, row, uv);
    for (k = 0; k < rows->luma; k++)
        for (i = 0; i < g.width; i++)
            frame[(long)rows->luma_row[k] * stride + i] = mean(state->luma[i], row[i], rows->luma_part[k]);
    for (k = 0; k < rows->uv; k++)
        for (i = 0; i < g.width; i++)
            frame_uv[(long)rows->uv_row[k] * stride + i] = mean(state->uv[i], uv[i], rows->uv_part[k]);
    for (i = 0; i < g.width; i++) {
        state->luma[i] = row[i];
        state->uv[i] = uv[i];
    }
}
