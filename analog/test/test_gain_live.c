/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_gain_live: view/gain_radio.h, view/gain_live.h and the tool view/gain_set.c on made-up goggles. The radio follows
 * the four gain words, DJI's search moves them while it is not parked, and in each scene something else goes wrong.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <pthread.h>

#include "gain_live.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NF 2475
static const uint16_t STATE[4] = {1, 0, 5, 0};
static uint32_t g_page[1024], g_was[1024];
static xc_feed_record_t *g_rec;
static uint32_t g_n, g_hold;
static struct { int deaf, back, busy; } g_bad; /* the level does not follow; DJI writes its own; always changing */
static gain_live_t g_live;
static xc_park_t g_park;

static void four(uint32_t *page, int gain)
{
    page[GAIN_FOUR / 4] = page[GAIN_FOUR / 4 + 1] = ((uint32_t)gain & 0xFFFFu) * 0x10001u;
}
static void stock(uint32_t *page)
{
    for (uint32_t i = 0; i < 1024; i++)
        page[i] = i * 2654435761u;
    page[GAIN_WAIT / 4] = 0;
    page[GAIN_STATE / 4] = STATE[0] | (uint32_t)STATE[1] << 16;
    page[GAIN_STATE / 4 + 1] = STATE[2] | (uint32_t)STATE[3] << 16;
    page[GAIN_TUNED / 4] = (uint32_t)NF << 16 | 0xABu;
    page[GAIN_SILENT / 4] = 1u << 16 | 4;
    four(page, 9);
}
/* Nothing but the four gains may differ from before. */
static int only_gains(const uint32_t *page)
{
    for (uint32_t i = 0; i < 1024; i++)
        if (i != GAIN_FOUR / 4 && i != GAIN_FOUR / 4 + 1 && page[i] != g_was[i])
            return 0;
    return 1;
}
static int radio_gain(void) { return (int16_t)(uint16_t)g_page[GAIN_FOUR / 4]; }

static void begin(void)
{
    stock(g_page);
    memcpy(g_was, g_page, sizeof(g_was));
    memset(&g_bad, 0, sizeof(g_bad));
    memset(&g_park, 0, sizeof(g_park));
    g_n = 5000;
    g_hold = 0;
    gain_live_begin(&g_live, g_page, STATE, NF, g_n);
}

static void run(double level, int ms, int locked)
{
    while (ms-- > 0) {
        double a;
        if (!g_hold && ms % 5 == 0) /* DJI's search at work */
            four(g_page, 5 + rand() % 10);
        if (g_bad.back && g_hold && ms % 50 == 0)
            four(g_page, 7);
        g_page[GAIN_WAIT / 4] = g_bad.busy || (!g_hold && ms % 5 < 3) ? 3 : 0;
        g_n += 120;
        a = sqrt(2 * pow(10, (level + (g_bad.deaf ? 0 : radio_gain())) / 10));
        for (uint32_t k = 0; k < 8; k++)
            for (int s = 0; s < 2; s++) {
                double w = 6.2831853 * rand() / RAND_MAX, i = a * cos(w), q = a * sin(w);
                xc_feed_record_t *r = &g_rec[(g_n - 2 - 4 * k) % XC_FEED_RECORDS];
                r->iq[2 * s] = (int16_t)(i > 4000 ? 4000 : i < -4000 ? -4000 : i);
                r->iq[2 * s + 1] = (int16_t)(q > 4000 ? 4000 : q < -4000 ? -4000 : q);
            }
        g_hold = gain_live_step(&g_live, &g_park, g_rec, g_n, locked);
    }
    g_page[GAIN_WAIT / 4] = g_was[GAIN_WAIT / 4];
}

static void gave_up(const char *want)
{
    CHECK(g_live.phase == GAIN_LIVE_OFF && g_live.gave_up && strcmp(g_live.gave_up, want) == 0, "wanted '%s', got phase %d '%s'",
          want, g_live.phase, g_live.gave_up ? g_live.gave_up : "nothing");
}

