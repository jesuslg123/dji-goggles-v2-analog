/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_feed.h: turn the records of the XC4500 live loop (probe/xc_live_stub.py) into a
 * time-continuous video stream.
 *
 * The DSP sends one record per chunk: 64 samples at 7.68 Msps and a header. Chunks are missing
 * after a pause of the radio, and when the radio overtakes the DSP. The reader fills those
 * places with CVBS_GAP_SAMPLE, so that the decoder keeps its timing:
 *   - inside a part, the ring position gives the exact place, and the radio timer only the
 *     number of whole laps;
 *   - after a pause, the timer gives the length.
 */
#ifndef XC_FEED_H
#define XC_FEED_H

#include <stdint.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define XC_FEED_VIDEO 64u           /* samples per chunk */
#define XC_FEED_CHUNKS 360u         /* chunks in the radio's IQ ring */
#define XC_FEED_CHUNK_BYTES 1024u
#define XC_FEED_LOAD 80u            /* bytes of a record that the reader needs: video and header */
#define XC_FEED_RING_PHYS 0xFAD76780u
#define XC_FEED_RECORDS 32768u      /* 273 ms */
#define XC_FEED_PHYS 0x0B6E0000u
/* One mapping holds the records and the DSP's mailbox words. */
#define XC_FEED_MAP_BYTES 0x500000u
#define XC_FEED_COUNT_OFF (0x0BBDF14Cu - XC_FEED_PHYS) /* records started, written by the DSP */
#define XC_FEED_STOP_OFF (0x0BBDF150u - XC_FEED_PHYS)  /* Linux writes 1: the DSP loop ends */
#define XC_FEED_WATCH_OFF (0x0BBDF15Cu - XC_FEED_PHYS) /* Linux clears it, or the DSP stops */
#define XC_FEED_HOLD_OFF (0x0BBDF164u - XC_FEED_PHYS)  /* Linux writes 1: park the search (xc_park.h) */
#define XC_FEED_FS_HZ 7680000u
#define XC_FEED_GAP (-32768)
/*
 * The timer counts down at 3.25 MHz: 27 + 1/12 counts per chunk, measured on the goggles. Times
 * are kept in twelfths of a count, which is exact. A rounded value adds up over a long run without
 * pauses, until it looks like a lap that is missing.
 */
#define XC_FEED_TICK 12
#define XC_FEED_PERIOD 325
#define XC_FEED_MAX_GAP 24000u      /* chunks, 200 ms: longer silences are cut */
#define XC_FEED_MS 120u             /* records in a millisecond */
#define XC_FEED_LATE_STEP 5u        /* ms: delays are counted from 5, 10, 15 and 20 on */
#define XC_FEED_LATE_STEPS 4u
#define XC_FEED_NEAR XC_FEED_MS     /* after a jump: this far behind the DSP */
#define XC_FEED_SURE 16             /* chunks, see xc_feed_missing_after_jump() */

typedef struct {
    uint32_t ring;  /* address of the chunk in the radio's ring */
    uint32_t timer;
    uint32_t mark;  /* 1: first chunk after a pause */
    uint32_t count; /* number of this record */
} xc_feed_header_t;

typedef struct {
    int8_t video[XC_FEED_VIDEO];
    xc_feed_header_t header;
    int16_t iq[4];  /* two samples of the chunk, I and Q: the level */
    uint32_t unused[2];
} xc_feed_record_t;

typedef struct {
    int started;
    uint32_t place;     /* chunk in the radio's ring */
    uint32_t timer;
    int32_t late;    /* how far behind the radio the last chunk was read */
    uint32_t pauses, laps, missing;
} xc_feed_clock_t;

