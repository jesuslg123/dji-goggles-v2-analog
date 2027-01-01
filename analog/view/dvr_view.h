/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dvr_view.h: the DVR as the viewer sees it. Only on if /blackbox/analog_view.dvr exists.
 *
 * dvr_view_step() runs in the thread that finds the lines, after every read: it decides (dvr_ctl.h) and never
 * waits. A thread of its own opens the file, asks the encoder for each picture and closes the file. A third one
 * writes to the card (dvr_rec.h).
 *
 * THERE IS NO ENCODER YET (docs/dvr.md): dvr_encoder is NULL, and the button answers "NO ENCODER".
 */
#ifndef DVR_VIEW_H
#define DVR_VIEW_H

#include <sys/resource.h>
#include <time.h>

#include "dvr_ctl.h"
#include "dvr_rec.h"
#include "j1_words.h"
#include "xc_draw.h"
#include "xc_feed.h"

/* Seconds without video until a recording ends. Empty: 10. 0: only the button ends it. */
#ifndef DVR_PATH
#define DVR_PATH "/blackbox/analog_view.dvr"
#endif
/* Exists: a recording starts by itself when video comes. The menu's AUTO REC makes it and removes it. */
#ifndef DVR_AUTO_PATH
#define DVR_AUTO_PATH "/blackbox/analog_view.autorec"
#endif
#ifndef DVR_CARD
#define DVR_CARD "/storage/sdcard0"
#define DVR_CARD_THERE() rec_card(DVR_CARD, "/storage")
#endif
#define DVR_DCIM DVR_CARD "/DCIM"
#define DVR_DIR DVR_DCIM "/100MEDIA" /* the only folder that DJI's Playback lists, besides the card itself */
#define DVR_MESSAGE_MS 4000u
#define DVR_FAILED_MAX 30u /* pictures in a row */
#define DVR_PICTURE_MAX 0x3b000u

/* Shared memory for the compressor, physical. What it works in: between the frame and the slots of xc_draw.h. Its
 * results: in the half that the records do not use any more, some in turns, so that one can be copied while the next
 * is made. PAL needs that place: beside its work only 28 KB are free. */
#define DVR_WORK_PHYS (XC_DRAW_FRAMES_PHYS + XC_DRAW_FRAME_BYTES)
#define DVR_RESULTS 4u
#define DVR_RESULT_PHYS(k) (XC_FEED_FREE_PHYS + ((k) % DVR_RESULTS) * DVR_PICTURE_MAX)
_Static_assert(DVR_WORK_PHYS + J1_WORK_BYTES(576) <= XC_DRAW_SLOTS_PHYS && J1_WORK_BYTES(480) <= J1_WORK_BYTES(576),
               "the compressor's work does not fit");
_Static_assert(XC_FEED_FREE_PHYS + DVR_RESULTS * DVR_PICTURE_MAX <= XC_FEED_FREE_END &&
               XC_FEED_FREE_END == XC_DRAW_FRAMES_PHYS && XC_FEED_FREE_PHYS % 4096u == 0,
               "the compressor's results do not fit");

static void logf_(const char *fmt, ...);

typedef struct {
    int width, height;
    int (*open)(void);                                             /* 0: ready */
    uint32_t (*head)(uint8_t *to, uint32_t max);                   /* SPS and PPS */
    uint32_t (*picture)(uint8_t *to, uint32_t max, int *key);      /* what is shown now. 0: failed */
    void (*close)(void);
} dvr_encoder_t;
static const dvr_encoder_t *dvr_encoder;
static const dvr_encoder_t *dvr_encoder_pal; /* 576 rows from the top of the frame, not 480 from row 48 */
/* The bigger picture (xc_draw.h): always the place of 100 %, so that a file keeps its size whatever the scale. Its frame
 * lies over DVR_WORK_PHYS: the two above cannot serve here, and this one needs a place of its own (docs/dvr.md). */
static const dvr_encoder_t *dvr_encoder_big;

/* What the display shows. A file has one of them. */
typedef enum { DVR_NTSC, DVR_PAL, DVR_BIG } dvr_shape_t;
#define DVR_SHAPE(big, pal) ((big) ? DVR_BIG : (pal) ? DVR_PAL : DVR_NTSC)
static const dvr_encoder_t *dvr_encoder_for(dvr_shape_t shape)
{
    return shape == DVR_BIG ? dvr_encoder_big : shape == DVR_PAL ? dvr_encoder_pal : dvr_encoder;
}

typedef enum { DVR_IDLE, DVR_MENDING, DVR_WORKING, DVR_CLOSING, DVR_ENDED } dvr_phase_t;

