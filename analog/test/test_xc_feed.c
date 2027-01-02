/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_xc_feed: records of a simulated XC4500 loop -> xc_feed.h -> CVBS decoder.
 *
 * The radio and the stock DSP work follow the pattern measured on the goggles: every 41 ms,
 * 11.9 ms of IQ, a pause of 3.1 ms, 22.9 ms of IQ, a pause of 3.1 ms; and ten bursts of 836 us
 * in the long part, where the radio overtakes the loop by two laps.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#define XC_FEED_RECORDS 32768u /* twice the real one, so that a whole run fits */
#include "xc_feed.h"

#define CHUNK_US (1000.0 / 120.0)
#define TICKS_PER_US (27.0833333 / CHUNK_US)
#define TOTAL_CHUNKS 37000 /* 308 ms: must fit in the record ring */

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

static xc_feed_record_t *g_rec;
static int *g_true;        /* true chunk of every record */
static int8_t *g_video;    /* what the radio sent, 64 samples per chunk */
static volatile uint32_t g_started;

static double rnd(double a, double b)
{
    return a + (b - a) * (double)rand() / RAND_MAX;
}

/* Fill the record ring as the DSP would. Returns the number of records. */
static int run_loop(int lose)
{
    static const int active[2] = {1430, 2750};
    const int pause = 373;
    int start = 0, part = 0, n = 0;
    double now = 0;
    uint32_t timer0 = 0x100000; /* wraps during the test */

    while (start + active[part] + 10 < TOTAL_CHUNKS) {
        int k = 0, mark = 1;
        double begin = start * CHUNK_US, burst = part && lose ? begin + 2050 : 1e18;
        int bursts = 0;
        /* The last chunks before a pause are never used. */
        while (k < active[part] - 2) {
            int behind;
            double ready = begin + (k + 2) * CHUNK_US + rnd(0.2, 1.5);
            if (now < ready)
                now = ready;
            if (now >= burst && bursts < 10) {
                now = burst + 836;
                burst += 1000;
                bursts++;
            }
            /* Overtaken: the ring holds a newer lap at this place. */
            behind = (int)((now - begin) / CHUNK_US) - k;
            if (behind >= active[part] - k)
                behind = active[part] - 1 - k;
            k += behind / 360 * 360;
            if (k >= active[part] - 2)
                break;
            {
                xc_feed_record_t *r = &g_rec[n % (int)XC_FEED_RECORDS];
                memcpy(r->video, g_video + (size_t)(start + k) * 64, 64);
                r->header.ring = XC_FEED_RING_PHYS + (uint32_t)(k % 360) * 1024;
                r->header.timer = timer0 - (uint32_t)(int64_t)(now * TICKS_PER_US);
                r->header.mark = (uint32_t)(mark && n);
                r->header.count = (uint32_t)n;
                g_true[n++] = start + k;
                mark = 0;
            }
            now += 6.42;
            k++;
        }
        start += active[part] + pause;
        part ^= 1;
    }
    g_started = (uint32_t)n + 1;
    return n;
}

/* Every sample must come out at its own time, and everything else as a gap. */
static void test_places(int lose)
{
    static xc_feed_reader_t r;
    static int16_t out[4 * 7680];
    int n, i, chunk, seen = 0, worst = 0;
    long at = 0;

    for (i = 0; i < TOTAL_CHUNKS * 64; i++)
        g_video[i] = (int8_t)(rand() % 255 - 127);
    n = run_loop(lose);
    CHECK(n < (int)XC_FEED_RECORDS - 256, "%d records do not fit", n);
    xc_feed_attach(&r, g_rec, &g_started);
    r.next = 0;
    for (;;) {
        uint32_t got = xc_feed_pull(&r, out, 4 * 7680);
        if (!got)
            break;
        CHECK(got % 64 == 0, "%u samples", got);
        for (chunk = 0; chunk < (int)got / 64; chunk++, at++) {
            if (out[chunk * 64] == XC_FEED_GAP)
                continue;
            for (i = 0; i < 64; i++)
                if (out[chunk * 64 + i] != g_video[(size_t)g_true[seen] * 64 + (size_t)i] * 256)
                    break;
            CHECK(i == 64, "record %d has other samples", seen);
            if (abs((int)at + g_true[0] - g_true[seen]) > worst)
                worst = abs((int)at + g_true[0] - g_true[seen]);
            seen++;
        }
    }
    CHECK(seen == n, "%d of %d records", seen, n);
    CHECK(worst <= 1, "a chunk is %d places off", worst);
    CHECK(r.overruns == 0 && r.skipped == 0, "overruns");
    CHECK((r.clock.laps > 0) == lose, "%u laps", r.clock.laps);
    printf("places: lose=%d records=%d missing=%.1f %% laps=%u worst=%d chunk\n", lose, n,
           100.0 * r.clock.missing / (double)at, r.clock.laps, worst);
}

