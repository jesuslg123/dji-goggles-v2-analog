/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_dvr_ctl: when the DVR starts and stops, and whether the decoder's lock tells video from noise.
 *   test_dvr_ctl             the checks
 *   test_dvr_ctl FILE...     the answer over recordings of feed_record
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"
#include "dvr_ctl.h"
#include "xc_feed.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

#define FS 7680000
#define PULL (FS / 1000)

static cvbs_decoder_t g_dec;
static dvr_signal_t g_sig;
static uint32_t g_ms, g_least, g_most; /* good looks in percent, per half second */

static void listen(void)
{
    cvbs_decoder_init(&g_dec, FS, CVBS_NTSC, NULL, NULL);
    cvbs_decoder_set_low_latency(&g_dec, 1, NULL);
    memset(&g_sig, 0, sizeof(g_sig));
    g_ms = 0;
    g_least = 100;
    g_most = 0;
}

static int pull(const int16_t *v, int n)
{
    uint32_t looks = g_sig.looks, good = g_sig.good;
    int video;
    cvbs_decoder_process(&g_dec, v, n);
    video = dvr_signal_step(&g_sig, ++g_ms, (uint32_t)n, g_dec.locked && g_dec.coast_cnt <= DVR_LOCK_COAST);
    if (g_sig.looks == 0 && looks) {
        uint32_t p = good * 100u / looks;
        g_least = p < g_least ? p : g_least;
        g_most = p > g_most ? p : g_most;
    }
    return video;
}

static double rnd(void) { return 2.0 * rand() / RAND_MAX - 1.0; }

/* kind 0: video, 1: noise over the whole range, 2: soft noise, 3: nearly silence. 3 ms in 20 are a pause. */
static int feed(int kind, int noise, int ms)
{
    static int16_t v[PULL];
    static uint32_t t;
    int video = 0, i;
    for (; ms > 0; ms--) {
        for (i = 0; i < PULL; i++, t++) {
            double x = kind == 0 ? 0 : kind == 1 ? 32000 * rnd() : kind == 2 ? 6000 * (rnd() + rnd() + rnd()) : 300 * rnd();
            if (kind == 0) {
                double line = (double)t * 15734.264 / FS, at = line - (double)(uint32_t)line;
                uint32_t row = (uint32_t)line % 262u;
                x = row < 3 ? (at < 0.42 ? -14000 : -5000) : at < 0.074 ? -14000 : at < 0.16 ? -5000 : 3000 + 8000 * at;
                x += noise * rnd();
            }
            v[i] = (int16_t)(x > 32000 ? 32000 : x < -32000 ? -32000 : x);
            if (g_ms % 20 < 3)
                v[i] = XC_FEED_GAP;
        }
        video = pull(v, PULL);
    }
    return video;
}

static void test_signal(void)
{
    static const char *const name[] = {"video", "noise", "soft noise", "silence"};
    int kind, k;

    for (kind = 1; kind < 4; kind++) {
        listen();
        CHECK(!feed(kind, 0, 10000), "%s taken for video", name[kind]);
        CHECK(g_most < DVR_NOISE_PERCENT, "%s follows lines %u %% of the time", name[kind], g_most);
        printf("%-12s follows lines at most %u %%\n", name[kind], g_most);
    }
    listen();
    CHECK(feed(0, 1500, 2000), "video not seen");
    g_least = 100;
    CHECK(feed(0, 1500, 8000), "video lost");
    CHECK(g_least > DVR_VIDEO_PERCENT, "video follows only %u %%", g_least);
    printf("%-12s follows lines at least %u %%\n", name[0], g_least);
    for (k = 0; k < 4; k++) {
        CHECK(!feed(1, 0, 1500), "still video 1.5 s after it ended");
        CHECK(feed(0, 1500, 1500), "not seen 1.5 s after it came back");
    }
    CHECK(feed(1, 0, 200) == 1, "a loss of 0.2 s counts");
    /* The DSP stopped: no samples at all. */
    for (k = 0; k < 1100; k++)
        dvr_signal_step(&g_sig, ++g_ms, 0, 1);
    CHECK(!g_sig.video, "video without samples");
}