static struct {
    /* Of the view thread. */
    int on;
    dvr_ctl_t ctl;
    dvr_signal_t signal;
    uint32_t began, message_at, fields, asked;
    dvr_shape_t shape;         /* the picture shown */
    int again;                 /* the size changed: the file is being closed, and then another one begins */
    int counting;              /* the text is the time */
    char message[24], text[24];
    /* Shared, under lock. */
    pthread_mutex_t lock;
    pthread_cond_t wake;
    dvr_phase_t phase;
    int stop, joinable;
    uint32_t due;              /* pictures asked for */
    const char *result;        /* what to show when it has ended */
    pthread_t thread;
    const dvr_encoder_t *encoder; /* of this file. Set before the thread starts */
    /* Of the recording thread. */
    rec_t rec;
    uint8_t picture[DVR_PICTURE_MAX];
} g_dvr = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static volatile uint32_t g_dvr_presses; /* the record button, counted by the thread of the buttons */
static volatile int g_dvr_button;       /* 1: that button is ours, not "leave" */
static volatile int g_dvr_auto;         /* start with the video. Read at the start of the view, then set by the menu */

static void dvr_set_auto(int on)
{
    int fd = -1;
    if (on ? (fd = open(DVR_AUTO_PATH, O_WRONLY | O_CREAT, 0644)) < 0 : unlink(DVR_AUTO_PATH) != 0 && errno != ENOENT)
        logf_("analog_view: dvr: the setting is not kept: %s", strerror(errno));
    if (fd >= 0)
        close(fd);
    g_dvr_auto = on;
    logf_("analog_view: dvr: start by itself: %s", on ? "on" : "off");
}

static uint64_t dvr_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static const char *dvr_words(rec_state_t s)
{
    return s == REC_FULL ? "SD FULL" : s == REC_NO_CARD ? "NO SD CARD" : s == REC_ERROR ? "REC ERROR" : "SAVED";
}

static void dvr_mended(const char *path, long cut)
{
    if (cut < 0)
        logf_("analog_view: dvr: %s was not finished, and cannot be mended", path);
    else
        logf_("analog_view: dvr: %s was not finished: %ld bytes cut off", path, cut);
}

/*
 * One look at the card: a new one (*seen is 0) gets its unfinished files mended, so that DJI's Playback does not stop
 * at them. Not while something is recorded.
 */
static void dvr_mend_step(int *seen)
{
    int there = DVR_CARD_THERE(), idle;

    if (!there || *seen) {
        *seen = there;
        return;
    }
    pthread_mutex_lock(&g_dvr.lock);
    idle = g_dvr.phase == DVR_IDLE;
    if (idle)
        g_dvr.phase = DVR_MENDING;
    pthread_mutex_unlock(&g_dvr.lock);
    if (!idle)
        return;
    rec_mend_all(DVR_DIR, dvr_mended);
    pthread_mutex_lock(&g_dvr.lock);
    g_dvr.phase = DVR_IDLE;
    pthread_mutex_unlock(&g_dvr.lock);
    *seen = 1;
}

/* From the start of DJI's interface on, also while the view is closed. */
static void *dvr_mend_main(void *arg)
{
    int seen = 0;
    (void)arg;
    for (;; sleep(2)) {
        if (access(DVR_PATH, F_OK) == 0)
            dvr_mend_step(&seen);
    }
    return NULL;
}