/* Return how many chunks are missing before this one. */
static inline uint32_t xc_feed_missing(xc_feed_clock_t *c, const xc_feed_header_t *h)
{
    uint32_t place = (h->ring - XC_FEED_RING_PHYS) / XC_FEED_CHUNK_BYTES;
    uint32_t elapsed = c->timer - h->timer, steps;
    int32_t late;

    if (!c->started || elapsed > 2000000u) { /* first, or over 0.6 s: a new start */
        c->started = 1;
        c->place = place;
        c->timer = h->timer;
        c->late = 0;
        return 0;
    }
    late = c->late + (int32_t)(elapsed * XC_FEED_TICK);
    if (h->mark) {
        steps = (uint32_t)(late + XC_FEED_PERIOD / 2) / XC_FEED_PERIOD;
        if (steps == 0)
            steps = 1;
        late = 0;
        c->pauses++;
    } else {
        steps = (place + XC_FEED_CHUNKS - c->place) % XC_FEED_CHUNKS;
        if (steps == 0)
            steps = XC_FEED_CHUNKS;
        late -= (int32_t)steps * XC_FEED_PERIOD;
        /* The DSP cannot be a whole lap behind: it would have read the newer lap. */
        while (late >= (int32_t)XC_FEED_CHUNKS * XC_FEED_PERIOD) {
            late -= (int32_t)XC_FEED_CHUNKS * XC_FEED_PERIOD;
            steps += XC_FEED_CHUNKS;
            c->laps++;
        }
        if (late < 0)
            late = 0;
    }
    c->late = late;
    c->place = place;
    c->timer = h->timer;
    c->missing += steps - 1;
    return steps - 1 < XC_FEED_MAX_GAP ? steps - 1 : XC_FEED_MAX_GAP;
}

/*
 * The same when the reader left records out. There may have been a pause among them, which its mark
 * does not tell now. Without one, the place in the ring is exact and little time is left over. Else the timer
 * says it, as after a pause: right within a few chunks, and the next syncs put it right.
 */
static inline uint32_t xc_feed_missing_after_jump(xc_feed_clock_t *c, const xc_feed_header_t *h)
{
    xc_feed_clock_t by_place = *c;
    xc_feed_header_t plain = *h, marked = *h;
    uint32_t steps;

    plain.mark = 0;
    marked.mark = 1;
    steps = xc_feed_missing(&by_place, &plain);
    if (by_place.late > XC_FEED_SURE * XC_FEED_PERIOD)
        return xc_feed_missing(c, &marked);
    *c = by_place;
    return steps;
}

/* One reader of the DSP's record ring. */
typedef struct {
    const volatile xc_feed_record_t *records;
    const volatile uint32_t *started; /* records the DSP has started to write */
    uint32_t next;
    uint32_t gap;                     /* gap chunks still to hand out */
    int gap_known;                    /* the gap before `next` was already counted */
    uint32_t overruns, skipped;
    /* The picture must be of now: with more than this many records waiting, go on with the newest. 0: never.
     * The time left out is handed out as a gap, so the decoder keeps its timing. Set it after the attach. */
    uint32_t most;
    int jumped;                       /* `next` comes after records left out, */
    uint32_t owed;                    /* and these chunks before them were not handed out */
    int hole;                         /* the last pull gave only time left out by a jump: nothing to draw */
    uint32_t jumps;
    uint32_t delay, worst;            /* records: this delay's highest so far, and the highest of all */
    uint32_t late[XC_FEED_LATE_STEPS]; /* delays that reached 5, 10, 15 and 20 ms */
    xc_feed_clock_t clock;
    uint32_t copy[XC_FEED_LOAD / 4u] __attribute__((aligned(16))); /* record `next`, once gap_known */
} xc_feed_reader_t;

/* Video and header in one instruction. The memory is not cached and each access waits by itself: this takes 437 ns on
 * the goggles, and four vectors and four words took 1565. */
static inline void xc_feed_load(uint32_t *to, const volatile xc_feed_record_t *from)
{
#if defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    const volatile void *p = from;
    __asm__ volatile("vldmia %0, {d0-d9}\n\tvstmia %1, {d0-d9}" : : "r"(p), "r"(to)
                     : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "memory");
#else
    for (uint32_t i = 0; i < XC_FEED_LOAD / 4u; i++)
        to[i] = ((const volatile uint32_t *)(const volatile void *)from)[i];
#endif
}

static inline void xc_feed_attach(xc_feed_reader_t *r, const volatile void *records,
                                  const volatile uint32_t *started)
{
    r->records = (const volatile xc_feed_record_t *)records;
    r->started = started;
    r->next = *started ? *started - 1 : 0;
    r->gap = 0;
    r->gap_known = 0;
    r->overruns = r->skipped = 0;
    r->most = r->owed = r->jumps = r->delay = r->worst = 0;
    r->jumped = r->hole = 0;
    memset(r->late, 0, sizeof(r->late));
    r->clock = (xc_feed_clock_t){0};
}

