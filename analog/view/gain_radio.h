/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * gain_radio.h: the few words of the X1643's data memory that hold the radio's gain. Reads them, and sets the gain only if
 * everything around them is as expected: by writing the four gains, all the same, or with DJI's command 0x605, which sets the
 * first two. How they were found: docs/gain-control.md.
 *
 * Receive only: the silence mark must be 1 and is never written. Nothing here was tried on the goggles.
 */
#ifndef GAIN_RADIO_H
#define GAIN_RADIO_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef GAIN_MEMORY
#define GAIN_MEMORY "/dev/mem"
#endif
#ifndef GAIN_COMMANDS
#define GAIN_COMMANDS "/dev/dmi_msg_amt_cmd"
#endif
#define GAIN_WORDS_PHYS 0xF800A000u /* one page of the X1643's data memory */
#define GAIN_WAIT 0xAD0u    /* offsets in it */
#define GAIN_STATE 0xB48u   /* four u16 */
#define GAIN_TUNED 0xD28u   /* high half: nf = MHz - 3186 */
#define GAIN_SILENT 0xD2Cu  /* low half: bandwidth; high half: 1 while silent */
#define GAIN_FOUR 0xD38u    /* four s16 */
#define GAIN_NF_BASE 3186
#define GAIN_BANDWIDTH 4 /* 20 MHz, what our tuning should leave: to be seen in phase 4 */
#define GAIN_SET_LEAST (-40)
#define GAIN_SET_MOST 40

typedef struct {
    uint16_t nf, bandwidth, silent, state[4];
    uint32_t wait;
    int16_t gain[4];
} gain_table_t;

typedef struct {
    volatile uint32_t *page;
    uint16_t nf, state[4]; /* what the table must say */
    int two;               /* the first two gains may differ from the other two, as after 0x605 */
    const char *why;       /* the last refusal */
} gain_radio_t;

enum { GAIN_WRONG = -1, GAIN_BUSY = 0, GAIN_OK = 1 };

/* NULL if the memory cannot be mapped. */
static inline volatile uint32_t *gain_radio_map(void)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE), base = GAIN_WORDS_PHYS & ~(page - 1u);
    int fd = open(GAIN_MEMORY, O_RDWR | O_SYNC);
    uint8_t *p;
    if (fd < 0)
        return NULL;
#ifdef __APPLE__
    p = (uint8_t *)mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)base);
#else
    p = (uint8_t *)mmap64(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off64_t)base);
#endif
    close(fd);
    return p == (uint8_t *)MAP_FAILED ? NULL : (volatile uint32_t *)(void *)(p + (GAIN_WORDS_PHYS - base));
}

static inline void gain_radio_unmap(volatile uint32_t *page)
{
    uint32_t size = (uint32_t)sysconf(_SC_PAGESIZE);
    munmap((void *)((uintptr_t)page & ~((uintptr_t)size - 1u)), size);
}

/* Whole aligned words only. */
static inline gain_table_t gain_radio_read(const volatile uint32_t *page)
{
    gain_table_t t;
    uint32_t a = page[GAIN_TUNED / 4], b = page[GAIN_SILENT / 4], s0 = page[GAIN_STATE / 4], s1 = page[GAIN_STATE / 4 + 1],
             g0 = page[GAIN_FOUR / 4], g1 = page[GAIN_FOUR / 4 + 1];
    t.wait = page[GAIN_WAIT / 4];
    t.nf = (uint16_t)(a >> 16);
    t.bandwidth = (uint16_t)b;
    t.silent = (uint16_t)(b >> 16);
    t.state[0] = (uint16_t)s0;
    t.state[1] = (uint16_t)(s0 >> 16);
    t.state[2] = (uint16_t)s1;
    t.state[3] = (uint16_t)(s1 >> 16);
    t.gain[0] = (int16_t)(uint16_t)g0;
    t.gain[1] = (int16_t)(uint16_t)(g0 >> 16);
    t.gain[2] = (int16_t)(uint16_t)g1;
    t.gain[3] = (int16_t)(uint16_t)(g1 >> 16);
    return t;
}

