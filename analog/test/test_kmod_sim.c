/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_kmod_sim: radio-free bench for the analog_dma.ko producer.
 *
 * A synthetic PAL/NTSC VTX (gen_signal.c) is passed through a model of the goggles' radio into a
 * simulated 3-slot IQ ring, and every completed slot goes through the module's own per-slot code
 * (analog/kmod/fm_slot.h) and FM demodulator (analog/kmod/analog_neon.c, portable fallback of the
 * SIMD32 asm), then through cvbs_decoder configured like analog_view. No radio, no /dev/mem, no
 * goggles. Built once per module configuration (Makefile: kmod-sim-test):
 *
 *   IQ_RING_DECIM=1 (watch, 30.72 Msps ring) with FM_DECIM 3 or 4
 *   IQ_RING_DECIM=2 (scan,  15.36 Msps ring) with FM_DECIM 4 or 6
 *
 * Radio model (each item says where it comes from):
 *   - ring slots of 1.000 ms, 3 slots, restart at slot 0 after a pause [C ring_period, iq probe]
 *   - capture pauses of 3 ms after 12 or 23 slots, alternating [C, 2026-12-08 FIFO probe]; the
 *     radio stops writing the pre-pause slot ~150 us early, so its tail holds 3 ms-old IQ [C]
 *   - watch channel filter: low-pass +-9.6 MHz at -6 dB (docs/radio-bench.md) [C]
 *   - scan ring: low-pass +-5 MHz then /2 to 15.36 Msps [S] (the real DFE filter is unknown)
 *   - IQ amplitude in the three X1643 AGC states, RMS ~4200 / ~115 / ~8.7 [C captures]
 *
 * Usage:
 *   test_kmod_sim_XX                         run the regression checks (part of `make test`)
 *   test_kmod_sim_XX --dump F pal|ntsc SEC [RMS]
 *                                            write SEC seconds of the /dev/analog_fm stream this
 *                                            module build would produce to F (int16 LE), to view
 *                                            with probe/fm_offline or replay on a bench
 */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <time.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#include "dsp_slot.h"
#include "frame_mailbox.h"

#define FM_NEON_ENTER() ((void)0)
#define FM_NEON_EXIT() ((void)0)
#include "fm_slot.h"

#if IQ_RING_DECIM == 1U
#define RING_NAME "watch"
#else
#define RING_NAME "scan"
#endif

static int failures, checks;

#define CHECK(cond, ...)                         \
    do {                                         \
        checks++;                                \
        if (cond) {                              \
            printf("  ok    ");                  \
        } else {                                 \
            printf("  FAIL  ");                  \
            failures++;                          \
        }                                        \
        printf(__VA_ARGS__);                     \
        printf("\n");                            \
    } while (0)

/* ---- radio model: channel filter (+ /2 for the scan ring) on the 30.72 Msps generator ---- */

#define CH_TAPS 47
static double ch_h[CH_TAPS];
static double ch_hist[2][2 * CH_TAPS]; /* doubled history: contiguous window without modulo */
static int ch_pos;

static void channel_init(double fc_hz)
{
    double sum = 0;
    int i;
    for (i = 0; i < CH_TAPS; i++) {
        double x = i - (CH_TAPS - 1) / 2.0;
        double sinc = x == 0 ? 2 * fc_hz / 30.72e6 : sin(2 * M_PI * fc_hz / 30.72e6 * x) / (M_PI * x);
        ch_h[i] = sinc * (0.54 - 0.46 * cos(2 * M_PI * i / (CH_TAPS - 1)));
        sum += ch_h[i];
    }
    for (i = 0; i < CH_TAPS; i++)
        ch_h[i] /= sum;
    memset(ch_hist, 0, sizeof(ch_hist));
    ch_pos = 0;
}

static void channel_push(const int16_t *iq)
{
    int c;
    for (c = 0; c < 2; c++) {
        ch_hist[c][ch_pos] = iq[c];
        ch_hist[c][ch_pos + CH_TAPS] = iq[c];
    }
    ch_pos = (ch_pos + 1) % CH_TAPS;
}

