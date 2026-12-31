/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_dsp: start the live loops of both XC4500 for the viewer, and undo everything when it leaves.
 *
 * usage: analog_dsp IMAGE FD      (started by view/dsp_helper.h; IMAGE from probe/xc_image.py)
 *
 * A process of its own, so that a fault here does not take DJI's process with it. FD is a socket to the viewer:
 *   -> 'R'  all is loaded, and core #1's loop starts at the next tuning     -> 'N'  not possible, nothing changed
 *   <- 'G'  the viewer reads now: start core #0's loop                      -> 'S'  it runs   -> 'F'  it does not
 *   <- end of file: undo and leave. That also comes when the viewer dies.
 *
 * All in RAM. It touches the same addresses as probe/xc_live_run.sh, and refuses if the DSPs are not in their
 * stock state or if somebody else uses the memory. Receive only: it never touches the radio.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "xc_draw.h"
#include "xc_feed.h"

#ifdef __APPLE__ /* for the test on a PC */
#define mmap64 mmap
#define off64_t off_t
#endif
#ifndef MEMORY
#define MEMORY "/dev/mem"
#endif
#define ENTRY_1 0x11AB1480u     /* where the stock code of each core takes the handler from */
#define STOCK_1 0x39D4u
#define ENTRY_2 0x11FB1990u
#define STOCK_2 0x62A8u
#define SEARCH 0xF88142A0u      /* state of DJI's link search: xc_live_stub.py */
/* Mailbox of core #0: probe/xc_idle_stub.py */
#define TICKS 0x0BBDF144u
#define ARM (TICKS + 4u)
#define LOOPS (TICKS + 8u)
#define STOP (TICKS + 12u)
#define DONE (TICKS + 16u)
#define WORDS 9u                /* from TICKS on */
#define DRAW(word) (XC_DRAW_WORDS_PHYS + 4u * (word))
enum { CODE = 1, ZEROED, KEPT };
enum { MOST_PIECES = 16, MOST_BYTES = 1 << 20, GO_MS = 6000, END_MS = 5000 };

typedef struct { uint32_t kind, address, size, given, entry; } piece_t;
static uint32_t image[MOST_BYTES / 4];
static const piece_t *piece;
static uint32_t pieces;
static uint32_t kept[16384];    /* what was in core #1's memory */
static int changed;             /* something to undo */

static void say(const char *f, ...)
{
    va_list a;
    printf("analog_dsp: ");
    va_start(a, f);
    vprintf(f, a);
    va_end(a);
    printf("\n");
    fflush(stdout);
}

static uint32_t clock_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);
}

/* Pages are mapped when first used, and stay. */
static volatile uint32_t *at(uint32_t phys)
{
    static struct { uint32_t base; uint8_t *p; } map[256];
    static int used, fd = -1;
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE), base = phys & ~(page - 1u);
    int i;
    for (i = 0; i < used; i++)
        if (map[i].base == base)
            return (volatile uint32_t *)(void *)(map[i].p + (phys - base));
    if (fd < 0)
        fd = open(MEMORY, O_RDWR | O_SYNC);
    void *p = fd < 0 || used == 256 ? MAP_FAILED : mmap64(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off64_t)base);
    if (p == MAP_FAILED) {
        static uint32_t none[16384]; /* reads as zero: every check refuses */
        say("cannot map %08X", phys);
        return &none[(phys - base) / 4u];
    }
    map[used].base = base;
    map[used].p = p;
    return (volatile uint32_t *)(void *)(map[used++].p + (phys - base));
}
static uint32_t rd(uint32_t phys) { return *at(phys); }
static void wr(uint32_t phys, uint32_t v)
{
    *at(phys) = v;
    __sync_synchronize();
}