/* May the gain be written now? GAIN_BUSY: not at this moment. */
static inline int gain_radio_check(gain_radio_t *r, gain_table_t *t)
{
    int i;
    *t = gain_radio_read(r->page);
    r->why = NULL;
    if (t->silent != 1)
        r->why = "the silence mark is not 1";
    else if (!r->nf || t->nf != r->nf)
        r->why = "another frequency";
    else if (t->bandwidth != GAIN_BANDWIDTH)
        r->why = "another bandwidth";
    for (i = 0; i < 4 && !r->why; i++)
        if (t->state[i] != r->state[i])
            r->why = "another state of the link";
    for (i = 0; i < 4 && !r->why; i++)
        if (t->gain[i] != t->gain[r->two ? i & 2 : 0] || t->gain[i] < -45 || t->gain[i] > 60) /* DJI's own limits */
            r->why = r->two ? "these are not two pairs of gains" : "these are not four equal gains";
    if (r->why)
        return GAIN_WRONG;
    if (t->wait) {
        r->why = "the radio is changing the gain";
        return GAIN_BUSY;
    }
    return GAIN_OK;
}

/* May it be set to this gain now? was: the gain that must be there now, or NULL for any. */
static inline int gain_radio_may(gain_radio_t *r, int gain, const int *was)
{
    gain_table_t t;
    int ok;

    if (gain < GAIN_SET_LEAST || gain > GAIN_SET_MOST) {
        r->why = "outside the limits";
        return GAIN_WRONG;
    }
    ok = gain_radio_check(r, &t);
    if (ok != GAIN_OK)
        return ok;
    if (was && t.gain[0] != *was) {
        r->why = "somebody else changed the gain";
        return GAIN_WRONG;
    }
    return GAIN_OK;
}

/* Write this gain for all four antennas. */
static inline int gain_radio_set(gain_radio_t *r, int gain, const int *was)
{
    uint32_t both = ((uint32_t)gain & 0xFFFFu) * 0x10001u;
    int ok = gain_radio_may(r, gain, was);

    if (ok != GAIN_OK)
        return ok;
    r->page[GAIN_FOUR / 4] = both;
    r->page[GAIN_FOUR / 4 + 1] = both;
    __sync_synchronize();
    if (r->page[GAIN_FOUR / 4] != both || r->page[GAIN_FOUR / 4 + 1] != both) {
        r->why = "the words cannot be written";
        return GAIN_WRONG;
    }
    return GAIN_OK;
}

/*
 * Ask for this gain with 0x605, the only command that is ever sent. It carries the frequency and the bandwidth too: those that
 * gain_radio_check() has just seen, so nothing but the gain changes. GAIN_OK: the command is sent, not yet obeyed.
 */
static inline int gain_radio_send(gain_radio_t *r, int gain, const int *was)
{
    uint16_t six[6] = {0, r->nf, GAIN_BANDWIDTH, 0x7FFF, 1, (uint16_t)gain};
    uint8_t frame[20] = {0x54, 0x4D, 0x05, 0x06, 12, 0, 0, 0}; /* magic, command, length: little endian */
    int ok, fd, i;
    ssize_t n;

    for (i = 0; i < 6; i++) {
        frame[8 + 2 * i] = (uint8_t)six[i];
        frame[9 + 2 * i] = (uint8_t)(six[i] >> 8);
    }
    fd = open(GAIN_COMMANDS, O_WRONLY | O_CLOEXEC); /* before the check: it may take a moment */
    if (fd < 0) {
        r->why = errno == EBUSY ? "DJI's program keeps the command channel for itself" : "the command channel does not open";
        return GAIN_WRONG;
    }
    ok = gain_radio_may(r, gain, was);
    if (ok == GAIN_OK) {
        n = write(fd, frame, sizeof(frame));
        if (n != (ssize_t)sizeof(frame)) {
            r->why = "the command was not taken whole";
            ok = GAIN_WRONG;
        }
    }
    close(fd);
    return ok;
}

#endif /* GAIN_RADIO_H */
