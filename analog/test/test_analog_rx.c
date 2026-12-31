/* SPDX-License-Identifier: GPL-2.0-only */
/* Host test bench for analog_rx. Build and run with `make test`. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "analog_rx.h"
#include "gen_signal.h"

static int failures;

#define CHECK(cond, ...)                         \
    do {                                         \
        if (cond) {                              \
            printf("  ok    ");                  \
        } else {                                 \
            printf("  FAIL  ");                  \
            failures++;                          \
        }                                        \
        printf(__VA_ARGS__);                     \
        printf("\n");                            \
    } while (0)

static void test_cordic(void)
{
    int worst = 0, k;
    printf("cordic_atan2_q15\n");
    for (k = 0; k < 3600; k++) {
        double a = (k / 3600.0) * 2 * M_PI - M_PI;
        int32_t x = (int32_t)lrint(cos(a) * 3e8);
        int32_t y = (int32_t)lrint(sin(a) * 3e8);
        int ref = (int)lrint(atan2(y, x) / M_PI * 32768.0);
        int got = cordic_atan2_q15(y, x);
        int err = abs((int16_t)(uint16_t)(got - ref));
        if (err > worst)
            worst = err;
    }
    CHECK(worst <= 4, "max error %d LSB (%.4f deg)", worst, worst * 180.0 / 32768.0);
}

static void test_fast_atan2(void)
{
    int worst = 0, k, m;
    printf("fast_atan2_q15\n");
    for (m = 0; m < 4; m++) {
        double mag = m == 0 ? 1e3 : m == 1 ? 3e5 : m == 2 ? 3e7 : 5e8;
        for (k = 0; k < 7200; k++) {
            double a = (k / 7200.0) * 2 * M_PI - M_PI;
            int32_t x = (int32_t)lrint(cos(a) * mag);
            int32_t y = (int32_t)lrint(sin(a) * mag);
            int ref = (int)lrint(atan2(y, x) / M_PI * 32768.0);
            int err = abs((int16_t)(uint16_t)(fast_atan2_q15(y, x) - ref));
            if (err > worst)
                worst = err;
        }
    }
    CHECK(worst <= 12, "max error %d LSB (%.4f deg) over magnitudes 1e3..5e8", worst,
          worst * 180.0 / 32768.0);
}

static void test_fm_tone(void)
{
    fm_demod_t d;
    static int16_t iq[2 * 1000], out[1000];
    double fs = 30.72e6, f = 2.5e6;
    long sum = 0;
    int k;

    printf("fm_demod constant frequency\n");
    for (k = 0; k < 1000; k++) {
        iq[2 * k] = (int16_t)lrint(16000 * cos(2 * M_PI * f * k / fs));
        iq[2 * k + 1] = (int16_t)lrint(16000 * sin(2 * M_PI * f * k / fs));
    }
    fm_demod_init(&d, 0);
    fm_demod_process(&d, iq, out, 1000);
    for (k = 10; k < 1000; k++)
        sum += out[k];
    {
        double meas = (double)sum / 990 * fs / 65536.0;
        CHECK(fabs(meas - f) < 5e3, "2.5 MHz tone -> %.1f kHz", meas / 1e3);
    }
}

static void test_fir_dc(void)
{
    fir_decim_t f;
    static int16_t in[400], out[400];
    int k, m;
    printf("fir_decim DC gain\n");
    for (k = 0; k < 400; k++)
        in[k] = 10000;
    fir_decim_init(&f, 0, 0, 2);
    m = fir_decim_process(&f, in, 400, out);
    CHECK(m == 200 && abs(out[m - 1] - 10000) <= 1, "%d outputs, last %d", m, out[m - 1]);
}

struct capture {
    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    int w, h, count;
};

static void on_frame(const uint8_t *luma, int w, int h, void *user)
{
    struct capture *c = user;
    memcpy(c->frame, luma, (size_t)w * h);
    c->w = w;
    c->h = h;
    c->count++;
}

/* swap = 1 compares against the frame with its two fields exchanged (row pairs swapped). */
static double psnr_vs_reference(const struct capture *c, int swap)
{
    double se = 0;
    long n = 0;
    int x, y;
    /* PAL line 623 (last row) is a half line: its second half carries the vsync equalising
       pulses, so it has no full picture to compare. */
    int rows = c->h == 576 ? c->h - 1 : c->h;
    for (y = 0; y < rows; y++)
        for (x = 0; x < c->w; x++) {
            int ys = swap ? (y ^ 1) : y;
            double ref = 255.0 * gen_shown((double)x / c->w, (double)y / c->h, c->h);
            double e = c->frame[ys * c->w + x] - ref;
            se += e * e;
            n++;
        }
    return 10 * log10(255.0 * 255.0 / (se / (double)n));
}