static void test_live(void)
{
    uint16_t nf;
    /* As it should be: the search has its time, then it rests, 20 dB, and up and down with the signal. */
    begin();
    run(38, 90, 0);
    CHECK(g_hold == 0 && g_live.phase == GAIN_LIVE_TUNED, "parked before the search had its time");
    run(38, 60, 0);
    CHECK(g_hold == 1 && g_live.phase == GAIN_LIVE_ON && radio_gain() == 20, "not on: phase %d gain %d", g_live.phase, radio_gain());
    run(38, 5000, 0);
    CHECK(g_hold == 1 && radio_gain() == 20, "let go without a picture, or moved the gain");
    run(60, 1500, 1);
    CHECK(radio_gain() < 6 && radio_gain() > -10, "not down: %d", radio_gain());
    run(15, 6000, 1);
    CHECK(radio_gain() > 35, "not up: %d", radio_gain());
    run(-30, 5000, 0);
    CHECK(radio_gain() == 40 && g_hold == 1 && g_live.phase == GAIN_LIVE_ON, "lost signal: gain %d hold %u phase %d", radio_gain(), g_hold, g_live.phase);
    run(38, 1000, 1);
    CHECK(g_live.phase == GAIN_LIVE_ON && radio_gain() >= 12 && radio_gain() <= 28, "signal back: gain %d", radio_gain());
    CHECK(only_gains(g_page), "wrote something else");

    /* A new channel: the radio shows the old one a little longer. */
    nf = NF + 40;
    gain_live_tuned(&g_live, nf, g_n);
    run(38, 400, 0);
    CHECK(g_hold == 0 && g_live.phase == GAIN_LIVE_TUNED, "took the old channel for the new one");
    g_page[GAIN_TUNED / 4] = (uint32_t)nf << 16 | 0xABu;
    run(38, 100, 0);
    CHECK(g_live.phase == GAIN_LIVE_ON && radio_gain() == 20, "not on after the new channel");
    /* The DSP loop starts again. */
    g_n = 0;
    run(38, 50, 0);
    CHECK(g_live.phase == GAIN_LIVE_TUNED && g_hold == 0, "went on after a new start of the DSP");
    run(38, 200, 0);
    CHECK(g_live.phase == GAIN_LIVE_ON, "not on after a new start of the DSP");

    /* Everything that must stop it. Afterwards xc_park.h decides, and nothing is written any more. */
    begin();
    g_page[GAIN_SILENT / 4] = g_was[GAIN_SILENT / 4] = 4;
    run(38, 3100, 1);
    gave_up("the silence mark is not 1");
    CHECK(g_hold == 1 && g_park.hold, "xc_park.h does not work afterwards");
    begin();
    g_live.radio.state[2] = 2;
    run(38, 3100, 1);
    gave_up("another state of the link");
    begin();
    gain_live_tuned(&g_live, 0, g_n);
    run(38, 3100, 1);
    gave_up("another frequency");
    begin();
    g_bad.busy = 1;
    run(38, 3100, 1);
    gave_up("the radio is changing the gain");
    begin();
    run(38, 105, 1);
    g_bad.busy = 1;
    run(38, 700, 1);
    gave_up("the radio is changing the gain");
    CHECK(radio_gain() != 20, "wrote while busy");
    begin();
    run(38, 200, 1);
    g_page[GAIN_SILENT / 4] = 4;
    run(38, 150, 1);
    gave_up("the silence mark is not 1");
    begin();
    run(38, 200, 1);
    g_bad.back = 1;
    run(38, 200, 1);
    gave_up("somebody else changed the gain");
    CHECK(radio_gain() == 7, "wrote over the other's gain");
    begin();
    run(38, 200, 1);
    g_page[GAIN_FOUR / 4] ^= 1;
    run(38, 150, 1);
    gave_up("these are not four equal gains");
    begin();
    g_bad.deaf = 1;
    run(75, 3000, 1);
    CHECK(g_live.phase == GAIN_LIVE_ON, "clipped: nobody can tell whether it obeys");
    begin();
    g_bad.deaf = 1;
    run(68, 3000, 1);
    gave_up("the level does not follow the gain");
    /* The third failed response arrives while no further gain can be requested. */
    begin();
    run(38, 200, 1);
    g_live.rule.gain = g_live.set = XC_GAIN_MOST;
    four(g_page, XC_GAIN_MOST);
    g_live.rule.deaf = 2;
    g_live.rule.step = 4;
    g_live.rule.before = 10000;
    run(40 - XC_GAIN_MOST, 200, 1);
    gave_up("the level does not follow the gain");
    /* Busy for a moment only: written later. */
    begin();
    run(38, 200, 1);
    g_bad.busy = 1;
    run(60, 200, 1);
    CHECK(radio_gain() == 20 && g_live.phase == GAIN_LIVE_ON, "wrote while busy");
    g_bad.busy = 0;
    run(60, 100, 1);
    CHECK(radio_gain() < 20 && g_live.phase == GAIN_LIVE_ON, "not written after the wait");
}