static double channel_out(int c)
{
    const double *w = &ch_hist[c][ch_pos]; /* oldest .. newest */
    double acc = 0;
    int i;
    for (i = 0; i < CH_TAPS; i++)
        acc += ch_h[i] * w[i];
    return acc;
}

static int16_t sat16(double v)
{
    long r = lrint(v);
    return (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
}

/* One ring-rate IQ word (I in the low half, as the radio writes it), at the requested IQ RMS. */
static gen_t g_gen;
static double g_gain;

static uint32_t radio_sample(void)
{
    int16_t iq[2];
    uint32_t k;
    for (k = 0; k < IQ_RING_DECIM; k++) {
        gen_iq(&g_gen, iq, 1);
        channel_push(iq);
    }
    return (uint32_t)(uint16_t)sat16(channel_out(0) * g_gain) |
           ((uint32_t)(uint16_t)sat16(channel_out(1) * g_gain) << 16);
}

/* ---- simulated ring + the module's producer decisions ---- */

static uint32_t g_ring[3][IQ_SLOT_SAMPLES];
static struct fm_neon_state g_dem;
static dsp_slot_t dsp;
#ifdef TEST_DSP_FM
#include "dsp_fm.h"
#include "video_ring.h"
static dsp_fm_t fm_worker;
static uint32_t vring[VRING_TOTAL_BYTES / 4];
static video_ring_consumer_t reader;

static int start_fm(void)
{
    if (dsp_fm_init(&fm_worker, vring, sizeof(vring)))
        return -1;
    /* Force both the physical ring and the sample counter to wrap. */
    ((video_ring_hdr_t *)vring)->write_pos = UINT32_MAX - 1000U;
    return vring_consumer_attach(&reader, vring);
}
#endif
static uint32_t mailbox[FM_NV12_BYTES / 4];
static uint8_t picture[FM_WIDTH * FM_HEIGHT], chroma[FM_UV_BYTES];
static int compare_dsp;
static uint32_t g_rand = 0x2545F491u;

static uint32_t rnd(void)
{
    g_rand ^= g_rand << 13;
    g_rand ^= g_rand >> 17;
    g_rand ^= g_rand << 5;
    return g_rand;
}

struct stream {
    int16_t *fm;           /* FM output, as /dev/analog_fm would return it */
    uint32_t n, cap;
    uint32_t air_ms;       /* radio time covered (captured + paused) */
    uint32_t expect_gap;   /* gap samples the producer must have written */
    uint32_t squelched;
    uint32_t pauses;
};

static int16_t *stream_slot(struct stream *s)
{
    int16_t *d;
    if (s->n + FM_SLOT_SAMPLES > s->cap) {
        s->cap = s->cap ? s->cap * 2 : 64 * FM_SLOT_SAMPLES;
        s->fm = realloc(s->fm, (size_t)s->cap * sizeof(int16_t));
        if (!s->fm) {
            fprintf(stderr, "out of memory\n");
            exit(2);
        }
    }
    d = s->fm + s->n;
    s->n += FM_SLOT_SAMPLES;
    return d;
}

/*
 * Run the radio for `ms` milliseconds of air time. Mirrors fm_thread_fn: a completed slot is
 * demodulated with reset after any discontinuity; the slot before a pause loses its last 150 us
 * (stale IQ from 3 ms earlier stays in the ring) and gets FM_PAUSE_TAIL_BLANK; the pause is
 * bridged with fm_pause_fill_slots() gap slots computed from a late-noticed restart edge.
 */
static void run_radio(struct stream *s, uint32_t ms, int pauses)
{
    const uint32_t stale = IQ_SLOT_SAMPLES * 150U / 1000U;
    uint32_t run_len = 12, in_run = 0, slot = 0;
    int prev_valid = 0;

    while (s->air_ms < ms) {
        int pause_next = pauses && in_run + 1 == run_len;
        uint32_t i, n_write = pause_next ? IQ_SLOT_SAMPLES - stale : IQ_SLOT_SAMPLES;

        for (i = 0; i < n_write; i++)
            g_ring[slot][i] = radio_sample();
        for (; i < IQ_SLOT_SAMPLES; i++) /* radio stopped: air time passes, nothing is written */
            (void)radio_sample();
        s->air_ms++;
        in_run++;

        if (compare_dsp)
            dsp_slot_process(&dsp, g_ring[slot], pause_next);
#ifdef TEST_DSP_FM
        if (compare_dsp)
            dsp_fm_process(&fm_worker, g_ring[slot], pause_next);
#endif
        if (!pause_next) {
            s->squelched += fm_slot_demod(g_ring[slot], stream_slot(s), &g_dem, !prev_valid, 0U);
            prev_valid = 1;
            slot = (slot + 1U) % 3U;
            continue;
        }

        /* Pause: publish `slot` with its stale tail blanked, then 3 ms the radio never captured. */
        s->squelched += fm_slot_demod(g_ring[slot], stream_slot(s), &g_dem, !prev_valid, FM_PAUSE_TAIL_BLANK);
        s->expect_gap += FM_PAUSE_TAIL_BLANK;
        prev_valid = 0;
        {
            uint32_t k, fill;
            /* restart edge noticed 0..0.8 ms late: dt from the pre-pause edge = 1 ms slot + 3 ms */
            uint32_t dt = 4000000U + rnd() % 800000U;
            fill = fm_pause_fill_slots(dt);
            if (compare_dsp)
                dsp_slot_resume(&dsp, dt);
#ifdef TEST_DSP_FM
            if (compare_dsp)
                dsp_fm_resume(&fm_worker, dt);
#endif
            for (k = 0; k < 3U * IQ_SLOT_SAMPLES; k++)
                (void)radio_sample();
            s->air_ms += 3;
            for (k = 0; k < fill; k++)
                fm_slot_gap(stream_slot(s));
            s->expect_gap += fill * FM_SLOT_SAMPLES;
        }
        s->pauses++;
        in_run = 0;
        run_len = run_len == 12 ? 23 : 12;
        slot = 0; /* the DMA restarts at slot 0 */
    }
}

static void radio_start(int ntsc, double rms, double snr_db, double offset_hz)
{
    gen_init(&g_gen, 30.72e6);
    g_gen.ntsc = ntsc;
    g_gen.snr_db = snr_db;
    g_gen.offset_hz = offset_hz;
    /* generator: |IQ| = 0.5 full scale = 16384 -> scale the complex magnitude to `rms` */
    g_gain = rms / 16384.0;
    channel_init(IQ_RING_DECIM == 1U ? 9.6e6 : 5.0e6);
    memset(g_ring, 0, sizeof(g_ring));
    memset(&g_dem, 0, sizeof(g_dem));
    g_rand = 0x2545F491u;
}

/* ---- decode like analog_view (low-latency field output, 4 ms reads) ---- */

struct capture {
    uint8_t uv[FM_UV_BYTES];
    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    int w, h, count;
};

static cvbs_decoder_t g_dec;

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    struct capture *c = user;
    memcpy(c->uv, g_dec.frame_uv, (size_t)w * (size_t)h / 2);
    memcpy(c->frame, luma, (size_t)w * (size_t)h);
    c->w = w;
    c->h = h;
    c->count++;
}

