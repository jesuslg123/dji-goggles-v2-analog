/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * gain_live.h: our own gain while the viewer runs. Parks DJI's link search, sets the gain that xc_gain.h asks for, and when
 * anything is not as expected it gives up: from then on xc_park.h decides about the search, as without this file.
 */
#ifndef GAIN_LIVE_H
#define GAIN_LIVE_H

#include "gain_radio.h"
#include "xc_gain.h"
#include "xc_park.h"

/* Times in records: 120 per ms. */
#define GAIN_LIVE_FIRST 12000u  /* the search runs this long after a tuning */
#define GAIN_LIVE_WAIT 360000u  /* 3 s for the radio to show the new channel */
#define GAIN_LIVE_PARK 2400u    /* 20 ms until the search rests: it ends its round first */
#define GAIN_LIVE_BUSY 60000u   /* 500 ms for the radio to be ready for a gain */
#define GAIN_LIVE_LOOK 12000u   /* between looks whether the gain is still ours */

enum { GAIN_LIVE_OFF, GAIN_LIVE_TUNED, GAIN_LIVE_PARKING, GAIN_LIVE_ON };

typedef struct {
    int phase;
    gain_radio_t radio;
    xc_gain_t rule;
    int set;           /* what the radio has from us */
    int waiting;       /* rule.gain is not in the radio yet */
    uint32_t at, looked, seen;
    const char *gave_up; /* why, or NULL */
} gain_live_t;

/* After each tuning. nf 0: unknown. */
static inline void gain_live_tuned(gain_live_t *l, uint16_t nf, uint32_t started)
{
    if (l->phase == GAIN_LIVE_OFF)
        return;
    l->radio.nf = nf;
    l->phase = GAIN_LIVE_TUNED;
    l->at = l->looked = l->seen = started;
}

static inline void gain_live_begin(gain_live_t *l, volatile uint32_t *page, const uint16_t state[4], uint16_t nf, uint32_t started)
{
    int i;
    *l = (gain_live_t){0};
    l->radio.page = page;
    for (i = 0; i < 4; i++)
        l->radio.state[i] = state[i];
    l->phase = GAIN_LIVE_TUNED;
    gain_live_tuned(l, nf, started);
}

static inline void gain_live_give_up(gain_live_t *l, const char *why)
{
    l->phase = GAIN_LIVE_OFF;
    l->gave_up = why;
}

/* Call often. Returns the word for XC_FEED_HOLD_OFF. */
static inline uint32_t gain_live_step(gain_live_t *l, xc_park_t *park, const volatile xc_feed_record_t *records,
                                      uint32_t started, int locked)
{
    gain_table_t t;
    int ok;

    if (l->phase != GAIN_LIVE_OFF && started - l->seen >= 0x80000000u)
        gain_live_tuned(l, l->radio.nf, started); /* the DSP loop was started again */
    l->seen = started;

    switch (l->phase) {
    case GAIN_LIVE_TUNED:
        if (started - l->at < GAIN_LIVE_FIRST || started - l->looked < XC_GAIN_EVERY)
            return 0;
        l->looked = started;
        if (gain_radio_check(&l->radio, &t) == GAIN_OK) {
            l->phase = GAIN_LIVE_PARKING;
            l->at = started;
            return 1;
        }
        if (started - l->at < GAIN_LIVE_WAIT)
            return 0;
        gain_live_give_up(l, l->radio.why);
        break;
    case GAIN_LIVE_PARKING:
        if (started - l->at < GAIN_LIVE_PARK || started - l->looked < XC_GAIN_EVERY)
            return 1;
        l->looked = started;
        ok = gain_radio_set(&l->radio, XC_GAIN_START, NULL);
        if (ok == GAIN_OK) {
            xc_gain_start(&l->rule, started);
            l->set = XC_GAIN_START;
            l->waiting = 0;
            l->phase = GAIN_LIVE_ON;
            return 1;
        }
        if (ok == GAIN_BUSY && started - l->at < GAIN_LIVE_BUSY)
            return 1;
        gain_live_give_up(l, l->radio.why);
        break;
    case GAIN_LIVE_ON:
        if (l->waiting) {
            if (started - l->looked < XC_GAIN_EVERY)
                return 1;
        } else {
            int change = xc_gain_step(&l->rule, records, started);
            if (l->rule.deaf >= 3) {
                gain_live_give_up(l, "the level does not follow the gain");
                break;
            }
            if (change) {
                l->waiting = 1;
                l->at = started;
            } else if (started - l->looked < GAIN_LIVE_LOOK) {
                return 1;
            }
        }
        l->looked = started;
        if (l->waiting) {
            ok = gain_radio_set(&l->radio, l->rule.gain, &l->set);
            if (ok == GAIN_OK) {
                l->set = l->rule.gain;
                l->waiting = 0;
                xc_gain_forget(&l->rule, started);
                return 1;
            }
            if (ok == GAIN_BUSY && started - l->at < GAIN_LIVE_BUSY)
                return 1;
        } else {
            ok = gain_radio_check(&l->radio, &t);
            if (ok != GAIN_WRONG && t.gain[0] == l->set)
                return 1;
            if (ok != GAIN_WRONG)
                l->radio.why = "somebody else changed the gain";
        }
        gain_live_give_up(l, l->radio.why);
        break;
    default:
        break;
    }
    return xc_park_step(park, records, started, locked);
}

#endif /* GAIN_LIVE_H */