static int load_image(const char *path)
{
    uint32_t bytes = 0, sum = 0, i, n;
    FILE *f = fopen(path, "rb");
    if (f) {
        bytes = (uint32_t)fread(image, 1, sizeof(image), f);
        fclose(f);
    }
    n = bytes / 4u;
    if (bytes % 4u || n < 3u || memcmp(image, "XCI1", 4) != 0 || image[1] == 0 || image[1] > MOST_PIECES)
        return 0;
    for (i = 0; i + 1u < n; i++)
        sum += image[i];
    pieces = image[1];
    piece = (const piece_t *)(const void *)(image + 2);
    for (i = 0, bytes = 8u + pieces * sizeof(piece_t) + 4u; i < pieces; i++) {
        if (piece[i].given > piece[i].size || piece[i].size > sizeof(kept) || (piece[i].size | piece[i].given | piece[i].address) % 4u)
            return 0;
        bytes += piece[i].given;
    }
    return sum == image[n - 1u] && bytes == n * 4u;
}
static const uint32_t *data(uint32_t k)
{
    const uint32_t *p = (const uint32_t *)(const void *)(piece + pieces);
    while (k--)
        p += piece[k].given / 4u;
    return p;
}

/* Is core #0 (#1) in its stock idle loop? An interrupt may just be running, so look for a while. */
static int idle(int core)
{
    for (int k = 0; k < 50; k++) {
        uint32_t w;
        if (core == 0 && (rd(0xF887BCACu) == 0x2582u || rd(0xF887BCACu) == 0x2584u))
            return 1;
        w = core == 1 ? rd(0xF907C3CCu) : 0;
        if (w == 0x240Cu || w == 0x240Eu)
            return 1;
        usleep(2000);
    }
    return 0;
}

/* May our code go there? Memory of an old run or blank memory after a cold start: nobody else's. */
static int fresh(uint32_t k)
{
    const uint8_t *want = (const uint8_t *)data(k);
    uint32_t i, other = 0, blank = 0;
    for (i = 0; i < piece[k].size; i += 4) {
        uint32_t w = rd(piece[k].address + i), b;
        for (b = 0; b < 4; b++, w >>= 8) {
            other += (w & 255u) != want[i + b];
            blank += __builtin_popcount(w & 255u) >= 7;
        }
    }
    return other * 200u <= piece[k].size || blank * 100u >= piece[k].size * 99u;
}

static int put(uint32_t k)
{
    const uint32_t *from = data(k);
    uint32_t i, bad = 0;
    for (i = 0; i < piece[k].size; i += 4) {
        uint32_t v = i < piece[k].given ? from[i / 4u] : 0;
        /* Code that is there already is not written again: a DSP may still have it in its cache. */
        if (piece[k].kind != CODE || rd(piece[k].address + i) != v)
            *at(piece[k].address + i) = v;
    }
    __sync_synchronize();
    for (i = 0; i < piece[k].size; i += 4)
        bad += rd(piece[k].address + i) != (i < piece[k].given ? from[i / 4u] : 0);
    return bad == 0;
}

/* Returns NULL, or why not. Up to the mark, nothing is written. */
static const char *prepare(void)
{
    uint32_t i, k, start = clock_ms(), alive;
    if (rd(ENTRY_1) != STOCK_1 || rd(ENTRY_2) != STOCK_2)
        return "a handler is not DJI's";
    if (rd(0xF880030Cu) != 0x7B6E0u)
        return "core #0's idle task is not as expected";
    if (rd(0xF900A968u) != 0x2F0u || rd(0xF900030Cu) != 0x7BE00u)
        return "core #1 is not in its idle task";
    if (!idle(0) || !idle(1))
        return "a core is not idle";
    alive = rd(0xF900CE2Cu);
    while (rd(0xF900CE2Cu) == alive)
        if (clock_ms() - start > 1500u)
            return "core #1 is stopped";
        else
            usleep(5000);
    for (k = 0; k < pieces; k++) {
        if (piece[k].kind == CODE && !fresh(k))
            return "the memory for the code is in use";
        if (piece[k].kind == ZEROED)
            for (i = 0; i < piece[k].size; i += 4)
                if (rd(piece[k].address + i))
                    return "the data memory of core #0 is in use";
        if (piece[k].kind == KEPT) {
            for (i = 0; i < piece[k].size; i += 4)
                kept[i / 4u] = rd(piece[k].address + i);
            usleep(20000);
            for (i = 0; i < piece[k].size; i += 4)
                if (kept[i / 4u] != rd(piece[k].address + i))
                    return "the data memory of core #1 is in use";
        }
    }
    /* ---- from here on there is something to undo ---- */
    changed = 1;
    for (i = 0; i < WORDS; i++) {
        wr(TICKS + 4u * i, 0);
        wr(DRAW(i), 0);
    }
    for (k = 0; k < pieces; k++)
        if (!put(k))
            return "the memory does not keep what is written";
    wr(DRAW(XC_DRAW_ARM), 1);
    for (k = 0; k < pieces; k++)
        if (piece[k].entry == ENTRY_2)
            wr(ENTRY_2, piece[k].address);
    return NULL;
}