/*
 * stripes = 0 scores only the picture above the 1-line stripe band at the bottom (y >= 0.96). The
 * decoder conceals a line lost in a radio pause with the same row of the other field, which is
 * right for real video but turns those stripes uniform, so the band is only scored without pauses
 * (where it checks the field order).
 */
static double psnr_vs_reference(const struct capture *c, int stripes)
{
    double se = 0;
    long n = 0;
    int x, y, rows = c->h == 576 ? c->h - 1 : c->h; /* PAL last row is a half line */
    if (!stripes)
        rows = (int)(c->h * 0.96) - 1;
    for (y = 0; y < rows; y++)
        for (x = 0; x < c->w; x++) {
            double e = c->frame[y * c->w + x] - 255.0 * gen_shown((double)x / c->w, (double)y / c->h, c->h);
            se += e * e;
            n++;
        }
    return 10 * log10(255.0 * 255.0 / (se / (double)n));
}


static struct capture g_cap;

static void write_pgm(const char *name)
{
    char path[160];
    FILE *f;
    snprintf(path, sizeof(path), "build/kmod_sim_%s_%u_%s.pgm", RING_NAME, (unsigned)FM_DECIM, name);
    f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P5\n%d %d\n255\n", g_cap.w, g_cap.h);
    fwrite(g_cap.frame, 1, (size_t)g_cap.w * (size_t)g_cap.h, f);
    fclose(f);
}


