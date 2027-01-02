/* SPDX-License-Identifier: GPL-2.0-only */
/* The menu in the strip above the bigger picture: buttons, and that it draws in its place. With a file name as an
 * argument it writes the strips there, one below another, as raw NV12. */
#include <stdlib.h>

#include "strip_menu.h"

static int failed;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failed = 1; } } while (0)
enum { W = 1152, H = 72, LEFT = 32, RIGHT = W - LEFT };

static int click(menu_t *m, int button, int64_t ms)
{
    int what = menu_button(m, button, 1, ms);
    menu_button(m, button, 0, ms + 50);
    return what;
}

static void buttons(void)
{
    menu_t m = {MENU_CLOSED, MENU_CHANNEL, 4, 0, 0, 0, 0};
    /* Closed: channel and size stay with the viewer. */
    CHECK(click(&m, MENU_UP, 0) == MENU_NOTHING && click(&m, MENU_LEFT, 0) == MENU_NOTHING && m.state == MENU_CLOSED);
    CHECK(click(&m, MENU_OK, 0) == MENU_DONE && m.state == MENU_OPEN && m.item == MENU_CHANNEL);
    CHECK(click(&m, MENU_DOWN, 0) == MENU_TUNE && m.channel == 1);
    CHECK(click(&m, MENU_UP, 0) == MENU_TUNE && click(&m, MENU_UP, 0) == MENU_TUNE && m.channel == 7 && m.band == 4);
    CHECK(click(&m, MENU_RIGHT, 0) == MENU_DONE && m.item == MENU_SIZE);
    CHECK(click(&m, MENU_UP, 0) == MENU_BIGGER && click(&m, MENU_DOWN, 0) == MENU_SMALLER);
    CHECK(click(&m, MENU_RIGHT, 0) == MENU_DONE && m.item == MENU_BAND);
    CHECK(click(&m, MENU_DOWN, 0) == MENU_TUNE && m.band == 5 && click(&m, MENU_DOWN, 0) == MENU_TUNE && m.band == 0);
    CHECK(click(&m, MENU_UP, 0) == MENU_TUNE && m.band == 5 && m.channel == 7);
    CHECK(menu_unpack(menu_pack(&m)).band == 5 && menu_unpack(menu_pack(&m)).channel == 7);
    CHECK(menu_unpack(menu_pack(&m)).state == MENU_OPEN && menu_unpack(menu_pack(&m)).item == MENU_BAND);
    CHECK(click(&m, MENU_BACK, 0) == MENU_DONE && m.state == MENU_CLOSED); /* closes the menu, no hint */
    /* In flight a short Back only says how to leave. The other buttons go on working. */
    CHECK(click(&m, MENU_BACK, 0) == MENU_DONE && m.state == MENU_HINT);
    CHECK(click(&m, MENU_BACK, 0) == MENU_DONE && m.state == MENU_HINT);
    CHECK(click(&m, MENU_DOWN, 0) == MENU_NOTHING && m.state == MENU_CLOSED && m.channel == 7);
    CHECK(click(&m, MENU_BACK, 0) == MENU_DONE && click(&m, MENU_OK, 0) == MENU_DONE && m.state == MENU_OPEN);
    CHECK(click(&m, MENU_BACK, 0) == MENU_DONE && m.state == MENU_CLOSED);
    click(&m, MENU_BACK, 1000);
    menu_time(&m, 1000 + MENU_HINT_MS - 1);
    CHECK(m.state == MENU_HINT);
    menu_time(&m, 1000 + MENU_HINT_MS);
    CHECK(m.state == MENU_CLOSED);
    click(&m, MENU_OK, 1000);
    click(&m, MENU_DOWN, 9000);
    menu_time(&m, 18000);
    CHECK(m.state == MENU_OPEN);
    menu_time(&m, 19000);
    CHECK(m.state == MENU_CLOSED);
}

/* Back held: by our clock while it is down, or by its events if they were read late. */
static void hold(void)
{
    back_t b = {0, 0, 0};
    CHECK(!back_time(&b, 90000) && !back_button(&b, 9, 0, 5000, 90000)); /* an "up" from before the view */
    CHECK(!back_button(&b, 9, 1, 5000, 90000) && !back_time(&b, 90000 + BACK_HOLD_MS - 1) && back_time(&b, 90000 + BACK_HOLD_MS));
    CHECK(!back_button(&b, 9, 2, 5900, 90900) && back_time(&b, 90000 + BACK_HOLD_MS)); /* a repeat changes nothing */
    CHECK(!back_button(&b, 8, 0, 9000, 90900) && b.code == 9); /* another button */
    CHECK(!back_button(&b, 9, 0, 5000 + BACK_HOLD_MS - 1, 99000) && !back_time(&b, 99000)); /* short, read late */
    back_button(&b, 9, 1, 5000, 90000);
    CHECK(back_button(&b, 9, 0, 5000 + BACK_HOLD_MS, 90000) && !back_time(&b, 99000));
}

