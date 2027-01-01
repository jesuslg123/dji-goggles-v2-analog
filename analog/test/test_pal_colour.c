/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Is there colour with a PAL camera at 7.68 Msps, where the subcarrier lies above half the rate?
 * Colour bars -> FM -> channel filter and noise -> the demodulator (kmod/analog_neon.c, whose bytes the first
 * XC4500 gives too) -> 8 bits, as in its records -> the decoder. NTSC goes the same way, to compare.
 * With a file name it also writes the last picture there: 720 x 576 x 1.5 bytes, NV12.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main
#include "analog_neon.h"

enum { TAPS = 31 };
static cvbs_decoder_t dec;
static double h[TAPS], past[2][TAPS];

static double gauss(void)
{
    double a = (rand() + 1.0) / (RAND_MAX + 2.0), b = rand() / (double)RAND_MAX;
    return sqrt(-2 * log(a)) * cos(2 * M_PI * b);
}

typedef struct { double size, turn, noise; int locked; } result_t;

/* mono: a camera without colour. cnr: dB in 30.72 MHz. */
static result_t run(int ntsc, double cnr, double offset, int mono, const char *save)
{
    static uint32_t iq[IQ_SLOT_SAMPLES];
    static int16_t fm[FM_SLOT_SAMPLES];
    static const double bars[8][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0},
                                      {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
    struct fm_neon_state st = {0};
    double phase = 0, amp = 2000, sigma = amp * pow(10, -cnr / 20) / sqrt(2), re = 0, im = 0, power = 0, err = 0;
    long n = 0, ms;
    double sum = 0;
    result_t r = {0};

    memset(past, 0, sizeof(past));
    for (int i = 0; i < TAPS; i++) { /* the radio's channel: 9.6 MHz to each side */
        double x = i - (TAPS - 1) / 2.0, f = 9.6 / 30.72;
        h[i] = (x == 0 ? 2 * f : sin(2 * M_PI * f * x) / (M_PI * x)) * (0.54 - 0.46 * cos(2 * M_PI * i / (TAPS - 1)));
        sum += h[i];
    }
    srand(3);
    interlaced = 1;
    cvbs_decoder_init(&dec, 7680000, ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
    cvbs_decoder_set_low_latency(&dec, 1, NULL);
    for (ms = 0; ms < 130; ms++) {
        for (int i = 0; i < (int)IQ_SLOT_SAMPLES; i++) {
            double t = ((double)ms * IQ_SLOT_SAMPLES + i) / 30.72e6, v = signal_at(t, ntsc, 1.0);
            double y[2] = {0, 0};
            if (mono) { /* the same line without burst and colour: a plain grey ramp */
                double line_us = ntsc ? 63.5556 : 64.0, x = t * 1e6 / line_us, us = (x - floor(x)) * line_us;
                if (us >= 5.3 && us < 7.8 && v > -7000) v = 500;
                if (us >= 10.5 && us < 62 && v > -7000) v = 500 + 300 * (us - 10.5) + (rand() % 801 - 400);
            }
            /* sync to white: 26,700 here, 7 MHz on the air */
            phase += 2 * M_PI * ((v - 6000) * 7.0e6 / 26700 + offset) / 30.72e6;
            memmove(past[0] + 1, past[0], sizeof(past[0]) - sizeof(double));
            memmove(past[1] + 1, past[1], sizeof(past[1]) - sizeof(double));
            past[0][0] = amp * cos(phase) + sigma * gauss();
            past[1][0] = amp * sin(phase) + sigma * gauss();
            for (int k = 0; k < TAPS; k++) {
                y[0] += h[k] / sum * past[0][k];
                y[1] += h[k] / sum * past[1][k];
            }
            iq[i] = (uint32_t)(uint16_t)(int16_t)lrint(y[0]) | (uint32_t)(uint16_t)(int16_t)lrint(y[1]) << 16;
        }
        fm_neon_demod(iq, fm, &st, FM_SLOT_CHUNKS, ms == 0);
        for (unsigned i = 0; i < FM_SLOT_SAMPLES; i++)
            fm[i] = (int16_t)(((fm[i] + 32896) / 256 - 128) * 256);
        cvbs_decoder_process(&dec, fm, FM_SLOT_SAMPLES);
    }
    /* The middle half of each bar, as a turn and a size against the right colour. */
    for (int row = dec.height / 8; row < dec.height / 2 - 20; row++)
        for (int c = 0; c < 180 * 2; c++) {
            const uint8_t *uv = &dec.frame_uv[(size_t)row * CVBS_OUT_WIDTH + 2 * (size_t)c];
            double act = ntsc ? 9.4 : 10.17, us = act + c * 2 * 52.66 / 720, where = (us - 10.5) / 51.5 * 8;
            const double *b = bars[(int)where & 7];
            double y = 0.299 * b[0] + 0.587 * b[1] + 0.114 * b[2];
            double cb = mono ? 0 : 0.45 * 257 * (b[2] - y), cr = mono ? 0 : 0.7 * 182 * (b[0] - y); /* as the decoder scales */
            if (where < 0.2 || where > 7.8 || where - floor(where) < 0.3 || where - floor(where) > 0.7)
                continue;
            double u = uv[0] - 128.0, v = uv[1] - 128.0;
            re += u * cb + v * cr;
            im += v * cb - u * cr;
            power += cb * cb + cr * cr;
            err += u * u + v * v;
            n++;
        }
    r.locked = dec.color_locked;
    r.size = power > 0 ? re / power : 0;
    r.turn = atan2(im, re) * 180 / M_PI;
    r.noise = sqrt((err - (power > 0 ? (re * re + im * im) / power : 0)) / (double)n);
    if (save) {
        FILE *f = fopen(save, "wb");
        if (f) {
            fwrite(dec.frame, 1, (size_t)CVBS_OUT_WIDTH * (size_t)dec.height, f);
            fwrite(dec.frame_uv, 1, (size_t)CVBS_OUT_WIDTH * (size_t)dec.height / 2, f);
            fclose(f);
        }
    }
    return r;
}

int main(int argc, char **argv)
{
    static const struct { double cnr, offset; const char *what; } cases[] = {
        {40, 0, "clean"}, {25, 0, ""}, {15, 0, "weak"}, {11, 0, "very weak"},
        {25, 3e6, "tuned 3 MHz beside"}, {15, 3e6, "tuned 3 MHz beside"}, {25, -3e6, "3 MHz to the other side"}};
    static const double fine[] = {2.0e6, 2.5e6, 2.9e6, 3.25e6, 3.6e6};
    result_t r[2];
    fine_size = 0;
    fine_more = 0;
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        for (int ntsc = 0; ntsc < 2; ntsc++) {
            char name[256];
            snprintf(name, sizeof(name), "%s%s%u.nv12", argc > 1 ? argv[1] : "", ntsc ? "ntsc" : "pal", k);
            r[ntsc] = run(ntsc, cases[k].cnr, cases[k].offset, 0, argc > 1 ? name : NULL);
            printf("%s %2.0f dB: colour %d size %.2f turn %5.1f deg wrong by %4.1f  %s\n", ntsc ? "NTSC" : "PAL ", cases[k].cnr,
                   r[ntsc].locked, r[ntsc].size, r[ntsc].turn, r[ntsc].noise, cases[k].what);
        }
        if (!r[0].locked || fabs(r[0].turn) > 5 || r[0].size < 0.8 * r[1].size || r[0].size > 1.2 * r[1].size || r[0].noise > 25)
            puts("FAIL"), fails++;
    }
    /* Fine detail of the picture near the place of the colour becomes false colour. Only to know how much. */
    fine_size = 0.08;
    for (unsigned k = 0; k < sizeof(fine) / sizeof(fine[0]); k++) {
        fine_hz = fine[k];
        r[0] = run(0, 40, 0, 0, NULL);
        r[1] = run(1, 40, 0, 0, NULL);
        printf("fine detail of %.2f MHz: PAL wrong by %.1f, NTSC by %.1f\n", fine[k] / 1e6, r[0].noise, r[1].noise);
    }
    for (int k = 0; k < 2; k++) {
        for (int ntsc = 0; ntsc < 2; ntsc++) {
            r[ntsc] = run(ntsc, k ? 11 : 25, 0, 1, NULL);
            printf("%s %d dB, camera without colour: colour %d, wrong by %.1f\n", ntsc ? "NTSC" : "PAL ", k ? 11 : 25,
                   r[ntsc].locked, r[ntsc].noise);
        }
        if (r[0].locked)
            puts("FAIL"), fails++;
    }
    puts(fails ? "pal colour: FAILED" : "pal colour: ok");
    return fails != 0;
}