/* The reader starts late, falls behind, and sees the loop start again. */
static void test_reader(void)
{
    static xc_feed_reader_t r;
    static int16_t out[7680];
    uint32_t i;

    memset(g_rec, 0, XC_FEED_RECORDS * sizeof(*g_rec));
    g_started = 0;
    xc_feed_attach(&r, g_rec, &g_started);
    CHECK(xc_feed_pull(&r, out, 7680) == 0, "samples before the loop starts");
    g_started = 1;
    CHECK(xc_feed_pull(&r, out, 7680) == 0, "a record that is still on its way");
    for (i = 0; i < XC_FEED_RECORDS; i++) { /* the second lap of the ring */
        g_rec[i].header.ring = XC_FEED_RING_PHYS + (i + XC_FEED_RECORDS) % 360 * 1024;
        g_rec[i].header.count = i + XC_FEED_RECORDS;
        g_rec[i].header.timer = 0u - (i + XC_FEED_RECORDS) * 325u / 12u;
    }
    g_started = 2 * XC_FEED_RECORDS;
    CHECK(xc_feed_pull(&r, out, 7680) == 7680, "nothing after an overrun");
    CHECK(r.overruns == 1, "%u overruns", r.overruns);
    while (xc_feed_pull(&r, out, 7680))
        ;
    CHECK(r.next == 2 * XC_FEED_RECORDS - 1, "stopped at %u", r.next);
    g_started = 1;
    CHECK(xc_feed_pull(&r, out, 7680) == 0 && r.next == 0, "did not follow a new start");
}

static int g_fields;
static void on_field(const uint8_t *l, int w, int h, void *u)
{
    (void)l; (void)w; (void)h; (void)u;
    g_fields++;
}

/* skip: chunks of video before the start, to move it against the gaps. */
static void test_picture(int ntsc, int skip, double least)
{
    static cvbs_decoder_t d;
    static xc_feed_reader_t r;
    static int16_t iq[2 * 256], out[7680];
    double pi_ = 0, pq = 0, sq = 0, cnt = 0, ms = 0;
    uint32_t got;
    gen_t g;
    int c, i, k, x, y;

    gen_init(&g, 30.72e6);
    g.ntsc = ntsc;
    g.snr_db = 30;
    for (c = 0; c < skip; c++)
        gen_iq(&g, iq, 256);
    for (c = 0; c < TOTAL_CHUNKS; c++) {
        gen_iq(&g, iq, 256);
        for (i = 0; i < 64; i++) { /* phase step of each sample, then the mean of 4 */
            double v = 0;
            for (k = 0; k < 4; k++) {
                double re = iq[2 * (4 * i + k)], im = iq[2 * (4 * i + k) + 1];
                v += atan2(im * pi_ - re * pq, re * pi_ + im * pq);
                pi_ = re;
                pq = im;
            }
            g_video[(size_t)c * 64 + (size_t)i] = (int8_t)lrint(v / 4 / M_PI * 127.0);
        }
    }
    run_loop(1);
    cvbs_decoder_init(&d, XC_FEED_FS_HZ, ntsc ? CVBS_NTSC : CVBS_PAL, on_field, NULL);
    cvbs_decoder_set_low_latency(&d, 1, NULL);
    g_fields = 0;
    xc_feed_attach(&r, g_rec, &g_started);
    r.next = 0;
    while ((got = xc_feed_pull(&r, out, 7680)) != 0) {
        cvbs_decoder_process(&d, out, (int)got);
        ms += got / 7680.0;
    }
    gen_set_rows(ntsc ? 480 : 576);
    for (y = 20; y < d.height - 20; y++)
        for (x = 40; x < 680; x++) {
            double e = d.frame[y * 720 + x] - 255.0 * gen_shown(x / 720.0, y / (double)d.height, d.height);
            sq += e * e;
            cnt++;
        }
    printf("picture: %s %.0f ms, %d output frames, %u fields, locked=%d relocks=%u error=%.1f\n",
           ntsc ? "NTSC" : "PAL", ms, g_fields, d.fields, d.locked, d.relocks, sqrt(sq / cnt));
    CHECK(d.fields >= (ntsc ? 60 : 50) * ms / 1000 * least, "only %u fields", d.fields);
    CHECK(sqrt(sq / cnt) < 20, "the picture is wrong");
}

/* 60 s without a pause, as with the link search parked: nothing is missing. */
static void test_long_run(void)
{
    xc_feed_clock_t c = {0};
    uint32_t i, missing = 0;
    for (i = 0; i < 60u * 120000u; i++) {
        xc_feed_header_t h = {XC_FEED_RING_PHYS + i % XC_FEED_CHUNKS * XC_FEED_CHUNK_BYTES, 0, 0, i};
        h.timer = 0x100000u - (uint32_t)((uint64_t)i * 325u / 12u) - (uint32_t)(rand() % 20);
        missing += xc_feed_missing(&c, &h);
    }
    CHECK(missing == 0 && c.laps == 0, "%u chunks missing in %u laps", missing, c.laps);
    printf("long run: %u chunks, %u missing\n", i, missing);
}

int main(void)
{
    g_rec = calloc(XC_FEED_RECORDS, sizeof(*g_rec));
    g_true = calloc(TOTAL_CHUNKS, sizeof(*g_true));
    g_video = calloc(TOTAL_CHUNKS, 64);
    if (!g_rec || !g_true || !g_video)
        return 1;
    CHECK(sizeof(xc_feed_record_t) == 96, "record size");
    test_places(0);
    test_places(1);
    test_reader();
    test_long_run();
    test_picture(1, 0, 0.85);
    test_picture(0, 480, 0.85);
    test_picture(0, 0, 0.4); /* the worst place: a gap hides every other vertical sync */
    puts(g_fail ? "xc_feed: FAILED" : "xc_feed: ok");
    return g_fail != 0;
}