/* A delay lasts until the reader is less than 5 ms behind again. It counts once in each step that it reaches. */
static inline void xc_feed_note_delay(xc_feed_reader_t *r, uint32_t behind)
{
    const uint32_t step = XC_FEED_LATE_STEP * XC_FEED_MS;
    uint32_t i;

    if (behind < step) {
        r->delay = 0;
        return;
    }
    for (i = 0; i < XC_FEED_LATE_STEPS; i++)
        r->late[i] += behind >= (i + 1u) * step && r->delay < (i + 1u) * step;
    if (behind > r->delay)
        r->delay = behind;
    if (behind > r->worst)
        r->worst = behind;
}

/* Pull whole chunks, at most max_samples. Returns samples written, 0 if nothing is ready. */
static inline uint32_t xc_feed_pull(xc_feed_reader_t *r, int16_t *out, uint32_t max_samples)
{
    uint32_t done = 0, i;
    uint32_t ready = *r->started;

    /* The last record may still be on its way. */
    ready = ready ? ready - 1 : 0;
#if defined(__arm__)
    __sync_synchronize();
#endif
    if ((int32_t)(ready - r->next) < 0) { /* the DSP loop was started again */
        r->next = ready;
        r->gap = 0;
        r->gap_known = 0;
        r->clock.started = 0;
        r->owed = 0;
        r->jumped = r->hole = 0;
    }
    if (!r->gap)
        r->hole = 0;
    xc_feed_note_delay(r, ready - r->next);
    if (r->most && ready - r->next > r->most) {
        uint32_t jump = ready - XC_FEED_NEAR;
        if (r->gap_known) /* the clock stands at `next` already */
            r->owed += r->gap + 1u;
        r->jumps++;
        r->skipped += jump - r->next;
        r->next = jump;
        r->gap = 0;
        r->gap_known = 0;
        r->jumped = 1;
    }
    if (ready - r->next > XC_FEED_RECORDS - 256u) {
        uint32_t jump = ready - XC_FEED_RECORDS / 16u;
        r->overruns++;
        r->skipped += jump - r->next;
        r->next = jump;
        r->gap = 0;
        r->gap_known = 0;
    }
    while (done + XC_FEED_VIDEO <= max_samples) {
        if (r->gap) {
            for (i = 0; i < XC_FEED_VIDEO; i++)
                out[done + i] = XC_FEED_GAP;
            r->gap--;
        } else {
            if (r->hole && done)
                break; /* video goes in a pull of its own */
            r->hole = 0;
            if (r->next == ready)
                break;
            if (!r->gap_known) {
                xc_feed_load(r->copy, &r->records[r->next % XC_FEED_RECORDS]);
                xc_feed_header_t h;
                memcpy(&h, r->copy + XC_FEED_VIDEO / 4u, sizeof(h));
                r->gap = 0;
                if (h.count == r->next) {
                    r->gap = r->jumped ? xc_feed_missing_after_jump(&r->clock, &h) : xc_feed_missing(&r->clock, &h);
                    r->gap += r->owed;
                    if (r->gap > XC_FEED_MAX_GAP)
                        r->gap = XC_FEED_MAX_GAP;
                    r->owed = 0;
                    r->hole = r->jumped && r->gap && !done;
                    r->jumped = 0;
                }
                r->gap_known = 1;
                if (h.count != r->next) { /* overwritten, or not from this run */
                    r->skipped++;
                    r->next++;
                    r->gap_known = 0;
                }
                continue;
            }
            const int8_t *video = (const int8_t *)r->copy;
            /* -128 means a gap to the decoder, so it becomes -127. */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            for (i = 0; i < XC_FEED_VIDEO; i += 16) {
                int8x16_t v = vld1q_s8(video + i);
                int16x8_t least = vdupq_n_s16(XC_FEED_GAP + 256);
                vst1q_s16(out + done + i, vmaxq_s16(vshll_n_s8(vget_low_s8(v), 8), least));
                vst1q_s16(out + done + i + 8, vmaxq_s16(vshll_n_s8(vget_high_s8(v), 8), least));
            }
#else
            for (i = 0; i < XC_FEED_VIDEO; i++)
                out[done + i] = (int16_t)((video[i] == -128 ? -127 : video[i]) * 256);
#endif
            r->next++;
            r->gap_known = 0;
        }
        done += XC_FEED_VIDEO;
    }
    return done;
}

#endif /* XC_FEED_H */
