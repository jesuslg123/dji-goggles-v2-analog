/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_gain.h: which gain should the radio have? Only the rule: it reads the level from the DSP's records and says when
 * to change the gain, and to what. Who sets it: view/gain_radio.h. Why like this: docs/gain-control.md.
 *
 * Needs DJI's link search parked, or that moves the gain too. The limits come from arithmetic for a clipped carrier, not from
 * pictures. Not tried on the goggles.
 */
#ifndef XC_GAIN_H
#define XC_GAIN_H

#include "xc_feed.h"

/* Levels: mean square of I and Q, the viewer's `power=`. */
#define XC_GAIN_HIGH 4000000u
#define XC_GAIN_MIDDLE 630000u
#define XC_GAIN_LOW 100000u
#define XC_GAIN_CLIP 3900         /* I or Q this large: clipped. They stop near 4,000 */
/* Gain in the radio's units, about 1 dB each. */
#define XC_GAIN_START 20
#define XC_GAIN_LEAST (-40)
#define XC_GAIN_MOST 40
/* Times in records: 120 per ms. */
#define XC_GAIN_EVERY 120u        /* between looks */
#define XC_GAIN_LOOKS 10u         /* looks per measurement */
#define XC_GAIN_LOOK_RECORDS 8u   /* records per look: 16 pairs of I and Q */
#define XC_GAIN_SETTLE 2400u      /* 20 ms after a change: thrown away */
#define XC_GAIN_DOWN_WAIT 24000u  /* 200 ms between a change and the next one down */
#define XC_GAIN_UP_TIME 120000u   /* 1 s under LOW before going up */
#define XC_GAIN_LAST 5u           /* measurements looked at to go down, */
#define XC_GAIN_OVER 4u           /* and how many of them must be too high */
#define XC_GAIN_OBEY 18000u       /* 150 ms after a change the level must have moved */
#define XC_GAIN_SLEPT 12000u      /* 100 ms without a look: what was before counts no more */

typedef struct {
    int gain;             /* what the radio should have now */
    int deaf;             /* changes in a row that the level did not follow */
    uint32_t changes;
    uint32_t power;       /* of the last measurement */
    uint32_t clipped;     /* pairs of it that were clipped, of 160 */
    /* the measurement being made */
    uint32_t looked, looks, bad;
    uint64_t sum;
    /* since the last change */
    uint32_t changed_at, low_since, top, n;
    uint32_t powers[XC_GAIN_LAST], clips[XC_GAIN_LAST];
    /* did the last change work? */
    int step;
    uint32_t before;
} xc_gain_t;

/* 10 x log10(to / from) in whole dB, 0 to 40. */
static inline int xc_gain_db(uint32_t from, uint32_t to)
{
    uint64_t v = ((uint64_t)(from ? from : 1u)) << 8, goal = (uint64_t)to << 8;
    int n = 0;
    while (n < 40 && ((v * 4596u) >> 12) < goal) { /* half a dB more is still not enough */
        v = (v * 5157u) >> 12;                     /* 1 dB */
        n++;
    }
    return n;
}

/* Everything measured so far belongs to another gain or channel. */
static inline void xc_gain_forget(xc_gain_t *g, uint32_t now)
{
    g->changed_at = g->low_since = g->looked = now;
    g->looks = g->bad = g->n = g->top = 0;
    g->sum = 0;
}

/* At the start and after each tuning: the radio gets XC_GAIN_START. */
static inline void xc_gain_start(xc_gain_t *g, uint32_t now)
{
    uint32_t changes = g->changes;
    *g = (xc_gain_t){0};
    g->changes = changes;
    g->gain = XC_GAIN_START;
    xc_gain_forget(g, now);
}

