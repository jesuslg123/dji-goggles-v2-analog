/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dvr_ctl.h: when to record. The record button starts and stops; a recording also ends by itself some
 * seconds after the video is lost. Only decisions: no files, no encoder, no clock of its own.
 */
#ifndef DVR_CTL_H
#define DVR_CTL_H

#include <stdint.h>

/*
 * Is there video, or noise? Call at every pull with whether the decoder follows the lines now (locked, and
 * hardly any sync missed). Noise locks for a moment now and then, and good video misses syncs in the radio's
 * pauses, so a look says little: count them over half a second. In between the last answer stays.
 */
#define DVR_LOOK_MS 500u
#define DVR_VIDEO_PERCENT 50u
#define DVR_NOISE_PERCENT 15u
#define DVR_LOCK_COAST 3 /* more lines without a sync than this is not following */

typedef struct {
    uint32_t since, looks, good;
    int started, video;
} dvr_signal_t;

/* samples: 0 if nothing came. Half a second of nothing is no video. */
static inline int dvr_signal_step(dvr_signal_t *s, uint32_t now_ms, uint32_t samples, int following)
{
    if (!s->started) {
        s->started = 1;
        s->since = now_ms;
    }
    if (samples) {
        s->looks++;
        s->good += following != 0;
    }
    if (now_ms - s->since >= DVR_LOOK_MS) {
        if (s->good * 100u < s->looks * DVR_NOISE_PERCENT || s->looks == 0)
            s->video = 0;
        else if (s->good * 100u >= s->looks * DVR_VIDEO_PERCENT)
            s->video = 1;
        s->since = now_ms;
        s->looks = s->good = 0;
    }
    return s->video;
}

#define DVR_LOST_S 10u /* default; 0: only the button stops */

typedef enum { DVR_NOTHING, DVR_START, DVR_STOP, DVR_STOP_LOST } dvr_action_t;

typedef struct {
    int recording;
    uint32_t lost_ms;      /* setting */
    uint32_t presses;      /* handled so far */
    uint32_t started, video_at;
} dvr_ctl_t;

/*
 * presses: how often the button was pressed since the program started. An even number of new ones cancels out.
 * ended: the recording ended by itself (card full, taken out): the next press starts a new one.
 */
static inline dvr_action_t dvr_ctl_step(dvr_ctl_t *c, uint32_t now_ms, uint32_t presses, int video, int ended)
{
    int pressed = (int)((presses - c->presses) & 1u);

    c->presses = presses;
    if (c->recording && ended)
        c->recording = 0;
    if (!c->recording) {
        if (!pressed)
            return DVR_NOTHING;
        c->recording = 1;
        c->started = c->video_at = now_ms;
        return DVR_START;
    }
    if (video)
        c->video_at = now_ms;
    if (!pressed && (c->lost_ms == 0 || now_ms - c->video_at < c->lost_ms))
        return DVR_NOTHING;
    c->recording = 0;
    return pressed ? DVR_STOP : DVR_STOP_LOST;
}

/* The record button: a short press counts when it is let go. Held longer it leaves the view, as it always did. */
#define DVR_HOLD_MS 1500

typedef enum { DVR_KEY_NONE, DVR_KEY_PRESS, DVR_KEY_LEAVE } dvr_key_t;

typedef struct {
    int down;
    int64_t at;
} dvr_button_t;

/* value: 1 down, 0 up, 2 repeat, as in struct input_event. */
static inline dvr_key_t dvr_button(dvr_button_t *b, int value, int64_t ms)
{
    if (value == 1) {
        b->down = 1;
        b->at = ms;
    } else if (value == 0 && b->down) { /* an "up" alone belongs to a press from before the view */
        b->down = 0;
        return ms - b->at >= DVR_HOLD_MS ? DVR_KEY_LEAVE : DVR_KEY_PRESS;
    }
    return DVR_KEY_NONE;
}

#endif /* DVR_CTL_H */