/* "AUTO REC" is there only with a recorder. */
static void auto_rec(void)
{
    menu_t m = {MENU_CLOSED, MENU_CHANNEL, 4, 0, 0, 0, 0};
    int k;
    click(&m, MENU_OK, 0);
    for (k = 0; k < 7; k++) {
        click(&m, MENU_RIGHT, 0);
        CHECK(m.item != MENU_AUTO);
    }
    m = (menu_t){MENU_CLOSED, MENU_CHANNEL, 4, 0, 0, 1, 0};
    CHECK(click(&m, MENU_OK, 0) == MENU_DONE && click(&m, MENU_RIGHT, 0) == MENU_DONE && m.item == MENU_SIZE);
    CHECK(click(&m, MENU_RIGHT, 0) == MENU_DONE && m.item == MENU_AUTO && !m.auto_on);
    CHECK(click(&m, MENU_UP, 0) == MENU_RECORD && m.auto_on && m.band == 4 && m.channel == 0);
    CHECK(menu_unpack(menu_pack(&m)).auto_on && menu_unpack(menu_pack(&m)).recorder && menu_unpack(menu_pack(&m)).band == 4);
    CHECK(click(&m, MENU_UP, 0) == MENU_RECORD && !m.auto_on && click(&m, MENU_DOWN, 0) == MENU_RECORD && m.auto_on);
    CHECK(click(&m, MENU_RIGHT, 0) == MENU_DONE && m.item == MENU_BAND && click(&m, MENU_LEFT, 0) == MENU_DONE && m.item == MENU_AUTO);
    CHECK(click(&m, MENU_OK, 0) == MENU_DONE && m.state == MENU_CLOSED && m.auto_on);
    CHECK(click(&m, MENU_UP, 0) == MENU_NOTHING && m.auto_on);
}

static void show(const menu_t *m, const char *channel, int pal, int signal, int percent, int rec_on, const char *rec, FILE *out)
{
    /* Guards around the picture, to see a write outside it. */
    static uint8_t luma[(H + 2) * W], uv[(H + 2) * W];
    strip_image_t im = {luma + W, uv + W, W, H};
    strip_view_t v = {{0}, pal, signal, percent, menu_pack(m), rec_on, {0}, m->recorder && !rec_on && !rec[0]};
    int x, y, lit = 0, outside = 0, red = 0;
    snprintf(v.channel, sizeof(v.channel), "%s", channel);
    snprintf(v.rec, sizeof(v.rec), "%s", rec);
    memset(luma, 7, sizeof(luma));
    memset(uv, 7, sizeof(uv));
    strip_draw(&im, &v, LEFT);
    for (x = 0; x < W; x++)
        CHECK(luma[x] == 7 && uv[x] == 7 && luma[(H + 1) * W + x] == 7 && uv[(H / 2 + 1) * W + x] == 7);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            red += im.uv[y / 2 * W + (x | 1)] > 200;
            lit += im.luma[y * W + x] > 100;
            outside += (x < LEFT || x >= RIGHT || y < 2 || y >= H - 2) && im.luma[y * W + x];
        }
    CHECK(lit > 800 && !outside && (rec_on ? red > 150 : !red));
    if (out) {
        fwrite(im.luma, 1, W * H, out);
        fwrite(im.uv, 1, W * H / 2, out);
    }
}

/* Nothing moves when the menu opens: what is lit in flight is lit there too, but for an arrow or a selected value. */
static void places(void)
{
    static uint8_t luma[2][H * W], uv[2][H * W];
    int state, i, gone = 0, lit = 0;
    for (state = MENU_CLOSED; state <= MENU_OPEN; state++) {
        strip_image_t im = {luma[state], uv[state], W, H};
        strip_view_t v = {"R1 5658MHZ", 0, 5, 100, 0, 1, "REC 2:14", 0};
        menu_t m = {state, MENU_BAND, 4, 0, 0, 0, 0};
        v.menu = menu_pack(&m);
        strip_draw(&im, &v, LEFT);
    }
    for (i = 0; i < H * W; i++) {
        lit += luma[0][i] > 60;
        gone += luma[0][i] > 60 && luma[1][i] <= 60;
    }
    CHECK(lit > 3000 && !gone);
}

int main(int argc, char **argv)
{
    FILE *out = argc > 1 ? fopen(argv[1], "wb") : NULL;
    menu_t m = {MENU_CLOSED, MENU_CHANNEL, 4, 0, 0, 0, 0};
    int item, band;
    buttons();
    hold();
    auto_rec();
    places();
    for (item = MENU_CLOSED; item <= MENU_HINT; item++) {
        m.state = item;
        show(&m, "R1 5658MHZ", 0, 5, 100, 0, "", out);
        show(&m, "R1 5658MHZ", 0, 5, 100, 1, "REC 2:14", out);
        show(&m, "R1 5658MHZ", 0, 5, 100, 1, "REC 120:05", item == MENU_OPEN ? out : NULL);
        show(&m, "R1 5658MHZ", 0, 5, 100, 0, "ENCODER ERROR", out);
    }
    m.state = MENU_OPEN;
    for (item = 0; item < MENU_ITEMS; item++)
        for (band = 0; band < (int)FPV_NUM_BANDS; band++) {
            m.item = item;
            m.band = band;
            show(&m, "VRX", 1, item, 50, 0, "SAVED", band == item ? out : NULL);
        }
    m.state = MENU_CLOSED;
    show(&m, "VRX", 1, 0, 50, 0, "", NULL);
    m = (menu_t){MENU_CLOSED, MENU_AUTO, 4, 0, 0, 1, 1};
    for (item = MENU_CLOSED; item <= MENU_HINT; item++) {
        static const char *const words[] = {"SAVED", "NO ENCODER", "ENCODER ERROR"}; /* the longest */
        m.state = item;
        show(&m, "R1 5658MHZ", 0, 5, 100, 0, "", out);
        show(&m, "R1 5658MHZ", 0, 5, 100, 1, "REC 2:14", out);
        show(&m, "R1 5658MHZ", 0, 5, 100, 1, "REC 120:05", out);
        for (band = 0; band < 3; band++)
            show(&m, "R1 5658MHZ", 0, 5, 100, 0, words[band], out);
    }
    if (out)
        fclose(out);
    puts(failed ? "strip menu FAILED" : "strip menu passed");
    return failed;
}