static void write_pgm(const char *path, const struct capture *c)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P5\n%d %d\n255\n", c->w, c->h);
    fwrite(c->frame, 1, (size_t)c->w * c->h, f);
    fclose(f);
}

/*
 * Model of the radio's passband: a symmetric low-pass applied to I and Q is a band-pass centred on
 * the LO. Measured -6 dB skirts at +-9.6 MHz (docs/radio-bench.md); 0 disables it.
 */
#define BL_TAPS 63
static double bandlimit_hz;
static double bl_h[BL_TAPS];
static int16_t bl_hist[2][BL_TAPS];

static void bandlimit_init(double fc, double fs)
{
    int i;
    double sum = 0;
    bandlimit_hz = fc;
    memset(bl_hist, 0, sizeof(bl_hist));
    for (i = 0; i < BL_TAPS; i++) {
        double x = i - (BL_TAPS - 1) / 2.0;
        double sinc = x == 0 ? 2 * fc / fs : sin(2 * M_PI * fc / fs * x) / (M_PI * x);
        bl_h[i] = sinc * (0.54 - 0.46 * cos(2 * M_PI * i / (BL_TAPS - 1)));
        sum += bl_h[i];
    }
    for (i = 0; i < BL_TAPS; i++)
        bl_h[i] /= sum;
}