static int go(void)
{
    uint32_t k, start = clock_ms();
    wr(ENTRY_2, STOCK_2);
    if (rd(ENTRY_2) != STOCK_2)
        return 0;
    wr(ARM, 1);
    for (k = 0; k < pieces; k++)
        if (piece[k].entry == ENTRY_1)
            wr(ENTRY_1, piece[k].address);
    while (rd(LOOPS) == 0u && clock_ms() - start < 1500u)
        usleep(1000);
    wr(ENTRY_1, STOCK_1);
    say("core #0 %s, core #1 %s", rd(LOOPS) ? "runs" : "DID NOT START", rd(DRAW(XC_DRAW_ARM)) == 2u ? "runs" : "DID NOT START");
    return rd(LOOPS) != 0u && rd(ENTRY_1) == STOCK_1;
}

static void undo(void)
{
    uint32_t start = clock_ms(), i, k;
    int first, second;
    if (!changed)
        return;
    wr(ENTRY_1, STOCK_1);
    wr(ENTRY_2, STOCK_2);
    wr(STOP, 1);
    wr(DRAW(XC_DRAW_STOP), 1);
    do {
        first = rd(LOOPS) == 0u || rd(DONE) == 1u;
        second = rd(DRAW(XC_DRAW_ARM)) != 2u || rd(DRAW(XC_DRAW_ENDED)) == 1u;
        if (first && second)
            break;
        usleep(5000);
    } while (clock_ms() - start < END_MS);
    wr(ARM, 0);
    wr(DRAW(XC_DRAW_ARM), 0);
    first = first && idle(0);
    /* ENDED is the last thing core #1's loop writes, and it needs no data after it. Its return address says nothing yet:
     * it stays as the hook wrote it until the next event, when the viewer restores the radio. */
    usleep(2000);
    /* The loop starts DJI's search again itself. This is for when it did not. */
    if (rd(SEARCH) >> 16 == 2u) {
        say("search started again by Linux");
        wr(SEARCH, 0x40000u);
    }
    for (k = 0; k < pieces; k++) {
        if ((piece[k].kind == ZEROED && first) || (piece[k].kind == KEPT && second))
            for (i = 0; i < piece[k].size; i += 4)
                *at(piece[k].address + i) = piece[k].kind == KEPT ? kept[i / 4u] : 0;
    }
    __sync_synchronize();
    say("end: records %u, lines %u of %u, bad %u; core #0 %s, core #1 %s, entries %X %X", rd(LOOPS), rd(DRAW(XC_DRAW_DONE)),
        rd(DRAW(XC_DRAW_WRITTEN)), rd(DRAW(XC_DRAW_BAD)), first ? "put back" : "NOT FINISHED", second ? "put back" : "NOT FINISHED",
        rd(ENTRY_1), rd(ENTRY_2));
}

int main(int argc, char **argv)
{
    int fd = argc == 3 ? atoi(argv[2]) : -1, wait = GO_MS;
    const char *why;
    char c;
    signal(SIGHUP, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN); /* the viewer's end of the socket decides */
    signal(SIGPIPE, SIG_IGN);
    if (fd < 0 || !load_image(argv[1])) {
        say("no good image");
        if (fd >= 0 && write(fd, "N", 1) != 1)
            return 3;
        return 2;
    }
    why = prepare();
    if (why) {
        say("not started: %s", why);
        undo();
        return write(fd, "N", 1) == 1 ? 1 : 3;
    }
    if (write(fd, "R", 1) == 1)
        for (;;) {
            struct pollfd p = {.fd = fd, .events = POLLIN};
            int n = poll(&p, 1, wait);
            if (n < 0)
                continue;
            if (n == 0) {
                say("the viewer does not read");
                break;
            }
            if (read(fd, &c, 1) != 1)
                break;
            if (c == 'G' && wait >= 0) {
                wait = -1;
                if (write(fd, go() ? "S" : "F", 1) != 1)
                    break;
            }
        }
    undo();
    return 0;
}