static void decode(const struct stream *s, int ntsc)
{
    const uint32_t read = FM_SLOT_SAMPLES * 4U;
    uint32_t off;
    memset(&g_cap, 0, sizeof(g_cap));
    cvbs_decoder_init(&g_dec, (int32_t)(FM_SLOT_SAMPLES * 1000U), ntsc ? CVBS_NTSC : CVBS_PAL, on_field, &g_cap);
    cvbs_decoder_set_low_latency(&g_dec, 1, NULL);
    for (off = 0; off < s->n; off += read)
        cvbs_decoder_process(&g_dec, s->fm + off, (int)(s->n - off < read ? s->n - off : read));
}

static uint32_t count_gap(const struct stream *s)
{
    uint32_t i, n = 0;
    for (i = 0; i < s->n; i++)
        n += s->fm[i] == (int16_t)FM_GAP_SAMPLE;
    return n;
}

/* ---- scenarios ---- */

static void scenario(const char *name, int ntsc, double rms, uint32_t ms, int pauses, double min_psnr)
{
    struct stream s;
    double field_hz = ntsc ? 59.94 : 50.0, p;
    int min_fields;
    uint32_t gap;

    memset(&s, 0, sizeof(s));
    printf("kmod_sim %s/%u: %s (%s, IQ RMS %.1f, %u ms%s)\n", RING_NAME, (unsigned)FM_DECIM, name,
           ntsc ? "NTSC" : "PAL", rms, (unsigned)ms, pauses ? ", radio pauses" : "");
    radio_start(ntsc, rms, 25.0, 300e3);
    compare_dsp = dsp_slot_init(&dsp, mailbox, sizeof(mailbox), ntsc ? CVBS_NTSC : CVBS_PAL) == 0;
#ifdef TEST_DSP_FM
    CHECK(dsp_fm_init(&fm_worker, vring, sizeof(vring) - 1) != 0, "reject short ring");
    if (start_fm()) {
        CHECK(0, "attach video ring");
        return;
    }
#endif
    run_radio(&s, ms, pauses);
    decode(&s, ntsc);
    {
        uint32_t seq = 0;
        int rows = 0, color = 0;
        CHECK(compare_dsp && fm_valid(mailbox) &&
              fm_read_planes(mailbox, sizeof(mailbox), picture, chroma, &seq, &rows, &color) &&
              color && memcmp(chroma, g_cap.uv, (size_t)rows * FM_WIDTH / 2) == 0 &&
              seq == (uint32_t)g_cap.count && rows == g_cap.h && g_cap.w == FM_WIDTH &&
              memcmp(picture, g_cap.frame, (size_t)rows * FM_WIDTH) == 0,
              "DSP mailbox matches reference pixels and field count (worker %zu bytes)", sizeof(dsp));
    }
    gap = count_gap(&s);
    p = g_cap.count ? psnr_vs_reference(&g_cap, !pauses) : 0.0;
    min_fields = (int)(field_hz * ms / 1000.0 * 0.5);
    printf("        fs %u Hz, %u samples, gap %u, squelched %u, pauses %u, fields %d, locked %d, "
           "lock losses %u, relocks %u, progressive %d, bad fields %u, PSNR %.1f dB\n",
           (unsigned)(FM_SLOT_SAMPLES * 1000U), (unsigned)s.n, (unsigned)gap, (unsigned)s.squelched,
           (unsigned)s.pauses, g_cap.count, g_dec.locked, (unsigned)g_dec.lock_losses,
           (unsigned)g_dec.relocks, g_dec.progressive, (unsigned)g_dec.bad_fields, p);

    if (g_cap.count)
        write_pgm(name);
    CHECK(s.n == s.air_ms * FM_SLOT_SAMPLES, "stream is time-continuous (%u samples = %u ms of air)",
          (unsigned)s.n, (unsigned)s.air_ms);
    /* The squelch counter skips the chunk that releases it, so with squelch the gap may be larger. */
    CHECK(s.squelched ? gap >= s.expect_gap + s.squelched : gap == s.expect_gap,
          "gap samples %u = pauses %u + squelch %u", (unsigned)gap, (unsigned)s.expect_gap,
          (unsigned)s.squelched);
    CHECK(s.squelched == 0, "no dead-carrier squelch on a live carrier (%u samples)", (unsigned)s.squelched);
    CHECK(g_cap.count >= min_fields && g_dec.locked, "decoded %d fields (min %d), locked at the end",
          g_cap.count, min_fields);
    CHECK(p >= min_psnr, "%s PSNR %.1f dB (min %.0f)", pauses ? "picture" : "full-frame", p, min_psnr);
#ifdef TEST_DSP_FM
    {
        uint32_t off = 0, bad = 0;
        int16_t block[4096];
        int fields = g_cap.count;
        uint32_t n;
        while ((n = vring_consumer_pull_i16(&reader, block, 4096)) != 0) {
            uint32_t i;
            if (n > s.n - off) {
                bad++;
                break;
            }
            for (i = 0; i < n; i++) {
                int ref = s.fm[off];
                bad += (ref == FM_GAP_SAMPLE) != (block[i] == FM_GAP_SAMPLE) ||
                       abs(ref - block[i]) > 128;
                s.fm[off++] = block[i];
            }
        }
        CHECK(off == s.n && !bad && !reader.overruns && reader.hdr->fs_hz == 7680000,
              "FM ring %u samples, %u gap or rounding errors, worker %zu bytes",
              off, bad, sizeof(fm_worker));
        decode(&s, ntsc);
        double score = g_cap.count ? psnr_vs_reference(&g_cap, !pauses) : 0;
        CHECK(g_dec.locked && g_cap.count == fields && score >= min_psnr && score >= p - 1,
              "8-bit FM %d fields, PSNR %.2f dB vs %.2f dB", g_cap.count, score, p);
        reader.hdr->stop_req = 1;
        CHECK(dsp_fm_resume(&fm_worker, 4000000U) && reader.hdr->state == 2 &&
              dsp_fm_process(&fm_worker, g_ring[0], 0) && reader.hdr->write_pos == reader.read_pos,
              "stop before gap fill and stay stopped");
    }
#endif
    free(s.fm);
}