static void test_control(void)
{
    dvr_ctl_t c = {.lost_ms = 10000};
    uint32_t t = 0xffffff00u, n = 7; /* the clock wraps, and presses from before do not count */
    int k;

    c.presses = n;
    CHECK(dvr_ctl_step(&c, t, n, 1, 0, DVR_AUTO_OFF) == DVR_NOTHING, "starts alone");
    CHECK(dvr_ctl_step(&c, t, ++n, 1, 0, DVR_AUTO_OFF) == DVR_START, "the button does not start");
    CHECK(dvr_ctl_step(&c, t, n, 1, 0, DVR_AUTO_OFF) == DVR_NOTHING && c.recording, "one press, two actions");
    for (k = 0; k < 9; k++) /* lost for 9 s, back, lost for 9 s */
        CHECK(dvr_ctl_step(&c, t += 1000, n, 0, 0, DVR_AUTO_OFF) == DVR_NOTHING, "ended after %d s", k + 1);
    CHECK(dvr_ctl_step(&c, t += 10, n, 1, 0, DVR_AUTO_OFF) == DVR_NOTHING, "ended with video");
    for (k = 0; k < 9; k++)
        CHECK(dvr_ctl_step(&c, t += 1000, n, 0, 0, DVR_AUTO_OFF) == DVR_NOTHING, "the time does not start again");
    CHECK(dvr_ctl_step(&c, t += 1000, n, 0, 0, DVR_AUTO_OFF) == DVR_STOP_LOST && !c.recording, "does not end after 10 s");
    CHECK(dvr_ctl_step(&c, t += 1000, n, 1, 0, DVR_AUTO_OFF) == DVR_NOTHING, "starts alone when the video is back");

    CHECK(dvr_ctl_step(&c, t, ++n, 0, 0, DVR_AUTO_OFF) == DVR_START, "does not start without video");
    CHECK(dvr_ctl_step(&c, t + 9999, n, 0, 0, DVR_AUTO_OFF) == DVR_NOTHING, "ended too early");
    CHECK(dvr_ctl_step(&c, t + 10000, n, 0, 0, DVR_AUTO_OFF) == DVR_STOP_LOST, "records noise for ever");

    CHECK(dvr_ctl_step(&c, t, ++n, 1, 0, DVR_AUTO_OFF) == DVR_START, "no start");
    CHECK(dvr_ctl_step(&c, t += 5, ++n, 1, 0, DVR_AUTO_OFF) == DVR_STOP && !c.recording, "the button does not stop");
    CHECK(dvr_ctl_step(&c, t, n += 2, 1, 0, DVR_AUTO_OFF) == DVR_NOTHING, "two presses at once do something");
    CHECK(dvr_ctl_step(&c, t, ++n, 1, 0, DVR_AUTO_OFF) == DVR_START, "no start");
    CHECK(dvr_ctl_step(&c, t, n, 1, 1, DVR_AUTO_OFF) == DVR_NOTHING && !c.recording, "card full: still recording");
    CHECK(dvr_ctl_step(&c, t, ++n, 1, 1, DVR_AUTO_OFF) == DVR_START, "card full: the next press does not start");

    c.lost_ms = 0;
    CHECK(dvr_ctl_step(&c, t + 3600000u, n, 0, 0, DVR_AUTO_OFF) == DVR_NOTHING, "0 means only the button");
}

/* A step each 100 ms for `ms`. Returns the first thing that happens, and when in *at. */
static dvr_action_t run(dvr_ctl_t *c, uint32_t *t, uint32_t n, int video, dvr_auto_t a, uint32_t ms, uint32_t *at)
{
    dvr_action_t first = DVR_NOTHING, what;
    uint32_t k;
    for (k = 100; k <= ms; k += 100) {
        what = dvr_ctl_step(c, *t += 100, n, video, 0, a);
        if (what != DVR_NOTHING) {
            CHECK(first == DVR_NOTHING, "two things happen: %d, %d", (int)first, (int)what);
            first = what;
            *at = k;
        }
    }
    return first;
}

