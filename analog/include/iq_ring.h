/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Follows the radio's IQ ring buffer without knowing its write pointer.
 *
 * What was measured (probe/wptr.sh, 2026-12-02) [C]: while the radio is in a 20 MHz hop, every 4 KB window of
 * the buffer (0xFAD76780, 301184 bytes) has new contents at every read (reads 10-20 ms apart), i.e. the whole
 * buffer is overwritten continuously: at 30.72 Msps x 4 bytes = 123 MB/s it wraps every 2.4 ms. It stands
 * still while the radio is in its narrow 1.4 MHz mode. No write-pointer register is known [?].
 *
 * Method [S]: keep a copy ("shadow") of what we consumed. Samples the writer has not yet reached this lap
 * still equal the shadow (a run of 8 identical complex samples cannot happen by chance in noise-like IQ),
 * samples already rewritten differ. So the fresh data after our cursor is the run of positions that differ
 * from the shadow. Everything is plain integer C: no OS, no timers.
 *
 * Limits: if the consumer is slower than the writer by more than one ring length, samples are lost (counted in
 * `laps`); the decoder re-locks. If the ring stops (narrow mode), nothing is returned, and the caller sees no blocks.
 */
#ifndef IQ_RING_H
#define IQ_RING_H

#include <stdint.h>
#include <string.h>

#define IQ_RING_RUN 8 /* complex samples that must all equal the shadow to call a position "not written yet" */

typedef struct {
    const volatile int16_t *ring; /* interleaved I,Q */
    int16_t *shadow;              /* same size as the ring, in ordinary memory */
    uint32_t n;                   /* complex samples in the ring */
    uint32_t pos;                 /* next complex sample to read */
    int synced;
    uint32_t laps;                /* times the writer got a whole ring ahead of us */
    uint32_t resyncs;
} iq_ring_t;

static inline void iq_ring_init(iq_ring_t *r, const volatile int16_t *ring, int16_t *shadow, uint32_t bytes)
{
    uint32_t i;
    r->ring = ring;
    r->shadow = shadow;
    r->n = bytes / 4u;
    r->pos = 0;
    r->synced = 0;
    r->laps = r->resyncs = 0;
    for (i = 0; i < 2u * r->n; i++)
        shadow[i] = ring[i];
}

/* 1 if the IQ_RING_RUN complex samples starting at i (wrapping) all equal the shadow. */
static inline int iq_ring_stale(const iq_ring_t *r, uint32_t i)
{
    uint32_t k;
    for (k = 0; k < IQ_RING_RUN; k++) {
        uint32_t j = (i + k) % r->n;
        if (r->ring[2 * j] != r->shadow[2 * j] || r->ring[2 * j + 1] != r->shadow[2 * j + 1])
            return 0;
    }
    return 1;
}

/* Find where the writer started (start of the region that changed since the shadow copy). Returns 1 if found. */
static inline int iq_ring_sync(iq_ring_t *r)
{
    uint32_t i;
    int changed_any = 0;
    for (i = 0; i < r->n; i += IQ_RING_RUN) {
        int st = iq_ring_stale(r, i);
        if (!st)
            changed_any = 1;
        /* unchanged run followed by a changed run: the writer's start position */
        if (st && !iq_ring_stale(r, (i + IQ_RING_RUN) % r->n) && changed_any) {
            r->pos = (i + IQ_RING_RUN) % r->n;
            r->synced = 1;
            return 1;
        }
    }
    return 0;
}

/*
 * Copies up to max_cs fresh complex samples (never across the end of the ring) into out and returns how many
 * (0 if none, e.g. the writer is not there yet or the radio is in narrow mode). Call repeatedly.
 */
static inline uint32_t iq_ring_next(iq_ring_t *r, int16_t *out, uint32_t max_cs)
{
    uint32_t cnt = 0, limit, k;
    if (!r->synced) {
        /* The shadow is a snapshot from before; refresh it first if nothing has changed so far. */
        if (!iq_ring_sync(r))
            return 0;
    }
    limit = r->n - r->pos;
    if (limit > max_cs)
        limit = max_cs;
    while (cnt + IQ_RING_RUN <= limit && !iq_ring_stale(r, r->pos + cnt))
        cnt += IQ_RING_RUN;
    /*
     * The last run we found fresh may be only partly written (the frontier of the writer): leave it for the next
     * call. Without this margin a sample can be returned with its I new and its Q still from the previous lap.
     */
    if (cnt + IQ_RING_RUN <= limit) /* the loop stopped at a stale run, not at the end of the block */
        cnt = cnt > IQ_RING_RUN ? cnt - IQ_RING_RUN : 0;
    if (cnt == 0)
        return 0;
    if (cnt >= r->n - IQ_RING_RUN) /* everything changed: we were lapped */
        r->laps++;
    for (k = 0; k < 2u * cnt; k++) {
        int16_t v = r->ring[2u * r->pos + k];
        out[k] = v;
        r->shadow[2u * r->pos + k] = v;
    }
    r->pos = (r->pos + cnt) % r->n;
    return cnt;
}

#endif