/* ---- the tool, as a program of its own ---- */

static uint8_t *g_mem;
static uint32_t *word(uint32_t phys) { return (uint32_t *)(void *)(g_mem + (phys - XC_FEED_PHYS)); }
static volatile int g_dsp = 1, g_stop;
static volatile int g_radio; /* what it does with a command: 0 nothing, 1 obeys, 2 loses the silence mark too */
static uint32_t *g_words;
static int g_commands;
static uint8_t g_frame[21];
static ssize_t taken(void) { return pread(g_commands, g_frame, sizeof(g_frame), 0); }
/* As the X1643 does: the first two gains, and a wait. */
static void obey(void)
{
    static int wait;
    if (wait && --wait == 0)
        g_words[GAIN_WAIT / 4] = 0;
    if (!g_radio || taken() != 20)
        return;
    g_words[GAIN_FOUR / 4] = (uint32_t)(g_frame[18] | g_frame[19] << 8) * 0x10001u;
    g_words[GAIN_WAIT / 4] = 5;
    wait = 10;
    if (g_radio == 2)
        g_words[GAIN_SILENT / 4] = 4;
    g_radio = 0;
}
static void *dsp(void *arg)
{
    (void)arg;
    while (!g_stop) {
        if (g_dsp)
            __atomic_fetch_add(word(XC_FEED_PHYS + XC_FEED_COUNT_OFF), 60, __ATOMIC_RELAXED);
        obey();
        usleep(500);
    }
    return NULL;
}
static int tool(const char *args)
{
    char line[256];
    snprintf(line, sizeof(line), "%s %s > build/gain_set.out 2>&1", TOOL, args);
    int r = system(line);
    return WIFEXITED(r) ? WEXITSTATUS(r) : -1;
}

/* The tool's `send`, with an empty command channel before it. */
static int sent(const char *args, int radio)
{
    CHECK(ftruncate(g_commands, 0) == 0, "command file");
    g_radio = radio;
    return tool(args);
}

static void test_send(uint32_t *page)
{
    static const uint8_t want[20] = {0x54, 0x4D, 0x05, 0x06, 12, 0, 0, 0, 0, 0, 0xAB, 0x09, 4, 0, 0xFF, 0x7F, 1, 0, 0xFD, 0xFF};
    stock(page);
    memcpy(g_was, page, sizeof(g_was));
    CHECK(sent("send -3 2475 1 0 5 0", 1) == 0 && taken() == 20 && memcmp(g_frame, want, 20) == 0, "send: 12 less, or another frame");
    CHECK(page[GAIN_FOUR / 4] == 0xFFFDFFFDu && page[GAIN_FOUR / 4 + 1] == 0x00090009u, "send: not the first two");
    CHECK(sent("set 9 2475 1 0 5 0", 0) == 1 && taken() == 0, "set: took two pairs for four equal gains");
    CHECK(sent("send 9 2475 1 0 5 0", 1) == 0 && memcmp(g_was, page, sizeof(g_was)) == 0, "send: not undone");
    CHECK(sent("send 9 2475 1 0 5 0", 1) == 0 && memcmp(g_was, page, sizeof(g_was)) == 0, "send: the same gain");
    CHECK(sent("send 3 2475 1 0 5 0", 0) == 1 && taken() == 20, "send: a deaf radio went unnoticed");
    CHECK(sent("send 3 2475 1 0 5 0", 2) == 1 && taken() == 20, "send: the lost silence mark went unnoticed");
    stock(page);
    page[GAIN_FOUR / 4] ^= 1;
    CHECK(sent("send 3 2475 1 0 5 0", 0) == 1 && taken() == 0, "send: two unequal gains");
    stock(page);
    unlink(GAIN_COMMANDS);
    CHECK(tool("send 3 2475 1 0 5 0") == 1 && memcmp(g_was, page, sizeof(g_was)) == 0, "send: no command channel");
}