static int dump(const char *path, const char *std, double secs, double rms)
{
    struct stream s;
    FILE *f;
    int ntsc = strcmp(std, "ntsc") == 0;
    if (!ntsc && strcmp(std, "pal") != 0)
        return 2;
    memset(&s, 0, sizeof(s));
    radio_start(ntsc, rms, 25.0, 300e3);
    run_radio(&s, (uint32_t)(secs * 1000.0), 1);
    f = fopen(path, "wb");
    if (!f || fwrite(s.fm, sizeof(int16_t), s.n, f) != s.n) {
        perror(path);
        return 1;
    }
    fclose(f);
    printf("wrote %s: %u samples at %u Hz (%s ring, FM_DECIM=%u), %u pauses\n", path, (unsigned)s.n,
           (unsigned)(FM_SLOT_SAMPLES * 1000U), RING_NAME, (unsigned)FM_DECIM, (unsigned)s.pauses);
    free(s.fm);
    return 0;
}

/*
 * Minimum PSNR per build, ~3 dB under what this bench measured when it was written (the run is
 * deterministic). Measured (picture PSNR, strong / AGC-low): watch/3 25.5 / 21.3, watch/4 34.1 /
 * 29.2, scan/4 33.8 / 29.9, scan/6 28.1 / 27.3 dB.
 */
#if IQ_RING_DECIM == 1U && FM_DECIM == 3U
#define PSNR_STRONG 22.0
#define PSNR_WEAK 18.0
#elif FM_DECIM == 4U
#define PSNR_STRONG 30.0
#define PSNR_WEAK 26.0
#else
#define PSNR_STRONG 25.0
#define PSNR_WEAK 24.0
#endif

