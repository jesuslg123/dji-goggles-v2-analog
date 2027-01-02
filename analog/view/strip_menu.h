/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_STRIP_MENU_H
#define ANALOG_STRIP_MENU_H
/*
 * The strip above the bigger picture: what it shows in flight, a menu with band, channel and size, and how to
 * leave: Back held. It never covers the picture. The buttons change a menu_t; the thread that draws gets it in one word.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "big_view.h"
#include "fpv_channels.h"
#include "mini_osd.h"

enum { MENU_CLOSED, MENU_OPEN, MENU_HINT };         /* state. MENU_HINT: in flight, and "HOLD BACK TO EXIT" */
enum { MENU_BAND, MENU_CHANNEL, MENU_SIZE, MENU_AUTO, MENU_ITEMS }; /* item. The last one only with a recorder */
enum { MENU_UP, MENU_DOWN, MENU_LEFT, MENU_RIGHT, MENU_OK, MENU_BACK }; /* button */
enum { MENU_NOTHING, MENU_TUNE, MENU_SMALLER, MENU_BIGGER, MENU_RECORD, MENU_DONE }; /* what is to be done */
#define MENU_MS 10000 /* without a button it closes */
#define MENU_HINT_MS 2000
#define BACK_HOLD_MS 1000

/* Back held leaves, with the strip or without it, and whatever it did when it went down. */
typedef struct {
    int code;            /* the button that is down, 0: none */
    int64_t event, seen; /* when it went down: by its event, and when we read that */
} back_t;

/* value: 1 down, 0 up, 2 repeat, as in struct input_event. 1: leave. */
static inline int back_button(back_t *b, int code, int value, int64_t event, int64_t now)
{
    if (value == 1) {
        *b = (back_t){code, event, now};
    } else if (value == 0 && b->code == code) {
        b->code = 0;
        return event - b->event >= BACK_HOLD_MS; /* read late: the button was up again before back_time() saw it */
    }
    return 0;
}

/* Only when no event waits to be read, or a late look would take a short press for a long one. */
static inline int back_time(const back_t *b, int64_t now)
{
    return b->code && now - b->seen >= BACK_HOLD_MS;
}

typedef struct {
    int state, item;
    int band, channel; /* places in FPV_BANDS */
    int64_t last_ms;
    int recorder;      /* there is one: the menu has "AUTO REC", */
    int auto_on;       /* and so it is set. MENU_RECORD: it has changed */
} menu_t;

/* A button goes down or up, while the strip is on the panel. MENU_NOTHING: the button is not for the menu. */
static inline int menu_button(menu_t *m, int button, int down, int64_t ms)
{
    int step = button == MENU_DOWN ? 1 : -1;
    if (!down)
        return m->state == MENU_OPEN ? MENU_DONE : MENU_NOTHING;
    m->last_ms = ms;
    if (button == MENU_BACK) {
        m->state = m->state == MENU_OPEN ? MENU_CLOSED : MENU_HINT;
        return MENU_DONE;
    }
    if (m->state == MENU_HINT) /* the other buttons do what they always do */
        m->state = MENU_CLOSED;
    if (button == MENU_OK) {
        m->state = m->state == MENU_CLOSED ? MENU_OPEN : MENU_CLOSED;
        m->item = MENU_CHANNEL;
        return MENU_DONE;
    }
    if (m->state == MENU_CLOSED)
        return MENU_NOTHING;
    if (button == MENU_LEFT || button == MENU_RIGHT) {
        int items = m->recorder ? MENU_ITEMS : MENU_AUTO;
        m->item = (m->item + (button == MENU_RIGHT ? 1 : items - 1)) % items;
        return MENU_DONE;
    }
    if (m->item == MENU_SIZE)
        return button == MENU_UP ? MENU_BIGGER : MENU_SMALLER;
    if (m->item == MENU_AUTO) {
        m->auto_on = !m->auto_on;
        return MENU_RECORD;
    }
    /* Down is the next one, as without the menu. */
    if (m->item == MENU_BAND)
        m->band = (m->band + (int)FPV_NUM_BANDS + step) % (int)FPV_NUM_BANDS;
    else
        m->channel = (m->channel + 8 + step) % 8;
    return MENU_TUNE;
}

static inline void menu_time(menu_t *m, int64_t ms)
{
    if (m->state != MENU_CLOSED && ms - m->last_ms >= (m->state == MENU_HINT ? MENU_HINT_MS : MENU_MS))
        m->state = MENU_CLOSED;
}

static inline uint32_t menu_pack(const menu_t *m)
{
    return (uint32_t)(m->state | m->item << 4 | m->band << 8 | m->channel << 12 | (m->recorder != 0) << 16 | (m->auto_on != 0) << 17);
}

