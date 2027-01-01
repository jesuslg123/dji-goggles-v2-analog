/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The 8 and 16-bit renderer (src/cvbs_fast_neon.h) against the 32-bit one: the same video goes
 * to two decoders, and the pictures must agree to within a few levels. Without NEON both are the
 * same code. Includes the decoder so that it can turn the fast renderer off.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/cvbs_decoder.c"

static cvbs_decoder_t fast, slow;
static int fails;
static int interlaced;
static double fine_size = 0.08, fine_hz = 1.7e6, fine_more = 1 / 300.0; /* the pattern on the luma, and how it rises down the picture */

/* Bars with a fine pattern on the luma, full colour, noise, and clipping when size is large. */
static int16_t signal_at(double t, int ntsc, double size)
{
    static const double bars[8][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0},
                                      {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
    double line_us = ntsc ? 63.5556 : 64.0, x = t * 1e6 / line_us, v = 0;
    long line = (long)x;
    double us = (x - (double)line) * line_us, w = 2 * M_PI * (ntsc ? 3579545.45 : 4433618.75) * t + 0.7;
    double white = ntsc ? 20000 : 18666.7, alt = line & 1 ? -1 : 1;
    int k = (int)(line % (ntsc ? 262 : 312));

    if (interlaced) { /* fields of 262.5 or 312.5 lines: every second one starts half a line later */
        long h = (long)(2 * x), f = h % (ntsc ? 525 : 625);
        k = (int)(f / 2);
        if (f < 6)
            return (int16_t)(size * (2 * x - (double)h < 0.85 ? -8000 : 0) + 500);
        if (k < 3)
            k = 3;
    }
    if (k < 3) {
        v = us < line_us * 0.85 ? -8000 : 0;
    } else if (us < 4.7) {
        v = -8000;
    } else if (us >= 5.3 && us < 7.8 && k >= 8) {
        v = ntsc ? -0.2 * white * sin(w) : 0.2 * white * (-sin(w) + alt * cos(w)) * 0.70710678;
    } else if (us >= 10.5 && us < 62 && k >= 20) {
        const double *c = bars[(int)((us - 10.5) / 51.5 * 8) & 7];
        double y = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2];
        v = white * (0.85 * y + 0.05 + fine_size * sin(2 * M_PI * fine_hz * t * (1 + k * fine_more)) +
                     0.45 * (c[2] - y) * sin(w) + 0.7 * (c[0] - y) * (ntsc ? 1 : alt) * cos(w));
    }
    v = size * (v + (double)(rand() % 801 - 400)) + 500;
    return (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v);
}

static void compare(const char *what, const uint8_t *a, const uint8_t *b, long n, double most_rms)
{
    double sum = 0;
    long i, far = 0;
    int most = 0;
    for (i = 0; i < n; i++) {
        int e = abs(a[i] - b[i]);
        sum += e * e;
        far += e > 8;
        if (e > most)
            most = e;
    }
    sum = sqrt(sum / (double)n);
    printf("  %s rms %.2f most %d, %.2f %% over 8", what, sum, most, 100.0 * (double)far / (double)n);
    if (sum > most_rms || far * 100 > n) {
        printf(" FAIL");
        fails++;
    }
}

int main(void)
{
    static const int rates[] = {7680000, 9600000, 10240000, 15360000};
    static const double sizes[] = {0.06, 0.5, 1.0, 1.5};
    static int16_t chunk[4096];
    int ntsc, r, z;

    for (ntsc = 0; ntsc < 2; ntsc++) {
        for (r = 0; r < 4; r++) {
            for (z = 0; z < 4; z++) {
                long i, n = rates[r] / 14;
                int fill = 0;
                cvbs_decoder_init(&fast, rates[r], ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
                cvbs_decoder_init(&slow, rates[r], ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
                cvbs_decoder_set_low_latency(&fast, 1, NULL);
                cvbs_decoder_set_low_latency(&slow, 1, NULL);
                slow.fast_ok = 0;
                srand(1);
                for (i = 0; i < n; i++) {
                    chunk[fill++] = signal_at((double)i / rates[r], ntsc, sizes[z]);
                    if (fill == 4096 || i == n - 1) {
                        cvbs_decoder_process(&fast, chunk, fill);
                        cvbs_decoder_process(&slow, chunk, fill);
                        fill = 0;
                    }
                }
                printf("%s %5.2f Msps size %.2f fast=%d:", ntsc ? "NTSC" : "PAL ", rates[r] / 1e6, sizes[z],
                       fast.fast_ok);
                compare("luma", fast.frame, slow.frame, (long)CVBS_OUT_WIDTH * fast.height, 1.5);
                compare("colour", fast.frame_uv, slow.frame_uv, (long)CVBS_OUT_WIDTH * fast.height / 2, 1.5);
                /* PAL at 7.68 Msps too: its subcarrier is seen folded. */
                if (slow.color_locked != 1 || fast.color_lines != slow.color_lines ||
                    (slow.color_lines < 500 && slow.color_locked) || fast.fast_ok != (rates[r] < 15000000)) {
                    printf(" FAIL: colour lines %u and %u", fast.color_lines, slow.color_lines);
                    fails++;
                }
                printf("\n");
            }
        }
    }
    puts(fails ? "fast_render: FAILED" : "fast_render: ok");
    return fails != 0;
}
