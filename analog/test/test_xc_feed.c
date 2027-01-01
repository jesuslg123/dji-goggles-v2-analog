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
            double e = d.frame[y * 720 + x] - 255.0 * gen_picture(x / 720.0, y / (double)d.height);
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

/* The reader keeps up, then stops for some ms, and must go on with the newest at the right time. */
static void test_jump_places(int ms, int limit_ms)
{
    static xc_feed_reader_t r;
    static int16_t out[1920];
    int n = run_loop(0), stop, worst = 0, runs = 0, sure = 0;

    for (stop = 1500; stop + ms * 120 + 3000 < n; stop += 331, runs++) {
        int seen = 0, error = 0, i, last = 0;
        long at = 0;
        uint32_t end, got;
        if (runs % 2) { /* every other time, with a pause of the radio only half handed out */
            int m = stop;
            while (m < n && !g_rec[m].header.mark)
                m++;
            m = (m + 60) / 60 * 60 + 1;
            if (m + ms * 120 + 3000 < n)
                stop = m;
        }
        end = (uint32_t)(stop + ms * 120);
        g_started = 1;
        xc_feed_attach(&r, g_rec, &g_started);
        r.next = 0;
        r.most = (uint32_t)limit_ms * XC_FEED_MS;
        for (uint32_t t = 1; t < end + 2500; t += 60) { /* turns of 0.5 ms */
            g_started = t > (uint32_t)stop && t < end ? g_started : t;
            if (t > (uint32_t)stop && t < end)
                continue; /* the reader sleeps, the DSP goes on */
            while ((got = xc_feed_pull(&r, out, 1920)) != 0) {
                for (i = 0; i < (int)got / 64; i++, at++) {
                    if (out[i * 64] == XC_FEED_GAP)
                        continue;
                    last = (int)at;
                    seen++;
                }
                if (t + 60 > (uint32_t)stop && t <= (uint32_t)stop && r.gap)
                    break;
            }
            if (r.next > 0 && !r.gap) /* the last record handed out */
                error = abs(last + g_true[0] - g_true[r.next - 1]);
        }
        CHECK(r.jumps == (ms > limit_ms), "%d ms, limit %d: %u jumps", ms, limit_ms, r.jumps);
        CHECK(r.jumps || seen == (int)r.next, "records left out without a jump");
        CHECK(r.late[0] == (ms > 5) && r.late[3] == (ms > 20) && (ms < 5 || r.worst >= (uint32_t)ms * 120 - 120) &&
              r.worst <= (uint32_t)ms * 120 + 120, "%d ms counted as %u %u, worst %u", ms, r.late[0], r.late[3], r.worst);
        worst = error > worst ? error : worst;
        sure += error <= 1;
    }
    printf("jump: %3d ms late, limit %2d: %d runs, %d right within a chunk, worst %d chunks\n", ms, limit_ms, runs, sure, worst);
    CHECK(runs > 15 && worst <= 20, "%d runs, %d chunks wrong", runs, worst);
}

/* A picture without pauses (the search parked), with stops in the middle. How long until all rows are right again? */
static void test_jump_picture(int ntsc, int ms, int limit_ms, double most)
{
    static cvbs_decoder_t d;
    static xc_feed_reader_t r;
    static int16_t out[1920];
    static uint8_t want[720 * 576];
    const uint32_t size = 720u * (ntsc ? 480u : 576u);
    uint32_t t, got, stop, end, i, lost = 0, runs = 0;
    double worst = 0, sum = 0;

    for (i = 0; i < XC_FEED_RECORDS; i++) {
        memcpy(g_rec[i].video, g_video + (size_t)i * 64, 64);
        g_rec[i].header = (xc_feed_header_t){XC_FEED_RING_PHYS + i % 360 * 1024, 0u - (uint32_t)((uint64_t)i * 325u / 12u), 0, i};
    }
    for (stop = 11000; stop < 14000; stop += 370, runs++) { /* over more than a field */
        double back = 0;
        uint32_t before = 0;
        end = stop + (uint32_t)ms * 120;
        cvbs_decoder_init(&d, XC_FEED_FS_HZ, ntsc ? CVBS_NTSC : CVBS_PAL, on_field, NULL);
        cvbs_decoder_set_low_latency(&d, 1, NULL);
        g_started = 1;
        xc_feed_attach(&r, g_rec, &g_started);
        r.next = 0;
        r.most = (uint32_t)limit_ms * XC_FEED_MS;
        for (t = 1; t < XC_FEED_RECORDS - 200u && t < end + 12000; t += 60) {
            double sq = 0;
            if (t > stop && t < end)
                continue;
            if (t <= stop) {
                memcpy(want, d.frame, size); /* the picture does not move */
                before = d.lock_losses;
            } else if (t - 60 < end) {
                memset(d.frame, 0, size); /* so that a row left as it was cannot pass for a new one */
            }
            g_started = t;
            while ((got = xc_feed_pull(&r, out, 1920)) != 0)
                cvbs_decoder_process(&d, out, (int)got);
            if (t < end || back > 0)
                continue;
            for (i = 720 * 20; i < size - 720 * 20; i += 7) {
                double e = (double)d.frame[i] - want[i];
                sq += e * e;
            }
            if (sqrt(sq / ((size - 720 * 40) / 7)) < 10)
                back = (t - end) / 120.0 + 0.5;
        }
        lost += d.lock_losses - before;
        CHECK(back > 0, "stop at %u: the picture does not come back", stop);
        CHECK(r.jumps == (ms > limit_ms), "%u jumps", r.jumps);
        worst = back > worst ? back : worst;
        sum += back;
    }
    printf("jump picture: %s %3d ms late, limit %2d: %u runs, locks lost %u, all rows new after %.0f ms, worst %.0f\n",
           ntsc ? "NTSC" : "PAL ", ms, limit_ms, runs, lost, sum / runs, worst);
    CHECK(worst < most, "too long");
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
    test_jump_places(4, 20);
    test_jump_places(15, 20);
    test_jump_places(15, 5);
    test_jump_places(30, 20);
    test_jump_places(100, 20);
    test_picture(1, 0, 0.85);
    test_jump_picture(1, 8, 5, 80);
    test_jump_picture(1, 30, 20, 80);
    test_jump_picture(1, 50, 20, 80);
    test_jump_picture(1, 100, 20, 99);
    test_picture(0, 480, 0.85);
    test_jump_picture(0, 8, 5, 80);
    test_jump_picture(0, 30, 20, 80);
    test_jump_picture(0, 50, 20, 80);
    test_jump_picture(0, 100, 20, 99);
    test_picture(0, 0, 0.4); /* the worst place: a gap hides every other vertical sync */
    puts(g_fail ? "xc_feed: FAILED" : "xc_feed: ok");
    return g_fail != 0;
}
