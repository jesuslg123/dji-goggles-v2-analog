/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_park.h: when may the XC4500 live loop keep DJI's link search parked?
 *
 * The search makes the radio pause, but it also moves the gain. Parked, the radio has no pauses
 * and stays at the level it had, even one too low for video. So park only at a good level, look
 * again all the time, and let the search run when the level is lost or no picture comes.
 *
 * Levels are rms of I and Q, from the samples in each record. Limits from the traces of
 * probe/xc_level.c: the kernel is silent under about 5. With the search on, over 60 to 90 % of the
 * looks are above 60, and 7 ms after one of them only 1 to 2 % are under 10.
 */
#ifndef XC_PARK_H
#define XC_PARK_H

#include "xc_feed.h"

#define XC_PARK_GOOD 60u
#define XC_PARK_LOW 10u
#define XC_PARK_RECORDS 8u     /* in a look, of the last 32 */
/* Times in records: 120 per ms. */
#define XC_PARK_EVERY 120u
#define XC_PARK_LOW_TIME 1200u     /* under LOW this long: let go */
#define XC_PARK_BLIND_TIME 120000u /* parked without a locked picture this long: let go */
#define XC_PARK_FREE_TIME 12000u   /* and then leave the search on: over two of its rounds */

typedef struct {
    int hold;            /* what the DSP is told */
    int resting;         /* 1: no parking before `since` + FREE_TIME */
    uint32_t looked;     /* record count at the last look */
    uint32_t since;      /* when the search was let go blind */
    uint32_t good_at;    /* last look at LOW or over */
    uint32_t seen_at;    /* last locked picture, or when it was parked */
    uint32_t power;      /* of the last look: mean square of I and Q */
    uint32_t holds, lows, blinds;
} xc_park_t;

/* Call often. started: records the DSP has started. Returns the word for XC_FEED_HOLD_OFF. */
static inline uint32_t xc_park_step(xc_park_t *p, const volatile xc_feed_record_t *records,
                                    uint32_t started, int locked)
{
    uint64_t sum = 0;
    uint32_t n, i;

    if (started < p->looked) /* the loop was started again */
        *p = (xc_park_t){0};
    if (started < 64u || started - p->looked < XC_PARK_EVERY)
        return (uint32_t)p->hold;
    p->looked = started;
    for (n = 0; n < XC_PARK_RECORDS; n++) {
        /* The last record may still be on its way. */
        const volatile xc_feed_record_t *r = &records[(started - 2u - 4u * n) % XC_FEED_RECORDS];
        for (i = 0; i < 4; i++) {
            int32_t v = r->iq[i];
            sum += (uint32_t)(v * v);
        }
    }
    p->power = (uint32_t)(sum / (XC_PARK_RECORDS * 4u));
    if (!p->hold) {
        if (p->resting && started - p->since < XC_PARK_FREE_TIME)
            return 0;
        p->resting = 0;
        if (p->power >= XC_PARK_GOOD * XC_PARK_GOOD) {
            p->hold = 1;
            p->holds++;
            p->good_at = p->seen_at = started;
        }
        return (uint32_t)p->hold;
    }
    if (p->power >= XC_PARK_LOW * XC_PARK_LOW)
        p->good_at = started;
    if (locked)
        p->seen_at = started;
    if (started - p->good_at >= XC_PARK_LOW_TIME) {
        p->hold = 0;
        p->lows++;
    } else if (started - p->seen_at >= XC_PARK_BLIND_TIME) {
        p->hold = 0;
        p->blinds++;
        p->resting = 1;
        p->since = started;
    }
    return (uint32_t)p->hold;
}

#endif /* XC_PARK_H */