static inline menu_t menu_unpack(uint32_t w)
{
    menu_t m = {(int)(w & 15u), (int)(w >> 4 & 15u), (int)(w >> 8 & 15u), (int)(w >> 12 & 15u), 0,
                (int)(w >> 16 & 1u), (int)(w >> 17 & 1u)};
    return m;
}

/* ---- drawing: NV12 in ordinary memory, `stride` wide and `rows` high ---- */

typedef struct { uint8_t y, u, v; } strip_colour_t;
typedef struct { uint8_t *luma, *uv; int stride, rows; } strip_image_t;

static const strip_colour_t STRIP_WHITE = {235, 128, 128}, STRIP_GREY = {150, 128, 128}, STRIP_LINE = {80, 128, 128},
    STRIP_BACK = {44, 128, 128}, STRIP_AMBER = {186, 40, 168}, STRIP_GREEN = {160, 90, 70}, STRIP_RED = {90, 100, 225},
    STRIP_BLACK = {0, 128, 128};

static inline void strip_box(const strip_image_t *im, int x, int y, int w, int h, strip_colour_t c)
{
    int i, k;
    for (k = y < 0 ? 0 : y; k < y + h && k < im->rows; k++)
        for (i = x < 0 ? 0 : x; i < x + w && i < im->stride; i++) {
            im->luma[k * im->stride + i] = c.y;
            im->uv[k / 2 * im->stride + (i & ~1)] = c.u;
            im->uv[k / 2 * im->stride + (i | 1)] = c.v;
        }
}

static inline void strip_frame(const strip_image_t *im, int x, int y, int w, int h, int edge, strip_colour_t c, strip_colour_t in)
{
    strip_box(im, x, y, w, h, c);
    strip_box(im, x + edge, y + edge, w - 2 * edge, h - 2 * edge, in);
}

/* The font of mini_osd.h in one colour, 6 * scale dots for each letter. Returns where the next one goes. */
static inline int strip_text(const strip_image_t *im, int x, int y, int scale, strip_colour_t c, const char *text)
{
    for (; *text; text++, x += 6 * scale) {
        const uint8_t *g = mini_osd_glyph(*text);
        for (int k = 0; k < 35; k++)
            if (g[k / 7] >> k % 7 & 1)
                strip_box(im, x + k / 7 * scale, y + k % 7 * scale, scale, scale, c);
    }
    return x;
}

/* Up or down, 2 * 7 dots wide. */
static inline void strip_arrow(const strip_image_t *im, int x, int y, int down, strip_colour_t c)
{
    for (int k = 0; k < 8; k++)
        strip_box(im, x + 7 - k, down ? y + 7 - k : y + k, 2 * k + 1, 1, c);
}

static inline void strip_bars(const strip_image_t *im, int x, int bottom, int signal)
{
    for (int k = 0; k < 5; k++)
        strip_box(im, x + 12 * k, bottom - 10 - 6 * k, 8, 10 + 6 * k, k < signal ? STRIP_GREEN : STRIP_LINE);
}

typedef struct {
    char channel[24]; /* "R1 5658MHZ" */
    int pal, signal, percent;
    uint32_t menu;    /* menu_pack() */
    int rec_on;       /* recording: a red dot, and the time out of rec */
    char rec[24];     /* what the recorder says: "REC 2:14", "SAVED". Empty: no recorder, or nothing to say */
    int rec_ready;    /* it will start by itself when video comes */
} strip_view_t;

/* Every piece has one place, the same in flight, with the menu open and beside the hint: only the boxes and their
 * names come and go. Only the recorder's time makes room for ON or OFF. All text stands on one line. */
enum { STRIP_TEXT = 36, STRIP_NAME = 13, STRIP_BARS = 650, STRIP_KIND = 722, STRIP_REC = 828 }; /* a row; dots from `left` */
static const int16_t STRIP_ITEM[MENU_ITEMS][2] = {{0, 196}, {204, 236}, {448, 148}, {816, 272}}; /* place and width */

/* A button's name in a box, and the text after it. */
static inline void strip_key(const strip_image_t *im, int x, const char *key, strip_colour_t c, const char *text)
{
    int w = 18 * (int)strlen(key) + 13;
    strip_frame(im, x, STRIP_TEXT - 10, w, 41, 3, c, STRIP_BACK);
    strip_text(im, x + 8, STRIP_TEXT, 3, c, key);
    strip_text(im, x + w + 8, STRIP_TEXT, 3, STRIP_WHITE, text);
}

static inline strip_colour_t strip_rec_colour(const strip_view_t *v)
{
    return v->rec_on ? STRIP_WHITE : strcmp(v->rec, "SAVED") ? STRIP_AMBER : STRIP_GREEN;
}

