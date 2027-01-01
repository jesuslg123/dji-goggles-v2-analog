/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_pick.h: which of the radio's two receive rings should the XC4500 live loop demodulate?
 *
 * The rings hold the same signal, received twice. When one fades, the other may not. Every eighth record has
 * two samples of the ring in use and one of the other, so the levels of both are known all the time. The stronger one wins, but only when it is
 * clearly stronger: a change costs one or two wrong video samples, and between equal rings there is nothing to win.
 *
 * It compares levels after the radio's gain. If the gains of the two differ, so does the comparison: not measured yet.
 */
#ifndef XC_PICK_H
#define XC_PICK_H

#include "xc_feed.h"

#define XC_PICK_STEP 8u     /* only these records have both: LOOK_EVERY of probe/xc_live_stub.py */
/* Few and often: in a fast fade a late change costs far more than one too many. See test_xc_pick.c. */
#define XC_PICK_RECORDS 4u  /* in a look */
#define XC_PICK_EVERY 32u   /* records between looks: 0.27 ms */
#define XC_PICK_NUM 3u      /* the other ring must have 3/2 of the power: 1.8 dB */
#define XC_PICK_DEN 2u

typedef struct {
    uint32_t pick;     /* what the DSP is told: 1 or 2 */
    uint32_t looked;   /* record count at the last look */
    uint32_t power[2]; /* mean squares of I and Q, at the last look: first ring, second ring */
    uint32_t changes;
} xc_pick_t;

/* iq, other and pick in one read: the memory is not cached, and each access waits by itself. */
static inline void xc_pick_load(int16_t *to, const volatile xc_feed_record_t *from)
{
    const volatile void *p = from->iq;
#if defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    __asm__ volatile("vldmia %0, {d0-d1}\n\tvst1.16 {d0-d1}, [%1]" : : "r"(p), "r"(to) : "d0", "d1", "memory");
#else
    uint32_t w[4], i;
    for (i = 0; i < 4; i++)
        w[i] = ((const volatile uint32_t *)p)[i];
    memcpy(to, w, sizeof(w));
#endif
}

/* Call often. started: records the DSP has started. Returns the word for XC_FEED_PICK_OFF. */
static inline uint32_t xc_pick_step(xc_pick_t *p, const volatile xc_feed_record_t *records, uint32_t started)
{
    uint64_t sum[2] = {0, 0};
    uint32_t n[2] = {0, 0}, k, other;

    if (started < p->looked || !p->pick) /* the first call, or the loop was started again */
        *p = (xc_pick_t){.pick = 1};
    if (started < XC_PICK_EVERY + 2u || started - p->looked < XC_PICK_EVERY)
        return p->pick;
    p->looked = started;
    for (k = 0; k < XC_PICK_RECORDS; k++) {
        /* The last record may still be on its way. */
        int16_t v[8]; /* iq, other, pick */
        const volatile xc_feed_record_t *r = &records[((started - 2u) / XC_PICK_STEP - k) * XC_PICK_STEP % XC_FEED_RECORDS];
        uint32_t of, i;
        xc_pick_load(v, r);
        memcpy(&of, v + 6, sizeof(of));
        if (of != 1u && of != 2u) /* from before the DSP saw our word */
            continue;
        for (i = 0; i < 4; i++) {
            sum[of - 1u] += (uint32_t)((int32_t)v[i] * v[i]);
        }
        n[of - 1u] += 4;
        for (i = 0; i < 2; i++) {
            sum[2u - of] += (uint32_t)((int32_t)v[4 + i] * v[4 + i]);
        }
        n[2u - of] += 2;
    }
    if (n[0] == 0)
        return p->pick;
    for (k = 0; k < 2; k++) {
        uint32_t now = (uint32_t)(sum[k] / n[k]);
        p->power[k] = now;
    }
    other = 2u - p->pick; /* index of the ring not in use */
    if ((uint64_t)p->power[other] * XC_PICK_DEN > (uint64_t)p->power[1u - other] * XC_PICK_NUM) {
        p->pick = other + 1u;
        p->changes++;
    }
    return p->pick;
}

#endif /* XC_PICK_H */