static void bandlimit(int16_t *iq, int n)
{
    int k, c, i;
    for (k = 0; k < n; k++) {
        for (c = 0; c < 2; c++) {
            double acc = 0;
            memmove(&bl_hist[c][1], &bl_hist[c][0], (BL_TAPS - 1) * sizeof(int16_t));
            bl_hist[c][0] = iq[2 * k + c];
            for (i = 0; i < BL_TAPS; i++)
                acc += bl_h[i] * bl_hist[c][i];
            iq[2 * k + c] = (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
        }
    }
}

static analog_rx_t rx;   /* large: keep off the stack */
static struct capture cap;

static void run_pipeline(const char *name, double snr_db, double offset_hz, int tx_invert,
                         int rx_invert, int auto_pol, double seconds, double min_psnr,
                         int expect_frames, int ntsc)
{
    analog_rx_config_t cfg;
    gen_t g;
    static int16_t iq[2 * 4096];
    const long total = (long)(30.72e6 * seconds);
    long done = 0;
    char path[128];

    printf("pipeline: %s (%s, C/N %.0f dB, offset %.0f kHz)\n", name, ntsc ? "NTSC" : "PAL", snr_db,
           offset_hz / 1e3);
    memset(&cap, 0, sizeof(cap));
    analog_rx_default_config(&cfg);
    cfg.invert = rx_invert;
    cfg.auto_polarity = auto_pol;
    cfg.standard = ntsc ? CVBS_NTSC : CVBS_PAL;
    cfg.on_frame = on_frame;
    cfg.user = &cap;
    if (analog_rx_init(&rx, &cfg) != 0) {
        CHECK(0, "init");
        return;
    }
    gen_init(&g, 30.72e6);
    g.snr_db = snr_db;
    g.offset_hz = offset_hz;
    g.invert = tx_invert;
    g.ntsc = ntsc;

    while (done < total) {
        int n = 4096;
        gen_iq(&g, iq, n);
        if (bandlimit_hz > 0)
            bandlimit(iq, n);
        analog_rx_process(&rx, iq, n);
        done += n;
    }

    printf("        frames %d, lines %u, coasted %u, lock losses %u, bad fields %u, polarity flips %u\n",
           cap.count, rx.cvbs.lines_rendered, rx.cvbs.coasted_lines, rx.cvbs.lock_losses,
           rx.cvbs.bad_fields, rx.polarity_flips);
    if (!expect_frames) {
        CHECK(cap.count == 0, "no picture expected");
        return;
    }
    CHECK(cap.count >= 3, "decoded %d frames", cap.count);
    if (cap.count > 0) {
        double p = psnr_vs_reference(&cap, 0);
        double ps = psnr_vs_reference(&cap, 1);
        CHECK(p >= min_psnr, "PSNR %.1f dB (min %.0f)", p, min_psnr);
        CHECK(p > ps + 3, "field order: %.1f dB vs %.1f dB with fields swapped", p, ps);
        snprintf(path, sizeof(path), "build/%s.pgm", name);
        write_pgm(path, &cap);
        printf("        wrote %s\n", path);
    }
}

/*
 * Exploratory (not part of `make test`): BANDSWEEP=1 build/test_analog_rx sweeps the VTX carrier
 * offset through the modelled radio passband and prints which offsets still decode.
 */
static int band_sweep(void)
{
    int o;
    bandlimit_init(9.6e6, 30.72e6);
    for (o = -10; o <= 10; o += 2) {
        printf("### offset %d MHz\n", o);
        run_pipeline("sweep", 40, o * 1e6, 0, 0, 1, 0.2, 0, 1, 0);
    }
    return 0;
}

static uint32_t g_lines_cb;
static void on_line_count(int row, const uint8_t *line, int width, void *user)
{
    (void)row;
    (void)line;
    (void)width;
    (void)user;
    g_lines_cb++;
}

static void test_phase3_fpv_modes(void)
{
    analog_rx_config_t cfg;
    gen_t g;
    static int16_t iq[2 * 4096];
    long total, done;

    /* 1. 240p non-interlaced CMOS FPV camera + +2 MHz LO offset + DDC + IQ LPF /2 + low_latency */
    printf("pipeline: fpv_240p_ddc_p2mhz (NTSC 240p, C/N 20 dB, +2 MHz offset, DDC -2 MHz, IQ/2)\n");
    memset(&cap, 0, sizeof(cap));
    g_lines_cb = 0;
    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC;
    cfg.ddc_shift_hz = -2000000;
    cfg.iq_decim = 2;
    cfg.decim = 1;
    cfg.low_latency = 1;
    cfg.on_frame = on_frame;
    cfg.on_line = on_line_count;
    cfg.user = &cap;
    CHECK(analog_rx_init(&rx, &cfg) == 0, "init 240p DDC+IQ/2");
    bandlimit_init(9.6e6, 30.72e6);
    gen_init(&g, 30.72e6);
    g.snr_db = 20.0;
    g.offset_hz = 2.0e6;
    g.ntsc = 1;
    g.progressive = 1;
    total = (long)(30.72e6 * 0.12); /* ~7 fields at 60 Hz */
    for (done = 0; done < total; done += 4096) {
        gen_iq(&g, iq, 4096);
        bandlimit(iq, 4096);
        analog_rx_process(&rx, iq, 4096);
    }
    bandlimit_hz = 0;
    printf("        fields %d, progressive %d, on_line %u, polarity flips %u\n", cap.count,
           rx.cvbs.progressive, g_lines_cb, rx.polarity_flips);
    CHECK(cap.count >= 5, "decoded >=5 fields in 120 ms (%d)", cap.count);
    CHECK(rx.cvbs.progressive == 1, "detected 240p progressive camera");
    CHECK(rx.polarity_flips == 0, "no spurious polarity flips on 240p");
    CHECK(g_lines_cb >= 1000, "immediate on_line callback fired (%u)", g_lines_cb);
    {
        /* Compare even rows (240p line-doubled) */
        double se = 0;
        long n = 0;
        int x, y;
        for (y = 0; y < cap.h; y += 2) {
            for (x = 0; x < cap.w; x++) {
                double ref = 255.0 * gen_shown((double)x / cap.w, (double)y / cap.h, cap.h);
                double e = cap.frame[y * cap.w + x] - ref;
                se += e * e;
                n++;
            }
        }
        double p = 10 * log10(255.0 * 255.0 / (se / (double)n));
        CHECK(p >= 22.0, "240p DDC+IQ/2 PSNR %.1f dB (min 22)", p);
    }

    /* 2. 7.68 Msps video rate (iq_decim=2, decim=2) matching Phase 4 R7->Linux bridge */
    printf("pipeline: fpv_7680khz_bridge (NTSC, 7.68 Msps video rate, low_latency)\n");
    memset(&cap, 0, sizeof(cap));
    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC;
    cfg.ddc_shift_hz = -2000000;
    cfg.iq_decim = 2;
    cfg.decim = 2;
    cfg.low_latency = 1;
    cfg.on_frame = on_frame;
    cfg.user = &cap;
    CHECK(analog_rx_init(&rx, &cfg) == 0, "init 7.68 Msps bridge mode");
    gen_init(&g, 30.72e6);
    g.snr_db = 25.0;
    g.offset_hz = 2.0e6;
    g.ntsc = 1;
    total = (long)(30.72e6 * 0.12);
    for (done = 0; done < total; done += 4096) {
        gen_iq(&g, iq, 4096);
        analog_rx_process(&rx, iq, 4096);
    }
    CHECK(cap.count >= 5, "7.68 Msps decoded >=5 fields (%d)", cap.count);
    {
        double p = psnr_vs_reference(&cap, 0);
        CHECK(p >= 22.0, "7.68 Msps PSNR %.1f dB (min 22)", p);
    }

    /* 3. Mid-flight RF dropout: verify free-run snow continues (no freeze) and re-locks */
    printf("pipeline: rf_dropout_freerun (NTSC low_latency: lock -> 80 ms dropout -> relock)\n");
    memset(&cap, 0, sizeof(cap));
    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC;
    cfg.low_latency = 1;
    cfg.auto_polarity = 0;
    cfg.on_frame = on_frame;
    cfg.user = &cap;
    CHECK(analog_rx_init(&rx, &cfg) == 0, "init dropout test");
    gen_init(&g, 30.72e6);
    g.snr_db = 25.0;
    g.ntsc = 1;
    /* 60 ms good signal */
    for (done = 0; done < (long)(30.72e6 * 0.06); done += 4096) {
        gen_iq(&g, iq, 4096);
        analog_rx_process(&rx, iq, 4096);
    }
    int count_before_drop = cap.count;
    /* 80 ms pure noise dropout */
    g.snr_db = -30.0;
    for (done = 0; done < (long)(30.72e6 * 0.08); done += 4096) {
        gen_iq(&g, iq, 4096);
        analog_rx_process(&rx, iq, 4096);
    }
    int count_after_drop = cap.count;
    /* 80 ms signal returns */
    g.snr_db = 25.0;
    for (done = 0; done < (long)(30.72e6 * 0.08); done += 4096) {
        gen_iq(&g, iq, 4096);
        analog_rx_process(&rx, iq, 4096);
    }
    CHECK(count_after_drop > count_before_drop + 1,
          "free-run emitted snow fields during dropout (%d -> %d)", count_before_drop,
          count_after_drop);
    CHECK(rx.cvbs.locked == 1 && cap.count > count_after_drop + 2,
          "cleanly re-locked after dropout (total fields %d)", cap.count);
}

static void test_pal_ntsc_colorbars(void)
{
    /* 75% EBU/SMPTE bars: White, Yellow, Cyan, Green, Magenta, Red, Blue, Black */
    static const double bars[8][3] = {
        {0.75, 0.75, 0.75}, {0.75, 0.75, 0.00}, {0.00, 0.75, 0.75}, {0.00, 0.75, 0.00},
        {0.75, 0.00, 0.75}, {0.75, 0.00, 0.00}, {0.00, 0.00, 0.75}, {0.00, 0.00, 0.00},
    };
    int mode;

    /* At 7.68 Msps twice the NTSC subcarrier folds to 0.52 MHz, next to the colour. */
    for (mode = 0; mode < 3; mode++) {
        int is_ntsc = (mode != 1);
        const int32_t fs = mode == 2 ? 7680000 : 10240000;
        const double fsc_nom = is_ntsc ? 3579545.45 : 4433618.75;
        const double fsc_tx = fsc_nom * (is_ntsc ? 1.00006 : 0.99995); /* +60 / -50 ppm VTX crystal drift */
        const double line_us = is_ntsc ? 63.5556 : 64.0;
        const int total_lines = is_ntsc ? 525 : 625;
        const double sync_v = -8000.0, blank_v = 0.0;
        const double white_v = is_ntsc ? 20000.0 : 18666.7; /* 100/40 IRE NTSC, 700/300 mV PAL */
        static cvbs_decoder_t dec;
        static int16_t chunk[2048];
        int ci = 0;
        long total_samps = (long)(fs * (is_ntsc ? 0.11 : 0.13)), s;

        printf("pipeline: %s_colorbars_%s (%s NV12 color + crystal drift)\n",
               is_ntsc ? "ntsc" : "pal", mode == 2 ? "7m68" : "10m24", is_ntsc ? "3.58 MHz" : "4.43 MHz swinging burst");
        cvbs_decoder_init(&dec, fs, is_ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
        cvbs_decoder_set_low_latency(&dec, 1, NULL);

        for (s = 0; s < total_samps; s++) {
            double t = (double)s / (double)fs;
            double total_line_f = t * 1e6 / line_us;
            long line_idx = (long)total_line_f;
            double us = (total_line_f - (double)line_idx) * line_us;
            int l_in_frame = (int)(line_idx % total_lines);
            int half_lines = is_ntsc ? 262 : 312;
            int l_in_field = l_in_frame % half_lines;
            double v = blank_v;
            double w = 2.0 * M_PI * fsc_tx * t + 0.7;

            if (l_in_field < 3) {
                /* Broad VSYNC pulses */
                v = (us < line_us * 0.85) ? sync_v : blank_v;
            } else {
                if (us < 4.7) {
                    v = sync_v;
                } else if (us >= 5.3 && us < 7.8 && l_in_field >= 8) {
                    double amp = 0.20 * (white_v - blank_v);
                    if (is_ntsc) {
                        v = blank_v - amp * sin(w);
                    } else {
                        double vs = (line_idx & 1) ? -1.0 : 1.0;
                        v = blank_v + amp * (-sin(w) + vs * cos(w)) * 0.70710678;
                    }
                } else if (us >= (is_ntsc ? 9.8 : 10.5) && us < (is_ntsc ? 62.0 : 62.5) &&
                           l_in_field >= 20) {
                    double u_pos = (us - (is_ntsc ? 9.8 : 10.5)) / 52.0;
                    int bi = (int)(u_pos * 8.0);
                    double R, G, B, Yn, Un, Vn, vs;
                    if (bi < 0) bi = 0; else if (bi > 7) bi = 7;
                    R = bars[bi][0]; G = bars[bi][1]; B = bars[bi][2];
                    Yn = 0.299 * R + 0.587 * G + 0.114 * B;
                    Un = 0.492111 * (B - Yn);
                    Vn = 0.877283 * (R - Yn);
                    vs = (!is_ntsc && (line_idx & 1)) ? -1.0 : 1.0;
                    v = blank_v + (white_v - blank_v) * (Yn + Un * sin(w) + vs * Vn * cos(w));
                }
            }
            if (v < -32000.0) v = -32000.0;
            if (v > 32000.0) v = 32000.0;
            chunk[ci++] = (int16_t)lrint(v);
            if (ci == 2048) {
                cvbs_decoder_process(&dec, chunk, ci);
                ci = 0;
            }
        }
        if (ci > 0)
            cvbs_decoder_process(&dec, chunk, ci);

        CHECK(dec.locked == 1 && dec.color_locked == 1 && dec.color_lines > 200,
              "%s color_locked=%d color_lines=%u fields=%u",
              is_ntsc ? "NTSC" : "PAL", dec.color_locked, dec.color_lines, dec.fields);
        {
            int uv_row = dec.height / 4; /* mid-screen UV row */
            const uint8_t *uv = &dec.frame_uv[(size_t)uv_row * CVBS_OUT_WIDTH];
            int bi, ok_bars = 0, max_err = 0, ripple = 0;
            for (bi = 0; bi < 8; bi++) {
                int cx = (bi * (CVBS_OUT_WIDTH / 2)) / 8 + (CVBS_OUT_WIDTH / 32);
                int dcb = (int)uv[2 * cx] - 128;
                int dcr = (int)uv[2 * cx + 1] - 128;
                double R = bars[bi][0], G = bars[bi][1], B = bars[bi][2];
                double Yn = 0.299 * R + 0.587 * G + 0.114 * B;
                int exp_cb = (int)lrint(257.0 * 0.492111 * (B - Yn));
                int exp_cr = (int)lrint(182.0 * 0.877283 * (R - Yn));
                int e = abs(dcb - exp_cb) > abs(dcr - exp_cr) ? abs(dcb - exp_cb) : abs(dcr - exp_cr);
                if (e > max_err)
                    max_err = e;
                if (e <= 12)
                    ok_bars++;
                /* A flat colour must be flat: no stripes in the middle of a bar. */
                for (int c = 0; c < 2; c++) {
                    int lo = 255, hi = 0;
                    for (int x = cx - 10; x <= cx + 10; x++) {
                        int p = uv[2 * x + c];
                        lo = p < lo ? p : lo;
                        hi = p > hi ? p : hi;
                    }
                    ripple = hi - lo > ripple ? hi - lo : ripple;
                }
            }
            CHECK(ripple <= 8, "%s flat bars (ripple %d)", is_ntsc ? "NTSC" : "PAL", ripple);
            CHECK(ok_bars == 8,
                  "%s all 8 NV12 bars accurate (%d/8, max_err=%d: Yel=%+d/%+d Red=%+d/%+d Blu=%+d/%+d)",
                  is_ntsc ? "NTSC" : "PAL", ok_bars, max_err,
                  (int)uv[2 * (1 * 45 + 22)] - 128, (int)uv[2 * (1 * 45 + 22) + 1] - 128,
                  (int)uv[2 * (5 * 45 + 22)] - 128, (int)uv[2 * (5 * 45 + 22) + 1] - 128,
                  (int)uv[2 * (6 * 45 + 22)] - 128, (int)uv[2 * (6 * 45 + 22) + 1] - 128);
        }
    }
}

int main(void)
{
    if (getenv("BANDSWEEP"))
        return band_sweep();
    test_cordic();
    test_fast_atan2();
    test_fm_tone();
    test_fir_dc();
    run_pipeline("clean", 40, 300e3, 0, 0, 1, 0.2, 28, 1, 0);
    run_pipeline("noisy", 15, 300e3, 0, 0, 1, 0.2, 20, 1, 0);
    run_pipeline("offset_1mhz", 25, 1e6, 0, 0, 1, 0.2, 25, 1, 0);
    run_pipeline("offset_m5mhz", 25, -5e6, 0, 0, 1, 0.2, 25, 1, 0);
    run_pipeline("inverted_tx", 25, 300e3, 1, 1, 1, 0.2, 25, 1, 0);
    run_pipeline("wrong_polarity_fixed", 25, 300e3, 1, 0, 0, 0.2, 0, 0, 0);
    run_pipeline("wrong_polarity_auto", 25, 300e3, 1, 0, 1, 0.4, 25, 1, 0);
    run_pipeline("ntsc_clean", 40, 300e3, 0, 0, 1, 0.2, 28, 1, 1);
    run_pipeline("ntsc_noisy", 15, 300e3, 0, 0, 1, 0.2, 20, 1, 1);
    test_phase3_fpv_modes();
    test_pal_ntsc_colorbars();
    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