/* Time continuous slots separately from the pause/AGC regression cases.
 * Generate once outside the timed region. The last pass through the real
 * worker checks that splitting the stages did not change the result. */
static double now_us(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) {
        perror("clock_gettime");
        exit(2);
    }
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static double publish_us;

static void timed_publish(const uint8_t *y, int w, int h, void *user)
{
    double start = now_us();
    if (fm_publish_planes(user, sizeof(mailbox), y, g_dec.frame_uv, w, h))
        exit(2);
    publish_us += now_us() - start;
}

static int by_time(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static int benchmark(int ntsc)
{
    enum { SLOTS = 200, REPS = 7 };
    static uint32_t iq[SLOTS][IQ_SLOT_SAMPLES];
    static int16_t video[FM_SLOT_SAMPLES];
    double fm[REPS], cvbs[REPS], pub[REPS], readback[REPS], total[REPS];
    double latency[REPS * SLOTS];
    cvbs_standard_t std = ntsc ? CVBS_NTSC : CVBS_PAL;
    uint32_t fields = 0;
    int i, pass;
    radio_start(ntsc, 4200, 25, 300e3);
    for (i = 0; i < SLOTS; i++)
        for (uint32_t j = 0; j < IQ_SLOT_SAMPLES; j++)
            iq[i][j] = radio_sample();

    for (pass = -1; pass < REPS; pass++) {
        double f = 0, c = 0, r = 0, worker = 0;
        uint32_t seq = 0;
        int rows = 0, color = 0;
        fm_init(mailbox);
        if (cvbs_decoder_init(&g_dec, FM_SLOT_SAMPLES * 1000, std, timed_publish, mailbox))
            return 1;
        cvbs_decoder_set_low_latency(&g_dec, 1, NULL);
        publish_us = 0;
        for (i = 0; i < SLOTS; i++) {
            double a = now_us();
            fm_slot_demod(iq[i], video, &g_dem, i == 0, 0);
            double b = now_us();
            cvbs_decoder_process(&g_dec, video, FM_SLOT_SAMPLES);
            double end = now_us();
            f += b - a;
            c += end - b;
            if (((fm_header_t *)mailbox)->seq != seq) {
                if (!fm_read_planes(mailbox, sizeof(mailbox), g_cap.frame, g_cap.uv,
                                    &seq, &rows, &color) || !color)
                    return 1;
                r += now_us() - end;
            }
        }
        fields = seq;
        g_cap.w = FM_WIDTH;
        g_cap.h = rows;
        if (!g_dec.locked || fields < 5 || dsp_slot_init(&dsp, mailbox, sizeof(mailbox), std))
            return 1;
        for (i = 0; i < SLOTS; i++) {
            double start = now_us();
            dsp_slot_process(&dsp, iq[i], 0);
            double elapsed = now_us() - start;
            worker += elapsed;
            if (pass >= 0)
                latency[pass * SLOTS + i] = elapsed;
        }
        seq = 0;
        if (!fm_read_planes(mailbox, sizeof(mailbox), picture, chroma, &seq, &rows, &color) ||
            !color || seq != fields || rows != g_cap.h ||
            memcmp(picture, g_cap.frame, (size_t)rows * FM_WIDTH) ||
            memcmp(chroma, g_cap.uv, (size_t)rows * FM_WIDTH / 2))
            return 1;
        if (pass >= 0) {
            fm[pass] = f / (double)SLOTS;
            cvbs[pass] = (c - publish_us) / (double)SLOTS;
            pub[pass] = publish_us / fields;
            readback[pass] = r / fields;
            total[pass] = worker / (double)SLOTS;
        }
    }
    double *metrics[] = {fm, cvbs, pub, readback, total};
    for (i = 0; i < 5; i++)
        qsort(metrics[i], REPS, sizeof(double), by_time);
    qsort(latency, REPS * SLOTS, sizeof(double), by_time);
    printf("%s,%u,%s,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n",
           RING_NAME, (unsigned)FM_DECIM, ntsc ? "NTSC" : "PAL", (unsigned)fields,
           psnr_vs_reference(&g_cap, 1), fm[REPS / 2], cvbs[REPS / 2], pub[REPS / 2],
           readback[REPS / 2], total[REPS / 2], latency[REPS * SLOTS * 99 / 100 - 1]);
    return 0;
}

#ifdef TEST_DSP_FM
/* Ideal NTSC FM carrier with alternating dark/bright fields every 100 ms.
 * Check actual decoded pixels and chroma after the viewer's ring reader. */
#ifdef XC_FAST_STIMULUS
/* Fixed-point oscillators for the small A7. The signal generator remains
 * outside the timed region. One turn is 2^32, with 12-bit table indices. */
#define PHASE_STEP(hz) ((uint32_t)((hz) * (4294967296.0 / 30720000.0) + 0.5))
#define LINE_AT(us) ((uint32_t)((us) * (4294967296.0 / 63.55555556)))
static uint16_t wave[4096];
static uint32_t burst[4096], active[2][4096];

static void init_stimulus(void)
{
    for (unsigned j = 0; j < 4096; ++j) {
        double s = sin(j * (2*M_PI/4096));
        wave[j] = (uint16_t)sat16(4200*s);
        burst[j] = 0U - PHASE_STEP(1e6 + 6e6*0.14*s);
        for (int b = 0; b < 2; ++b)
            active[b][j] = PHASE_STEP(3e6 + 6e6*((b ? 0.50 : 0.20)+0.12*s)) - PHASE_STEP(4e6);
    }
}
#endif

static int motion(int ms, int profile)
{
    double decode_us = 0;
    int decode_late = 0;
    double fm_us = 0, cvbs_us = 0;
    int late = 0;
#ifdef XC_FAST_STIMULUS
    uint32_t phase = 0, line_phase = 0, color_phase = 0;
    unsigned line = 0;
    init_stimulus();
#else
    double phase = 0;
#endif
    int16_t block[4096];
    int m, changes = 0, colored = 0, prev = 0;
    if (start_fm() || cvbs_decoder_init(&g_dec, 7680000, CVBS_NTSC, on_field, &g_cap))
        return 1;
    memset(&g_cap, 0, sizeof(g_cap));
    cvbs_decoder_set_low_latency(&g_dec, 1, NULL);
    for (m = 0; m < ms; m++) {
        uint32_t i, n;
        int bright = (m / 100) & 1;
        for (i = 0; i < IQ_SLOT_SAMPLES; i++) {
#ifdef XC_FAST_STIMULUS
            unsigned j = color_phase >> 20;
            uint32_t inc = 0U - PHASE_STEP(1e6);
            if (line_phase < (line < 3 ? LINE_AT(54) : LINE_AT(4.7)))
                inc = 0U - PHASE_STEP(1e6 + 6e6*0.286);
            else if (line_phase >= LINE_AT(5.3) && line_phase < LINE_AT(7.8) && line >= 8)
                inc = burst[j];
            else if (line_phase >= LINE_AT(9.8) && line_phase < LINE_AT(62) && line >= 20)
                inc = active[bright][j];
            phase += inc;
            color_phase += PHASE_STEP(3579545.45);
            uint32_t prior = line_phase;
            line_phase += PHASE_STEP(1e6/63.55555556);
            if (line_phase < prior && ++line == 262) line = 0;
            g_ring[0][i] = wave[((phase >> 20)+1024)&4095] | ((uint32_t)wave[phase >> 20] << 16);
#else
            double t = (m * (double)IQ_SLOT_SAMPLES + i) / 30.72e6;
            double lines = t * 1e6 / 63.55555556;
            double us = (lines - (int)lines) * 63.55555556;
            int line = (int)lines % 262;
            double w = 2 * M_PI * 3579545.45 * t;
            double v = 0;
            if (us < (line < 3 ? 54 : 4.7))
                v = -0.286;
            else if (us >= 5.3 && us < 7.8 && line >= 8)
                v = -0.14 * sin(w);
            else if (us >= 9.8 && us < 62 && line >= 20)
                v = (bright ? 0.50 : 0.20) + 0.12 * sin(w);
            phase += 2 * M_PI * (-1e6 + 6e6 * v) / 30.72e6;
            g_ring[0][i] = (uint16_t)sat16(4200 * cos(phase)) |
                           ((uint32_t)(uint16_t)sat16(4200 * sin(phase)) << 16);
#endif
        }
        /* Exclude synthesis and the frame checks from per-slot processing time. */
        double start = now_us();
        if (dsp_fm_process(&fm_worker, g_ring[0], 0))
            return 1;
        double split = now_us();
        double slot_decode = 0;
        while ((n = vring_consumer_pull_i16(&reader, block, 4096)) != 0) {
            double before = profile ? now_us() : 0;
            cvbs_decoder_process(&g_dec, block, (int)n);
            if (profile)
                slot_decode += now_us() - before;
        }
        double end = now_us();
        decode_us += slot_decode;
        decode_late += slot_decode > 1000.0;
        fm_us += split - start;
        cvbs_us += end - split;
        late += end - start > 1000.0;
        if (m % 100 == 99) {
            int y = 0, uv = 0, x;
            for (x = 100; x < 300; x++) {
                y += g_cap.frame[100 * FM_WIDTH + x];
                uv += abs(g_cap.uv[50 * FM_WIDTH + x] - 128);
            }
            y /= 200;
            if (m >= 100 && (bright ? y - prev : prev - y) > 40)
                changes++;
            prev = y;
            colored += g_dec.color_locked && uv > 200 * 5;
        }
    }
    printf("Mean us/slot: FM+publish %.2f, read+CVBS %.2f, total %.2f, >1ms %d/%d\n",
           fm_us/ms, cvbs_us/ms, (fm_us+cvbs_us)/ms, late, ms);
    if (profile)
        printf("Profile us/slot: ring+loop %.2f, CVBS %.2f, CVBS >1ms %d/%d\n",
               (cvbs_us - decode_us)/ms, decode_us/ms, decode_late, ms);
    printf("NTSC %d ms, %d fields, %d luma changes, %d color checks, %u overruns\n",
           ms, g_cap.count, changes, colored, reader.overruns);
    return !g_dec.locked || changes != ms / 100 - 1 || colored != ms / 100 || reader.overruns;
}
#endif

int main(int argc, char **argv)
{
#ifdef TEST_DSP_FM
    if (argc == 2 && !strcmp(argv[1], "--motion"))
        return motion(6000, 0);
    if (argc == 2 && !strcmp(argv[1], "--motion-profile"))
        return motion(6000, 1);
    if (argc == 1)
        CHECK(motion(300, 0) == 0, "changing NTSC luma and active chroma through FM ring");
#endif
    if (argc == 2 && !strcmp(argv[1], "--bench"))
        return benchmark(1) || benchmark(0);
    if (argc >= 5 && strcmp(argv[1], "--dump") == 0)
        return dump(argv[2], argv[3], atof(argv[4]), argc >= 6 ? atof(argv[5]) : 4200.0);
    if (argc > 1) {
        fprintf(stderr, "usage: %s [--bench | --dump FILE pal|ntsc SECONDS [IQ_RMS]]\n", argv[0]);
        return 2;
    }
    /* Three AGC states of the X1643 all carry video [C]: none of them may be squelched away. */
    scenario("ntsc_strong", 1, 4200.0, 240, 1, PSNR_STRONG);
    scenario("pal_strong", 0, 4200.0, 240, 1, PSNR_STRONG);
    scenario("ntsc_agc_mid", 1, 115.0, 240, 1, PSNR_STRONG);
    scenario("ntsc_agc_low", 1, 8.7, 240, 1, PSNR_WEAK);
    scenario("ntsc_no_pauses", 1, 4200.0, 160, 0, PSNR_STRONG);
    printf("kmod_sim %s/%u: %d checks, %s\n", RING_NAME, (unsigned)FM_DECIM, checks,
           failures ? "FAILED" : "passed");
    return failures ? 1 : 0;
}