static const char *dvr_record(void)
{
    const dvr_encoder_t *encoder = g_dvr.encoder;
    uint8_t head[128];
    uint32_t n, seen = 0, failed = 0, taken = 0, missed = 0;
    rec_state_t state;
    int stop = 0;

    if (!DVR_CARD_THERE())
        return dvr_words(REC_NO_CARD);
    if ((mkdir(DVR_DCIM, 0775) != 0 && errno != EEXIST) || (mkdir(DVR_DIR, 0775) != 0 && errno != EEXIST))
        return dvr_words(REC_ERROR);
    rec_mend_all(DVR_DIR, dvr_mended); /* a card changed so fast that nobody saw it */
    if (encoder->open() != 0)
        return "NO ENCODER";
    n = encoder->head(head, sizeof(head));
    state = rec_start(&g_dvr.rec, DVR_DIR, head, n, encoder->width, encoder->height);
    if (state != REC_OK) {
        encoder->close();
        return dvr_words(state);
    }
    logf_("analog_view: dvr: %s, %dx%d", g_dvr.rec.path, encoder->width, encoder->height);
    while (!stop && failed < DVR_FAILED_MAX && g_dvr.rec.state == REC_OK) {
        uint32_t bytes, time;
        int key = 0;
        pthread_mutex_lock(&g_dvr.lock);
        while (g_dvr.due == seen && !g_dvr.stop)
            pthread_cond_wait(&g_dvr.wake, &g_dvr.lock);
        stop = g_dvr.stop;
        if (g_dvr.due - seen > 1)
            missed += g_dvr.due - seen - 1;
        seen = g_dvr.due;
        pthread_mutex_unlock(&g_dvr.lock);
        if (stop)
            break;
        time = (uint32_t)(dvr_us() * 9u / 100u); /* REC_HZ */
        bytes = encoder->picture(g_dvr.picture, sizeof(g_dvr.picture), &key);
        failed = bytes ? 0 : failed + 1;
        if (bytes)
            taken += (uint32_t)rec_picture(&g_dvr.rec, g_dvr.picture, bytes, key, time);
    }
    encoder->close();
    state = rec_stop(&g_dvr.rec);
    logf_("analog_view: dvr: closed, state %d, pictures %u, encoder late for %u and failed at the last %u, card too slow for %u",
          (int)state, taken, missed, failed, g_dvr.rec.lost);
    return state == REC_OK && failed >= DVR_FAILED_MAX ? "ENCODER ERROR" : dvr_words(state);
}

static void *dvr_main(void *arg)
{
    const char *result;
    (void)arg;
    setpriority(PRIO_PROCESS, (id_t)gettid(), -5); /* after the threads of the picture */
    result = dvr_record();
    pthread_mutex_lock(&g_dvr.lock);
    g_dvr.result = result;
    g_dvr.phase = DVR_ENDED;
    pthread_mutex_unlock(&g_dvr.lock);
    return NULL;
}

/* Returns NULL, or why it cannot start. */
static const char *dvr_begin(void)
{
    if (!dvr_encoder_for(g_dvr.shape))
        return "NO ENCODER";
    if (g_dvr.phase != DVR_IDLE)
        return "SD BUSY"; /* the last file is still being written */
    g_dvr.stop = 0;
    g_dvr.due = 0;
    g_dvr.encoder = dvr_encoder_for(g_dvr.shape);
    g_dvr.phase = DVR_WORKING;
    g_dvr.joinable = pthread_create(&g_dvr.thread, NULL, dvr_main, NULL) == 0;
    if (!g_dvr.joinable)
        g_dvr.phase = DVR_IDLE;
    return g_dvr.joinable ? NULL : "REC ERROR";
}

static void dvr_end(void)
{
    if (g_dvr.phase == DVR_WORKING)
        g_dvr.phase = DVR_CLOSING;
    g_dvr.stop = 1;
    pthread_cond_signal(&g_dvr.wake);
}

static void dvr_say(uint32_t now, const char *what)
{
    snprintf(g_dvr.message, sizeof(g_dvr.message), "%s", what);
    g_dvr.message_at = now;
}

/* Collects a recording that has ended. Returns what it says, or NULL. */
static const char *dvr_collect(void)
{
    const char *result = NULL;
    if (g_dvr.phase == DVR_ENDED) {
        pthread_join(g_dvr.thread, NULL); /* it has nothing left to do */
        result = g_dvr.result;
        g_dvr.phase = DVR_IDLE;
    }
    return result;
}

static void dvr_view_start(dvr_shape_t shape)
{
    FILE *f = fopen(DVR_PATH, "r");
    unsigned seconds = DVR_LOST_S;

    g_dvr.on = f != NULL;
    g_dvr_auto = f && access(DVR_AUTO_PATH, F_OK) == 0;
    if (f) {
        if (fscanf(f, "%u", &seconds) != 1 || seconds > 3600)
            seconds = DVR_LOST_S;
        fclose(f);
        logf_("analog_view: dvr: on, %sends %u s after the video is lost%s", g_dvr_auto ? "starts with the video, " : "", seconds,
              dvr_encoder_for(shape) ? "" : ". There is no encoder yet for this picture");
    }
    g_dvr.ctl = (dvr_ctl_t){.lost_ms = seconds * 1000u, .presses = g_dvr_presses};
    g_dvr.signal = (dvr_signal_t){0};
    g_dvr.message[0] = g_dvr.text[0] = 0;
    g_dvr.asked = 0;
    g_dvr.shape = shape;
    g_dvr.again = g_dvr.counting = 0;
    g_dvr_button = g_dvr.on;
}