/* One finished measurement. Returns 1 if g->gain is new and must be set in the radio. */
static inline int xc_gain_measured(xc_gain_t *g, uint32_t now, uint32_t power, uint32_t clipped)
{
    const uint32_t pairs = XC_GAIN_LOOKS * XC_GAIN_LOOK_RECORDS * 2u;
    uint32_t i, over = 0, clips = 0, at = power;
    uint64_t sum = 0;
    int step = 0, gain;

    g->power = power;
    g->clipped = clipped;
    if (g->step) { /* since the last change: did the level move at all? The radio may be slow. Not known if it clips. */
        uint32_t least = g->before < power ? g->before : power, most = g->before < power ? power : g->before;
        int late = now - g->changed_at >= XC_GAIN_OBEY;
        if (clipped * 10u >= pairs) {
            if (late)
                g->step = 0;
        } else if (xc_gain_db(least, most) >= 2) {
            g->deaf = g->step = 0;
        } else if (late) {
            g->deaf++;
            g->step = 0;
        }
    }

    g->powers[g->n % XC_GAIN_LAST] = power;
    g->clips[g->n % XC_GAIN_LAST] = clipped;
    g->n++;
    if (power >= XC_GAIN_LOW) {
        g->low_since = now;
        g->top = 0;
    } else if (power > g->top) {
        g->top = power;
    }

    if (g->n >= XC_GAIN_LAST) {
        for (i = 0; i < XC_GAIN_LAST; i++) {
            over += g->powers[i] > XC_GAIN_HIGH || g->clips[i] * 10u >= pairs;
            clips += g->clips[i];
            sum += g->powers[i];
        }
        if (over >= XC_GAIN_OVER && now - g->changed_at >= XC_GAIN_DOWN_WAIT) {
            at = (uint32_t)(sum / XC_GAIN_LAST);
            if (clips * 10u >= 9u * pairs * XC_GAIN_LAST)
                step = -20;
            else if (clips * 10u >= pairs * XC_GAIN_LAST)
                step = -12;
            else
                step = -xc_gain_db(XC_GAIN_MIDDLE, at);
        }
    }
    if (!step && now - g->low_since >= XC_GAIN_UP_TIME) {
        at = g->top;
        step = xc_gain_db(at, XC_GAIN_MIDDLE);
        if (step > 12)
            step = 12;
    }

    gain = g->gain + step;
    if (gain > XC_GAIN_MOST)
        gain = XC_GAIN_MOST;
    if (gain < XC_GAIN_LEAST)
        gain = XC_GAIN_LEAST;
    if (gain == g->gain)
        return 0;
    /* A clipped level says little, a small step is lost in the video's own changes, and with no signal at a low gain the
     * converter's steps are all there is. */
    g->step = clips * 10u < pairs * XC_GAIN_LAST && at >= 100u && (gain - g->gain >= 4 || g->gain - gain >= 4)
                  ? gain - g->gain : 0;
    g->before = at;
    g->gain = gain;
    g->changes++;
    xc_gain_forget(g, now);
    return 1;
}

/* Call often. started: records the DSP has started. Returns 1 if g->gain must be set in the radio. */
static inline int xc_gain_step(xc_gain_t *g, const volatile xc_feed_record_t *records, uint32_t started)
{
    uint32_t n, power, bad;

    if (started < 64u || started - g->changed_at >= 0x80000000u) { /* the loop was started again */
        xc_gain_forget(g, started);
        return 0;
    }
    if (started - g->changed_at < XC_GAIN_SETTLE || started - g->looked < XC_GAIN_EVERY)
        return 0;
    if (started - g->looked > 10u * XC_GAIN_EVERY) { /* this thread slept: begin the measurement again */
        if (started - g->looked > XC_GAIN_SLEPT) {
            g->n = g->top = 0;
            g->low_since = started;
        } else {
            g->low_since += started - g->looked; /* only what was seen counts */
        }
        g->looks = g->bad = 0;
        g->sum = 0;
    }
    g->looked = started;
    for (n = 0; n < XC_GAIN_LOOK_RECORDS; n++) {
        /* The last record may still be on its way. One access for each pair: the memory is not cached. */
        const volatile uint32_t *pair = (const volatile uint32_t *)(const volatile void *)
            records[(started - 2u - 4u * n) % XC_FEED_RECORDS].iq;
        for (uint32_t k = 0; k < 2; k++) {
            uint32_t both = pair[k];
            int32_t i = (int16_t)(both & 0xFFFFu), q = (int16_t)(both >> 16);
            g->sum += (uint64_t)(uint32_t)(i * i) + (uint32_t)(q * q);
            g->bad += i >= XC_GAIN_CLIP || i <= -XC_GAIN_CLIP || q >= XC_GAIN_CLIP || q <= -XC_GAIN_CLIP;
        }
    }
    if (++g->looks < XC_GAIN_LOOKS)
        return 0;
    power = (uint32_t)(g->sum / (XC_GAIN_LOOKS * XC_GAIN_LOOK_RECORDS * 4u));
    bad = g->bad;
    g->looks = g->bad = 0;
    g->sum = 0;
    return xc_gain_measured(g, started, power, bad);
}

#endif /* XC_GAIN_H */