/* What the recorder says: a red dot and the time, or a message. */
static inline void strip_rec(const strip_image_t *im, const strip_view_t *v, int x)
{
    static const uint8_t in[9] = {6, 4, 3, 2, 1, 1, 0, 0, 0};
    const char *text = v->rec_on && strncmp(v->rec, "REC ", 4) == 0 ? v->rec + 4 : v->rec;
    for (int k = 0; k < 18 && v->rec_on; k++) /* round, 18 dots */
        strip_box(im, x + in[k < 9 ? k : 17 - k], STRIP_TEXT + 2 + k, 18 - 2 * in[k < 9 ? k : 17 - k], 1, STRIP_RED);
    strip_text(im, x + (v->rec_on ? 28 : 0), STRIP_TEXT, 3, strip_rec_colour(v), text);
}

/* The whole strip, from the left edge of the picture at 100 % on. */
static inline void strip_draw(const strip_image_t *im, const strip_view_t *v, int left)
{
    static const char *const names[MENU_ITEMS] = {"BAND", "CHANNEL", "SIZE", "AUTO REC"};
    menu_t m = menu_unpack(v->menu);
    char text[MENU_ITEMS][24] = {"", "", "", ""};
    int k, x, set = m.state == MENU_OPEN && m.recorder; /* the box for AUTO REC is there */
    memset(im->luma, 0, (size_t)im->stride * (size_t)im->rows);
    memset(im->uv, 128, (size_t)im->stride * (size_t)im->rows / 2u);
    strip_bars(im, left + STRIP_BARS, STRIP_TEXT + 21, v->signal);
    strip_text(im, left + STRIP_KIND, STRIP_TEXT, 3, STRIP_GREY, v->pal ? "PAL" : "NTSC");
    if (!set) {
        if (m.recorder && m.auto_on) {
            strip_text(im, left + STRIP_REC, STRIP_NAME, 2, STRIP_GREY, names[MENU_AUTO]);
            if (!v->rec[0])
                strip_text(im, left + STRIP_REC, STRIP_TEXT, 3, STRIP_GREY, v->rec_ready ? "READY" : "STOPPED");
        }
        strip_rec(im, v, left + STRIP_REC);
    }
    if (m.state == MENU_HINT) {
        x = strip_text(im, left, STRIP_TEXT, 3, STRIP_WHITE, "HOLD") + 10;
        strip_key(im, x, "BACK", STRIP_AMBER, "TO EXIT");
        return;
    }
    snprintf(text[MENU_SIZE], sizeof(text[0]), "%d%%", v->percent);
    snprintf(text[MENU_AUTO], sizeof(text[0]), "%s", m.auto_on ? "ON" : "OFF");
    if (m.state == MENU_OPEN) { /* the buttons are ahead of the radio */
        const fpv_band_t *band = &FPV_BANDS[(size_t)m.band % FPV_NUM_BANDS];
        snprintf(text[MENU_BAND], sizeof(text[0]), "%s", band->name);
        snprintf(text[MENU_CHANNEL], sizeof(text[0]), "%c%d %uMHZ", band->band, m.channel % 8 + 1, (unsigned)band->mhz[m.channel % 8]);
    } else {
        snprintf(text[MENU_CHANNEL], sizeof(text[0]), "%.10s", v->channel);
        for (k = 0; k < (int)FPV_NUM_BANDS; k++)
            if (v->channel[0] == FPV_BANDS[k].band && v->channel[1] >= '1' && v->channel[1] <= '8' && v->channel[2] == ' ')
                snprintf(text[MENU_BAND], sizeof(text[0]), "%s", FPV_BANDS[k].name);
    }
    for (k = 0; k < (set ? MENU_ITEMS : MENU_AUTO); k++) {
        int open = m.state == MENU_OPEN, on = open && k == m.item, w = STRIP_ITEM[k][1];
        x = left + STRIP_ITEM[k][0];
        if (open) {
            strip_frame(im, x, 4, w, 64, on ? 4 : 2, on ? STRIP_WHITE : STRIP_LINE, on ? STRIP_BACK : STRIP_BLACK);
            if (k == MENU_AUTO && !v->rec_on && v->rec[0]) /* a message is too long to stand beside ON */
                strip_text(im, x + 12, STRIP_NAME, 2, strip_rec_colour(v), v->rec);
            else
                strip_text(im, x + 12, STRIP_NAME, 2, STRIP_GREY, names[k]);
        }
        if (on) {
            strip_arrow(im, x + w - 26, 16, 0, STRIP_AMBER);
            strip_arrow(im, x + w - 26, 46, 1, STRIP_AMBER);
        }
        strip_text(im, x + 12, STRIP_TEXT, 3, on ? STRIP_AMBER : open || k == MENU_CHANNEL ? STRIP_WHITE : STRIP_GREY, text[k]);
    }
    if (set && v->rec_on)
        strip_rec(im, v, left + STRIP_REC + 84);
}
#endif