static void test_auto(void)
{
    dvr_ctl_t c = {.lost_ms = 10000};
    uint32_t t = 0xfffff000u, n = 0, at = 0;
    int k;

    CHECK(run(&c, &t, n, 0, DVR_AUTO_ON, 30000, &at) == DVR_NOTHING, "starts without video");
    for (k = 0; k < 9; k++) /* noise that looks like video for a moment */
        CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 1500, &at) == DVR_NOTHING && run(&c, &t, n, 0, DVR_AUTO_ON, 500, &at) == DVR_NOTHING,
              "starts with 1.5 s of video");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 60000, &at) == DVR_START_AUTO && at >= 2000 && at <= 2200, "starts after %u ms", at);
    CHECK(run(&c, &t, n, 0, DVR_AUTO_ON, 9000, &at) == DVR_NOTHING, "a short loss ends it");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING && c.recording, "a short loss changes something");
    CHECK(run(&c, &t, n, 0, DVR_AUTO_ON, 15000, &at) == DVR_STOP_LOST, "a long loss does not end it");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_START_AUTO, "new video, no new recording");
    /* The button has the last word. */
    CHECK(dvr_ctl_step(&c, t += 100, ++n, 1, 0, DVR_AUTO_ON) == DVR_STOP, "the button does not stop");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 60000, &at) == DVR_NOTHING, "undoes the button");
    CHECK(run(&c, &t, n, 0, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING && run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING,
          "a short loss undoes the button");
    CHECK(run(&c, &t, n, 0, DVR_AUTO_ON, 11000, &at) == DVR_NOTHING && run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_START_AUTO,
          "not again after the video was away");
    /* A full card is not tried again and again. */
    CHECK(dvr_ctl_step(&c, t += 100, n, 1, 1, DVR_AUTO_ON) == DVR_NOTHING && !c.recording, "card full: still recording");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 60000, &at) == DVR_NOTHING, "card full: starts again");
    /* Switched off and on by the person: that means now. */
    CHECK(run(&c, &t, n, 1, DVR_AUTO_OFF, 5000, &at) == DVR_NOTHING, "starts while it is off");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_WAIT, 5000, &at) == DVR_NOTHING, "starts while it cannot");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_START_AUTO && at == 100, "switched on with video: %u ms", at);
    CHECK(run(&c, &t, n, 1, DVR_AUTO_OFF, 5000, &at) == DVR_NOTHING && c.recording, "switched off: the recording ends");
    CHECK(run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING, "switched on while it records");
    CHECK(dvr_ctl_step(&c, t += 100, ++n, 1, 0, DVR_AUTO_ON) == DVR_STOP && run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING,
          "switched on while it recorded, and then undoes the button");
    /* The last file is being closed: wait, and that is not "switched on". */
    CHECK(run(&c, &t, n, 1, DVR_AUTO_WAIT, 1000, &at) == DVR_NOTHING && run(&c, &t, n, 1, DVR_AUTO_ON, 5000, &at) == DVR_NOTHING,
          "waiting counts as switching on");
    c = (dvr_ctl_t){0}; /* only the button ends it: new video still needs the old one to go */
    CHECK(run(&c, &t, n = 0, 1, DVR_AUTO_ON, 5000, &at) == DVR_START_AUTO && run(&c, &t, n, 0, DVR_AUTO_ON, 60000, &at) == DVR_NOTHING,
          "0 and by itself");
}

static void test_button(void)
{
    dvr_button_t b = {0};
    CHECK(dvr_button(&b, 0, 5) == DVR_KEY_NONE, "an up from the menu counts");
    CHECK(dvr_button(&b, 1, 100) == DVR_KEY_NONE, "acts on down");
    CHECK(dvr_button(&b, 2, 400) == DVR_KEY_NONE, "acts on a repeat");
    CHECK(dvr_button(&b, 0, 1599) == DVR_KEY_PRESS, "a short press");
    CHECK(dvr_button(&b, 0, 1700) == DVR_KEY_NONE, "one press, two ups");
    dvr_button(&b, 1, 2000);
    CHECK(dvr_button(&b, 0, 3500) == DVR_KEY_LEAVE, "a long press does not leave");
}

static int recording(const char *path)
{
    static int16_t v[1 << 16];
    static xc_feed_record_t r;
    xc_feed_clock_t clock = {0};
    int n = 0, last = -1;
    FILE *f = fopen(path, "rb");
    if (!f)
        return perror(path), 1;
    listen();
    while (fread(&r, sizeof(r), 1, f) == 1) {
        uint32_t gap = xc_feed_missing(&clock, &r.header), i;
        for (; gap; gap--)
            for (i = 0; i < 64; i++) {
                v[n++] = XC_FEED_GAP;
                if (n == PULL)
                    n = 0, pull(v, PULL);
            }
        for (i = 0; i < 64; i++) {
            v[n++] = (int16_t)((r.video[i] == -128 ? -127 : r.video[i]) * 256);
            if (n == PULL) {
                n = 0;
                if (pull(v, PULL) != last)
                    printf("  %6.1f s: %s\n", g_ms / 1000.0, (last = g_sig.video) ? "video" : "none");
            }
        }
    }
    fclose(f);
    printf("%s: %.1f s, follows lines %u to %u %% of each half second\n", path, g_ms / 1000.0, g_least, g_most);
    return 0;
}

int main(int argc, char **argv)
{
    int i, bad = 0;
    for (i = 1; i < argc; i++)
        bad |= recording(argv[i]);
    if (argc > 1)
        return bad;
    test_signal();
    test_control();
    test_auto();
    test_button();
    puts(g_fail ? "FAILED" : "dvr control passed");
    return g_fail != 0;
}
