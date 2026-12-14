/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Frame mailbox: how the receiver running on the radio (DSP) hands decoded luma frames to Linux.
 *
 * One block of memory both sides can reach (modem DDR, see hal/target_config.h). The writer (DSP, or a
 * test program on the host / the goggles) publishes frames; the reader (view/analog_view.c) copies the
 * newest one into the display buffer. Plain C, no dependencies beyond <stdint.h> and <string.h>, so the
 * same header is used on the CEVA DSP, on the ARM and on the Mac.
 *
 * Design (all [S], chosen here, nothing of it comes from the stock firmware):
 *   - header + 2 frame slots; the writer always fills the slot that is NOT the latest one, then
 *     makes it the latest and bumps `seq`. A reader copying the latest slot is only disturbed if the writer
 *     STARTS two more frames during the copy (`begun`, checked after the copy);
 *   - 8-bit luma, 720 x 576 (the decoder's output size), stride = width;
 *   - a few counters from the decoder and a small text log, so the Linux side can see what the radio does.
 */
#ifndef FRAME_MAILBOX_H
#define FRAME_MAILBOX_H

#include <stdint.h>
#include <string.h>

#define FM_MAGIC 0x464E4E41u /* bytes 'A','N','N','F' */
#define FM_VERSION 1u
#define FM_WIDTH 720
#define FM_HEIGHT 576
#define FM_HEADER_BYTES 0x1000u
#define FM_SLOT_BYTES 0x66000u /* 414720 rounded up to 4 KB */
#define FM_TOTAL_BYTES (FM_HEADER_BYTES + 2u * FM_SLOT_BYTES) /* 0xCD000 */
#define FM_LOG_BYTES 1024u

typedef struct {
    uint32_t magic;       /* FM_MAGIC, written last by fm_init() */
    uint32_t version;
    uint32_t width, height, stride;
    uint32_t slot_bytes;
    uint32_t seq;         /* number of frames published; written last by fm_publish() */
    uint32_t latest;      /* slot (0/1) of the newest complete frame */
    uint32_t heartbeat;   /* incremented by fm_beat(); shows the radio side is alive even with no picture */
    uint32_t lines_rendered, coasted_lines, relocks, lock_losses;
    uint32_t log_head;    /* next write offset into log[] */
    uint32_t begun;       /* number of frames whose write has started (>= seq); lets a reader detect being overtaken */
    uint32_t reserved[16];
    char log[FM_LOG_BYTES];
} fm_header_t;

#define FM_SLOT(base, i) ((uint8_t *)(base) + FM_HEADER_BYTES + (size_t)(i) * FM_SLOT_BYTES)

static inline void fm_barrier(void) { __sync_synchronize(); }

/* Writer side ----------------------------------------------------------------------------------- */

static inline void fm_init(void *base)
{
    volatile fm_header_t *h = (volatile fm_header_t *)base;
    memset(base, 0, FM_HEADER_BYTES);
    h->version = FM_VERSION;
    h->width = FM_WIDTH;
    h->height = FM_HEIGHT;
    h->stride = FM_WIDTH;
    h->slot_bytes = FM_SLOT_BYTES;
    fm_barrier();
    h->magic = FM_MAGIC;
}

static inline void fm_beat(void *base) { ((volatile fm_header_t *)base)->heartbeat++; }

static inline void fm_stats(void *base, uint32_t lines, uint32_t coasted, uint32_t relocks, uint32_t losses)
{
    volatile fm_header_t *h = (volatile fm_header_t *)base;
    h->lines_rendered = lines;
    h->coasted_lines = coasted;
    h->relocks = relocks;
    h->lock_losses = losses;
}

/* luma: width x height 8-bit; sizes other than 720x576 are not accepted. Returns 0 on success. */
static inline int fm_publish(void *base, const uint8_t *luma, int width, int height)
{
    volatile fm_header_t *h = (volatile fm_header_t *)base;
    uint32_t next;
    if (width != FM_WIDTH || height > FM_HEIGHT)
        return -1;
    next = h->latest ^ 1u;
    h->begun = h->begun + 1;
    fm_barrier();
    memcpy(FM_SLOT(base, next), luma, (size_t)width * (size_t)height);
    fm_barrier();
    h->latest = next;
    fm_barrier();
    h->seq = h->seq + 1;
    return 0;
}

static inline void fm_log(void *base, const char *msg)
{
    volatile fm_header_t *h = (volatile fm_header_t *)base;
    uint32_t i = h->log_head;
    while (*msg) {
        h->log[i] = *msg++;
        i = (i + 1) % FM_LOG_BYTES;
    }
    h->log[i] = '\n';
    h->log_head = (i + 1) % FM_LOG_BYTES;
}

/* Reader side ----------------------------------------------------------------------------------- */

/* 1 if the header looks like a mailbox written by fm_init(). */
static inline int fm_valid(const void *base)
{
    const volatile fm_header_t *h = (const volatile fm_header_t *)base;
    return h->magic == FM_MAGIC && h->version == FM_VERSION && h->width == FM_WIDTH &&
           h->height == FM_HEIGHT && h->slot_bytes == FM_SLOT_BYTES;
}

/*
 * Copies the newest frame into dst (FM_WIDTH * FM_HEIGHT bytes) if one newer than *last_seq exists.
 * Returns 1 and updates *last_seq when a consistent copy was made, 0 when there is nothing new.
 */
static inline int fm_read_latest(const void *base, uint8_t *dst, uint32_t *last_seq)
{
    const volatile fm_header_t *h = (const volatile fm_header_t *)base;
    int tries;
    for (tries = 0; tries < 4; tries++) {
        uint32_t s1 = h->seq, slot, b2;
        if (s1 == *last_seq)
            return 0;
        fm_barrier();
        slot = h->latest & 1u;
        memcpy(dst, FM_SLOT(base, slot), (size_t)FM_WIDTH * FM_HEIGHT);
        fm_barrier();
        b2 = h->begun;
        /*
         * The slot we copied held frame s1 (or a newer one). The writer fills the other slot first, so it only
         * touches ours again when it STARTS frame s1+2. If it has not started that one, the copy is intact.
         */
        if (b2 - s1 <= 1u) {
            *last_seq = s1;
            return 1;
        }
    }
    return 0;
}

#endif
