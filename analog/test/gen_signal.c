/* SPDX-License-Identifier: GPL-2.0-only */
#include "gen_signal.h"

#include <math.h>

#define HSYNC_S 4.7e-6

/* Per-standard timing (BT.470 PAL, SMPTE 170M NTSC), half-line indices h = 2*(line-1) + half. */
struct gen_std {
    double half_line_s, eq_s, act_start_s, act_len_s;
    double sync, white;     /* levels relative to blanking (0) */
    long half_lines;        /* per frame */
    long eq1[2][2], br[2][2], eq2[2][2]; /* [field][from,to] half-line ranges */
    int act_first[2], act_last[2];        /* active lines per field */
    int height;
};

static const struct gen_std stds[2] = {
    /* PAL: field 1 pre-eq 1245..1249, broad 0..4, post-eq 5..9; field 2 620..624, 625..629, 630..634 */
    {32e-6, 2.35e-6, 10.5e-6, 52e-6, -0.3, 0.7, 1250,
     {{1245, 1249}, {620, 624}}, {{0, 4}, {625, 629}}, {{5, 9}, {630, 634}},
     {23, 336}, {310, 623}, 576},
    /* NTSC: field 1 pre-eq lines 1-3 (h 0..5), broad 4-6 (6..11), post-eq 7-9 (12..17);
       field 2 starts mid-line 263: pre-eq 525..530, broad 531..536, post-eq 537..542.
       Levels: sync -40 IRE, white +100 IRE (no setup), scaled to 0.286 / 0.714. */
    {143.0 / 4.5e6, 2.3e-6, 9.4e-6, 52.66e-6, -0.286, 0.714, 1050, /* exact: H = 4.5 MHz / 286 */
     {{0, 5}, {525, 530}}, {{6, 11}, {531, 536}}, {{12, 17}, {537, 542}},
     {21, 284}, {260, 523}, 480},
};

static int in_range(long h, const long r[2]) { return h >= r[0] && h <= r[1]; }

/* Frame height used for the 1-line stripes at the bottom (field-order check). */
static int g_rows = 576;

void gen_set_rows(int rows) { g_rows = rows; }

double gen_picture(double x, double y)
{
    if (y >= 0.96) /* alternating 1-line stripes: a field swap inverts them */
        return ((int)(y * g_rows + 0.5) & 1) ? 1.0 : 0.0;
    if (y < 0.5) /* 8 grey bars */
        return floor(x * 8.0) / 7.0;
    if (y < 0.75) /* horizontal ramp */
        return x;
    /* black with a white box */
    return (x > 0.3 && x < 0.7 && y > 0.8 && y < 0.95) ? 1.0 : 0.0;
}

double gen_shown(double x, double y, int rows)
{
    if (rows == 576)
        x = (10.17 + x * 52.66 - 10.5) / 52; /* us in the line: what is shown, and what the camera sends */
    return x < 0 || x >= 1 ? 0 : gen_picture(x, y);
}

void gen_init(gen_t *g, double fs)
{
    g->fs = fs;
    g->dev_hz = 6e6;
    g->offset_hz = 300e3;
    g->snr_db = 25.0;
    g->audio_amp = 0.1;
    g->invert = 0;
    g->seed = 12345;
    g->phase = 0;
    g->t_line = 0;
    g->ntsc = 0;
    g->progressive = 0;
    g->half_line = -1; /* chosen on the first gen_iq() call, a few half-lines before field 1 vsync */
    g->audio_phase = 0;
}

static double urand(gen_t *g)
{
    /* xorshift32 */
    uint32_t x = g->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g->seed = x;
    return (x + 0.5) / 4294967296.0;
}

static double grand(gen_t *g)
{
    double u1 = urand(g), u2 = urand(g);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

static double cvbs_at(const struct gen_std *s, long h, double t)
{
    int line = (int)(h / 2) + 1;
    int half = (int)(h % 2);
    double tau = half * s->half_line_s + t; /* time since line start */
    int f, row = -1;

    for (f = 0; f < 2; f++) {
        if (in_range(h, s->eq1[f]) || in_range(h, s->eq2[f]))
            return t < s->eq_s ? s->sync : 0.0;
        if (in_range(h, s->br[f]))
            return t < s->half_line_s - HSYNC_S ? s->sync : 0.0;
    }
    if (tau < HSYNC_S)
        return s->sync;

    for (f = 0; f < 2; f++)
        if (line >= s->act_first[f] && line <= s->act_last[f])
            row = 2 * (line - s->act_first[f]) + f;
    if (row < 0 || tau < s->act_start_s || tau >= s->act_start_s + s->act_len_s)
        return 0.0;
    return s->white * gen_picture((tau - s->act_start_s) / s->act_len_s, row / (double)s->height);
}

void gen_iq(gen_t *g, int16_t *iq, int n)
{
    const double dt = 1.0 / g->fs;
    const double amp = 0.5;
    const double sigma = amp / sqrt(2.0) * pow(10.0, -g->snr_db / 20.0);
    int k;

    const struct gen_std *s = &stds[g->ntsc ? 1 : 0];
    const long wrap_half_lines = g->progressive ? ((s->half_lines / 2) & ~1L) : s->half_lines;

    if (g->half_line < 0)
        g->half_line = wrap_half_lines - 10;
    gen_set_rows(s->height);
    for (k = 0; k < n; k++) {
        double v = cvbs_at(s, g->half_line, g->t_line);
        double f, i, q;

        v += g->audio_amp * sin(g->audio_phase);
        g->audio_phase = fmod(g->audio_phase + 2.0 * M_PI * 6.5e6 * dt, 2.0 * M_PI);

        f = g->offset_hz + (g->invert ? -1.0 : 1.0) * g->dev_hz * v;
        g->phase = fmod(g->phase + 2.0 * M_PI * f * dt, 2.0 * M_PI);

        i = amp * cos(g->phase) + sigma * grand(g);
        q = amp * sin(g->phase) + sigma * grand(g);
        i = fmax(-1.0, fmin(32767.0 / 32768.0, i));
        q = fmax(-1.0, fmin(32767.0 / 32768.0, q));
        iq[2 * k] = (int16_t)lrint(i * 32768.0);
        iq[2 * k + 1] = (int16_t)lrint(q * 32768.0);

        g->t_line += dt;
        if (g->t_line >= s->half_line_s) {
            g->t_line -= s->half_line_s;
            g->half_line = (g->half_line + 1) % wrap_half_lines;
        }
    }
}