static void test_tool(void)
{
    static const struct { const char *args; uint32_t offset, value; int code; } wrong[] = {
        {"set 15 2475 1 0 5", 0, 0, 2}, {"set x 2475 1 0 5 0", 0, 0, 2}, {"set 15 99999 1 0 5 0", 0, 0, 2}, {"", 0, 0, 2},
        {"set 22 2475 1 0 5 0", 0, 0, 1}, {"set -4 2475 1 0 5 0", 0, 0, 1}, {"set 15 2474 1 0 5 0", 0, 0, 1},
        {"set 15 2475 1 0 2 0", 0, 0, 1}, {"set 15 2475 1 0 5 0", GAIN_SILENT, 4, 1}, {"set 15 2475 1 0 5 0", GAIN_SILENT, 2u << 16 | 4, 1},
        {"set 15 2475 1 0 5 0", GAIN_WAIT, 1, 1}, {"set 15 2475 1 0 5 0", GAIN_FOUR, 9, 1},
        {"set 15 0 1 0 5 0", GAIN_TUNED, 0, 1},
        {"set 15 2475 1 0 5 0", GAIN_SILENT, (1u << 16) | 3, 1},
        {"set -9999999999999999999999999 2475 1 0 5 0", 0, 0, 1},
        {"set 41 2475 1 0 5 0", GAIN_FOUR, 0, 1}};
    int fd = open(GAIN_MEMORY, O_RDWR | O_CREAT | O_TRUNC, 0600);
    uint32_t *page;
    pthread_t t;

    if (fd < 0 || ftruncate(fd, (off_t)1 << 32) != 0) {
        CHECK(0, "no memory file");
        return;
    }
    g_mem = mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, XC_FEED_PHYS);
    page = (uint32_t *)(uintptr_t)gain_radio_map();
    CHECK(page && g_mem != MAP_FAILED, "mapping");
    if (!page || g_mem == MAP_FAILED)
        return;
    g_words = page;
    g_commands = open(GAIN_COMMANDS, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(g_commands >= 0, "no command file");
    pthread_create(&t, NULL, dsp, NULL);
    *word(XC_FEED_PHYS + XC_FEED_COUNT_OFF) = 1000;
    *word(XC_FEED_PHYS + XC_FEED_HOLD_OFF) = 1;

    for (uint32_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        stock(page);
        if (wrong[i].offset)
            page[wrong[i].offset / 4] = wrong[i].value;
        memcpy(g_was, page, sizeof(g_was));
        int code = tool(wrong[i].args);
        CHECK(code == wrong[i].code && memcmp(g_was, page, sizeof(g_was)) == 0, "case %u '%s': code %d", i, wrong[i].args, code);
        if (strncmp(wrong[i].args, "set ", 4) == 0) { /* the command is refused for the same reasons */
            char args[80];
            snprintf(args, sizeof(args), "send %s", wrong[i].args + 4);
            code = tool(args);
            CHECK(code == wrong[i].code && memcmp(g_was, page, sizeof(g_was)) == 0 && taken() == 0, "case %u '%s': code %d", i, args, code);
        }
    }
    stock(page);
    memcpy(g_was, page, sizeof(g_was));
    four(page, 45);
    CHECK(tool("set 39 2475 1 0 5 0") == 1 && (int16_t)page[GAIN_FOUR / 4] == 45, "cannot restore original gain");
    stock(page);
    CHECK(tool("look") == 0 && memcmp(g_was, page, sizeof(g_was)) == 0, "look wrote something");
    *word(XC_FEED_PHYS + XC_FEED_HOLD_OFF) = 0;
    CHECK(tool("set 15 2475 1 0 5 0") == 1 && tool("send 15 2475 1 0 5 0") == 1 && taken() == 0, "wrote with the search on");
    *word(XC_FEED_PHYS + XC_FEED_HOLD_OFF) = 1;
    g_dsp = 0;
    CHECK(tool("set 15 2475 1 0 5 0") == 1 && tool("send 15 2475 1 0 5 0") == 1 && taken() == 0, "wrote without a running DSP");
    g_dsp = 1;
    CHECK(memcmp(g_was, page, sizeof(g_was)) == 0, "a refusal wrote something");
    CHECK(tool("set 9 2475 1 0 5 0") == 0 && memcmp(g_was, page, sizeof(g_was)) == 0, "the same gain");
    CHECK(tool("set -3 2475 1 0 5 0") == 0 && page[GAIN_FOUR / 4] == 0xFFFDFFFDu && page[GAIN_FOUR / 4 + 1] == 0xFFFDFFFDu && only_gains(page),
          "12 less");
    CHECK(tool("set 9 2475 1 0 5 0") == 0 && memcmp(g_was, page, sizeof(g_was)) == 0, "not undone");
    test_send(page);
    g_stop = 1;
    pthread_join(t, NULL);
    gain_radio_unmap(page);
    close(fd);
    close(g_commands);
    unlink(GAIN_MEMORY);
}

int main(void)
{
    g_rec = calloc(XC_FEED_RECORDS, sizeof(*g_rec));
    if (!g_rec)
        return 1;
    test_live();
    test_tool();
    printf("gain_live: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
