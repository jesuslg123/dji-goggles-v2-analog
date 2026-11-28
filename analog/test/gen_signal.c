#include "gen_signal.h"

#include <math.h>

#define HALF_LINE_S 32e-6
#define HSYNC_S 4.7e-6
#define EQ_S 2.35e-6
#define BROAD_LOW_S (HALF_LINE_S - HSYNC_S)
#define ACT_START_S 10.5e-6
#define ACT_LEN_S 52e-6

double gen_picture(double x, double y)
{
    if (y < 0.5) /* 8 grey bars */
        return floor(x * 8.0) / 7.0;
    if (y < 0.75) /* horizontal ramp */
        return x;
    /* black with a white box */
    return (x > 0.3 && x < 0.7 && y > 0.8 && y < 0.95) ? 1.0 : 0.0;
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
    g->half_line = 1240; /* start a few half-lines before field 1 vsync */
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

/*
 * PAL (BT.470) vertical interval, as half-line indices h = 2*(line-1) + half:
 *   field 1: pre-eq 1245..1249, broad 0..4,     post-eq 5..9
 *   field 2: pre-eq 620..624,   broad 625..629, post-eq 630..634
 * Active lines: field 1 lines 23..310, field 2 lines 336..623 (whole lines).
 */
static double cvbs_at(long h, double t)
{
    int line = (int)(h / 2) + 1;
    int half = (int)(h % 2);
    double tau = half * HALF_LINE_S + t; /* time since line start */
    int row = -1;

    if ((h >= 1245 && h <= 1249) || (h >= 5 && h <= 9) || (h >= 620 && h <= 624) ||
        (h >= 630 && h <= 634))
        return t < EQ_S ? -0.3 : 0.0;
    if ((h >= 0 && h <= 4) || (h >= 625 && h <= 629))
        return t < BROAD_LOW_S ? -0.3 : 0.0;

    if (tau < HSYNC_S)
        return -0.3;

    if (line >= 23 && line <= 310)
        row = 2 * (line - 23);
    else if (line >= 336 && line <= 623)
        row = 2 * (line - 336) + 1;
    if (row < 0 || tau < ACT_START_S || tau >= ACT_START_S + ACT_LEN_S)
        return 0.0;
    return 0.7 * gen_picture((tau - ACT_START_S) / ACT_LEN_S, row / 576.0);
}

void gen_iq(gen_t *g, int16_t *iq, int n)
{
    const double dt = 1.0 / g->fs;
    const double amp = 0.5;
    const double sigma = amp / sqrt(2.0) * pow(10.0, -g->snr_db / 20.0);
    int k;

    for (k = 0; k < n; k++) {
        double v = cvbs_at(g->half_line, g->t_line);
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
        if (g->t_line >= HALF_LINE_S) {
            g->t_line -= HALF_LINE_S;
            g->half_line = (g->half_line + 1) % 1250;
        }
    }
}
