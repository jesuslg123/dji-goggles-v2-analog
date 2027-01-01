/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_xc_sum: is it worth adding the products of the radio's two receive rings? A camera signal received twice, with
 * another phase and with fades at different moments, through a floating-point copy of the demodulator's arithmetic and the
 * real decoder. The fades and the noise are made up. probe/test_xc_native_sum.py checks the DSP's kernel itself.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)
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

enum { FIRST, SUM, KNOWN, ALIGNED };
/* cn: dB in 30.72 MHz. hz: fades per second, 0 none. second: level of the second ring. Returns the PSNR in dB. */
static double picture(int how, double cn, double hz, double second)
{
    static cvbs_decoder_t dec;
    gen_t g;
    double n = 1000 * pow(10, -cn / 20) / sqrt(2), past[2][2] = {{0}}, lx = 0, ly = 0;
    int16_t s0 = 0, s1 = 0;

    g_seed = 99;
    g_se = g_px = g_fields = 0;
    gen_init(&g, 30.72e6);
    g.snr_db = 200;
    g.seed = 5;
    g.ntsc = 1;
    cvbs_decoder_init(&dec, 7680000, CVBS_NTSC, score, NULL);
    cvbs_decoder_set_low_latency(&dec, 1, NULL);
    for (uint32_t ch = 0; ch < 120 * 150; ch++) {
        int16_t iq[512], vid[64];
        double t = ch / 120000., a[2] = {1000, 1000 * second}, turn = 1.7 + 6.283185307 * 3 * t;
        double co[2] = {1, cos(turn)}, si[2] = {0, sin(turn)};
        if (hz > 0) {
            a[0] *= fabs(cos(M_PI * hz * t)) + 0.03;
            a[1] *= fabs(cos(M_PI * hz * t + 1.1)) + 0.03;
        }
        gen_iq(&g, iq, 256);
        for (int k = 0; k < 64; k++) {
            double x[2] = {0, 0}, y[2] = {0, 0}, angle;
            int16_t an, out = s1;
            for (int m = 0; m < 2; m++) {
                double v[2][2] = {{0}};
                for (int r = 0; r < 2; r++) {
                    for (int j = 0; j < 2; j++) {
                        double I = iq[2 * (4 * k + 2 * m + j)] / 16384., Q = iq[2 * (4 * k + 2 * m + j) + 1] / 16384.;
                        v[r][0] += a[r] * (I * co[r] - Q * si[r]) + n * noise();
                        v[r][1] += a[r] * (I * si[r] + Q * co[r]) + n * noise();
                    }
                    v[r][0] = floor(v[r][0] / 2);
                    v[r][1] = floor(v[r][1] / 2);
                }
                if (how == ALIGNED) { /* knows phase and level of both */
                    double i = v[1][0] * co[1] + v[1][1] * si[1], q = v[1][1] * co[1] - v[1][0] * si[1];
                    v[0][0] = (a[0] * v[0][0] + a[1] * i) / 1000;
                    v[0][1] = (a[0] * v[0][1] + a[1] * q) / 1000;
                }
                for (int r = 0; r < 2; r++) {
                    if (how == SUM || r == (how == KNOWN && a[1] > a[0])) {
                        x[m] += past[r][0] * v[r][0] + past[r][1] * v[r][1];
                        y[m] += past[r][0] * v[r][1] - past[r][1] * v[r][0];
                    }
                    past[r][0] = v[r][0];
                    past[r][1] = v[r][1];
                }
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
    }
    return g_px ? 10 * log10(255. * 255 * g_px / g_se) : 0;
}

int main(void)
{
    static const double cn[] = {8, 14}, hz[] = {0, 60, 200}, level[] = {1, 0.316};
    printf("PSNR in dB                              first ring   sum   the best one   aligned\n");
    for (int c = 0; c < 2; c++)
        for (int f = 0; f < 4; f++) {
            double rate = f < 3 ? hz[f] : 0, second = level[f == 3], got[4];
            for (int how = 0; how < 4; how++)
                got[how] = picture(how, cn[c], rate, second);
            printf("C/N %2.0f, %3.0f fades/s, second at %3.0f dB %8.1f %8.1f %10.1f %11.1f\n", cn[c], rate,
                   20 * log10(second), got[FIRST], got[SUM], got[KNOWN], got[ALIGNED]);
            CHECK(got[SUM] > got[ALIGNED] - 1.3, "far from the ideal sum");
            CHECK(got[SUM] > got[KNOWN] - 0.6, "worse than one ring");
            if (rate > 0)
                CHECK(got[SUM] > got[FIRST] + 8, "does not help in fades");
            else if (f == 0)
                CHECK(got[SUM] > got[FIRST] + 1, "does not help with equal rings");
        }
    puts(g_fail ? "xc_sum: FAILED" : "xc_sum: ok");
    return g_fail != 0;
}