/*
 * After every read. following: the decoder follows the lines. fields: shown so far where the encoder can see them.
 * can: it can see them now. shape: what is shown. An MP4 has one size, so when that changes the file ends and another
 * begins. Returns 1 if text has changed, 2 if it says something new and not only the time.
 */
static int dvr_view_step(uint32_t samples, int following, uint32_t fields, int can, dvr_shape_t shape)
{
    uint32_t now;
    dvr_action_t what;
    const char *result, *why = NULL;
    char text[sizeof(g_dvr.text)];
    int video, was, counts;

    if (!g_dvr.on)
        return 0;
    now = (uint32_t)(dvr_us() / 1000u);
    video = dvr_signal_step(&g_dvr.signal, now, samples, following);
    pthread_mutex_lock(&g_dvr.lock);
    result = dvr_collect();
    if (g_dvr.again && result) {
        g_dvr.again = 0;
        if (g_dvr.ctl.recording && can && strcmp(result, dvr_words(REC_OK)) == 0) {
            g_dvr.shape = shape;
            result = dvr_begin(); /* NULL: it goes on */
            g_dvr.began = now;
            g_dvr.asked = fields / 2;
            g_dvr.counting = 0;
        }
    }
    if (shape != g_dvr.shape) {
        g_dvr.shape = shape;
        if (g_dvr.ctl.recording && !result && g_dvr.phase == DVR_WORKING) {
            g_dvr.again = 1;
            dvr_end();
        }
    }
    was = g_dvr.ctl.recording;
    what = dvr_ctl_step(&g_dvr.ctl, now, g_dvr_presses, video, result != NULL || !can,
                        !g_dvr_auto ? DVR_AUTO_OFF : can && g_dvr.phase == DVR_IDLE ? DVR_AUTO_ON : DVR_AUTO_WAIT);
    if (was && !can && !result)
        g_dvr.ctl.spent = 0; /* neither the person nor the card ended it: go on when the picture is back */
    if (what == DVR_START || what == DVR_START_AUTO) {
        g_dvr.began = now;
        g_dvr.asked = fields / 2;
        why = can ? dvr_begin() : "NOT WITH THIS PICTURE";
        if (why)
            g_dvr.ctl.recording = 0;
    } else if (was && !g_dvr.ctl.recording) {
        dvr_end();
        if (!can && !result)
            why = "REC STOPPED";
    } else if (g_dvr.ctl.recording && fields / 2 != g_dvr.asked) { /* every second field: 30 per second, PAL 25 */
        g_dvr.asked = fields / 2;
        g_dvr.due++;
        pthread_cond_signal(&g_dvr.wake);
    }
    pthread_mutex_unlock(&g_dvr.lock);

    if (what != DVR_NOTHING || why)
        logf_("analog_view: dvr: %s%s%s", what == DVR_START ? "button: start" :
              what == DVR_START_AUTO ? "video: start" : what == DVR_STOP ? "button: stop" :
              what == DVR_STOP_LOST ? "video lost: stop" : "ends", why ? ": " : "", why ? why : "");
    if (result)
        logf_("analog_view: dvr: result: %s", result);
    if (why)
        dvr_say(now, why);
    else if (result)
        dvr_say(now, result);
    if (g_dvr.ctl.recording)
        snprintf(text, sizeof(text), "REC %u:%02u", (now - g_dvr.began) / 60000u, (now - g_dvr.began) / 1000u % 60u);
    else if (g_dvr.message[0] && now - g_dvr.message_at < DVR_MESSAGE_MS)
        snprintf(text, sizeof(text), "%s", g_dvr.message);
    else
        text[0] = g_dvr.message[0] = 0;
    counts = g_dvr.counting && g_dvr.ctl.recording;
    g_dvr.counting = g_dvr.ctl.recording;
    if (strcmp(text, g_dvr.text) == 0 && counts == g_dvr.counting)
        return 0;
    memcpy(g_dvr.text, text, sizeof(text));
    return !text[0] || counts ? 1 : 2;
}

/* A recording will start by itself when video comes. */
static int dvr_ready(void)
{
    return g_dvr.on && g_dvr_auto && !g_dvr.ctl.recording && !g_dvr.ctl.spent;
}

/* The view ends: so does the recording. Its thread closes the file; nobody waits for it here. */
static void dvr_view_stop(void)
{
    g_dvr_button = 0;
    if (!g_dvr.on)
        return;
    pthread_mutex_lock(&g_dvr.lock);
    dvr_end();
    pthread_mutex_unlock(&g_dvr.lock);
    g_dvr.on = 0;
    g_dvr.text[0] = 0;
}

#endif /* DVR_VIEW_H */
