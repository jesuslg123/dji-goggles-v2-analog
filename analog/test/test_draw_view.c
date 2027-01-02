/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The viewer's own loop (view/analog_view.c, vring_loop) on a PC, against made-up DSPs in real time: one thread
 * writes the records of the first XC4500, another takes the slots of the second, and a fake display notes
 * what it is given. The build replaces /blackbox/ with a folder of ours. That the slots draw the right
 * picture is checked by probe/test_xc_draw_loop.py, not here.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main
#undef CHECK
#include <dlfcn.h>
#include <unistd.h>
static int fake_tid(void) { return 1; }
static void *fake_dlsym(void *from, const char *name);
#define gettid fake_tid
#ifdef __APPLE__
#define off64_t off_t
#define pread64 pread
#endif
#define dlsym fake_dlsym
static int text_ms = 60000; /* longer than any run, but for the last */
#define DRAW_TEXT_MS text_ms
#include "analog_view_host.c"

#define FAIL(...) do { printf("FAIL %s: ", scene); printf(__VA_ARGS__); puts(""); failed = 1; } while (0)
#define SECONDS 2
#define REAL_PHYS 0x20000000u

int __system_property_get(const char *name, char *value) { (void)name; *value = 0; return 0; }

static uint8_t *memory; /* XC_FEED_MAP_BYTES */
static uint8_t buffers[NBUF][NV12_BYTES];
static int8_t *video[3];
static uint32_t run_ms = 1700, records = SECONDS * 120000u;
static const char *scene;
static int failed, push_result;
static volatile int stop_all;
static volatile uint32_t pushes_shared, pushes_own, frozen_own;
static struct { int arm, start_ms, die_after, end_after, slow; } dsp2;
static uint32_t rows_hit[YUV_H], slots_bad, max_waiting;
static uint32_t big_hit[XC_BIG_ROWS * 3 / 2], big_kinds[CVBS_BIG_SIZES];
static int big_mode, plane_x;

static volatile uint32_t *word(uint32_t phys) { return (volatile uint32_t *)(void *)(memory + (phys - XC_FEED_PHYS)); }
static volatile uint32_t *w2(int i) { return word(XC_DRAW_WORDS_PHYS) + i; }

static duss_result_t fake_phys(duss_hal_mem_handle_t m, void **phys)
{
    *phys = (void *)(uintptr_t)(REAL_PHYS + (uint32_t)(uintptr_t)m);
    return 0;
}
static duss_result_t fake_sync(duss_hal_mem_handle_t m, uint32_t how) { (void)m; (void)how; return 0; }
static duss_result_t fake_alloc(duss_hal_obj_handle_t h, duss_hal_mem_handle_t *m, uint32_t n, uint32_t a, uint32_t b, uint32_t c)
{
    (void)h; (void)n; (void)a; (void)b; (void)c;
    *m = (duss_hal_mem_handle_t)(uintptr_t)0x900000u;
    return 0;
}
static duss_result_t fake_blending(duss_disp_instance_t *d, duss_disp_plane_id_t p, struct duss_plane_blending_s *b)
{
    (void)d; (void)p;
    plane_x = b->hoffset;
    return 0;
}

/* A slot of the bigger picture: whole rows inside the picture, and the sum of all that the DSP uses. */
static int big_slot(const xc_draw_slot_t *s, uint32_t number)
{
    static const uint8_t to[8] = {2, 3, 4, 6, 7, 8, 9, 10}, mix[8] = {11, 12, 13, 14, 15, 34, 35, 36};
    const uint32_t *w = (const uint32_t *)(const void *)s;
    uint32_t sum = s->number + s->kind + XC_DRAW_MAGIC, size = s->kind - XC_DRAW_BIG, k, row;
    if (size >= CVBS_BIG_SIZES || s->number != number)
        return 0;
    for (k = 0; k < 8; k++) {
        sum += w[to[k]] + w[mix[k]];
        if (!w[to[k]])
            continue;
        row = (w[to[k]] - XC_DRAW_FRAMES_PHYS) / XC_BIG_STRIDE;
        if ((w[to[k]] - XC_DRAW_FRAMES_PHYS) % XC_BIG_STRIDE || w[mix[k]] % 16u || w[mix[k]] / 80u != (k >= 5) ||
            row < (k < 5 ? XC_BIG_TOP(size) : XC_BIG_ROWS + XC_BIG_TOP(size) / 2) ||
            row >= (k < 5 ? XC_BIG_TOP(size) + CVBS_BIG_HEIGHT(size) : XC_BIG_ROWS + (XC_BIG_TOP(size) + CVBS_BIG_HEIGHT(size)) / 2))
            return 0;
        big_hit[row]++;
    }
    big_kinds[size]++;
    return sum == s->sum;
}

static duss_result_t fake_push(duss_disp_instance_t *d, duss_disp_plane_id_t p, struct duss_frame_buffer_s *f)
{
    static uint32_t last;
    void *phys;
    (void)d; (void)p;
    duss_hal_mem_get_phys_addr(f->buffer, &phys);
    if ((uintptr_t)phys == XC_DRAW_FRAMES_PHYS) {
        pushes_shared++;
    } else {
        const uint8_t *b = buffers[f->frame_id];
        uint32_t sum = 0;
        for (int y = 100; y < 500; y++)
            for (int x = 100; x < 600; x += 7)
                sum += b[y * YUV_STRIDE + x];
        frozen_own += sum == last || sum < 400u * 70u * 20u; /* the same picture again, or black */
        last = sum;
        pushes_own++;
    }
    return push_result;
}
static void *fake_dlsym(void *from, const char *name)
{
    (void)from;
    if (strcmp(name, "duss_hal_mem_alloc") == 0)
        return (void *)fake_alloc;
    return strcmp(name, "duss_hal_mem_get_phys_addr") == 0 ? (void *)fake_phys : NULL;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void *first_dsp(void *arg)
{
    const int8_t *v = arg;
    xc_feed_record_t *rec = (xc_feed_record_t *)(void *)memory;
    double t0 = now_s();
    uint32_t n = 0;
    while (!stop_all) {
        uint32_t due = (uint32_t)((now_s() - t0) * 120000);
        for (; n < due && n < records; n++) {
            xc_feed_record_t *r = &rec[n % XC_FEED_RECORDS];
            memcpy(r->video, v + (size_t)n * 64, 64);
            r->header.ring = XC_FEED_RING_PHYS + n % XC_FEED_CHUNKS * XC_FEED_CHUNK_BYTES;
            r->header.timer = 0u - (uint32_t)((uint64_t)n * XC_FEED_PERIOD / XC_FEED_TICK);
            r->header.mark = 0;
            r->header.count = n;
            r->iq[0] = r->iq[1] = r->iq[2] = r->iq[3] = 1000;
            __sync_synchronize();
            *word(XC_FEED_PHYS + XC_FEED_COUNT_OFF) = n + 1;
        }
        usleep(200);
    }
    return NULL;
}

static void *second_dsp(void *arg)
{
    uint32_t done = 0;
    double t0 = now_s();
    (void)arg;
    if (!dsp2.arm)
        return NULL;
    usleep((useconds_t)dsp2.start_ms * 1000);
    if (*w2(XC_DRAW_ARM) != 1)  /* as the hook does */
        return NULL;
    *w2(XC_DRAW_ARM) = 2;
    while (!stop_all) {
        uint32_t written = *w2(XC_DRAW_WRITTEN);
        __sync_synchronize();
        if (written - done > max_waiting)
            max_waiting = written - done;
        if (written == done) {
            if (*w2(XC_DRAW_STOP))
                break;
            *w2(XC_DRAW_IDLE) += 1;
            usleep(20);
            continue;
        }
        if (dsp2.die_after && done >= (uint32_t)dsp2.die_after)
            return NULL;
        if (dsp2.end_after && done >= (uint32_t)dsp2.end_after)
            break;
        const xc_draw_slot_t *s = (const xc_draw_slot_t *)(const void *)(memory + (XC_DRAW_SLOTS_PHYS - XC_FEED_PHYS)) +
                                  done % XC_DRAW_SLOTS;
        uint32_t row = (s->luma - XC_DRAW_FRAMES_PHYS) / XC_DRAW_STRIDE;
        if (s->kind >= XC_DRAW_BIG) {
            slots_bad += !big_slot(s, done + 1);
        } else if (s->number != done + 1 || s->sum != s->number + s->kind + s->luma + s->other + s->uv + XC_DRAW_MAGIC ||
            row >= YUV_H || s->uv != XC_DRAW_FRAMES_PHYS + (576 + row / 2) * XC_DRAW_STRIDE) {
            slots_bad++;
        } else {
            rows_hit[row]++;
            if (s->kind == XC_DRAW_LINE && s->other)
                rows_hit[row ^ 1]++;
        }
        /* 50 us per line: wait by the clock. */
        t0 = now_s() > t0 + 50e-6 ? now_s() : t0 + 50e-6;
        while (now_s() < t0 + (dsp2.slow ? 60e-6 : 0))
            ;
        *w2(XC_DRAW_DONE) = ++done;
    }
    *w2(XC_DRAW_ENDED) = 1;
    return NULL;
}

static disp_ctx_t dc;
static void *viewer(void *arg) { (void)arg; vring_loop(memory, &dc, 1, NULL); return NULL; }

static int overruns_seen(void)
{
    char line[512];
    int seen = 0;
    FILE *f = fopen("build/draw-view/analog_view.log", "r");
    while (f && fgets(line, sizeof(line), f))
        seen |= strstr(line, "loop stopped") && !strstr(line, "overruns=0");
    if (f)
        fclose(f);
    return seen;
}

static void run(const char *name, const int8_t *v)
{
    pthread_t a, b, c;
    scene = name;
    memset(memory, 0, XC_FEED_MAP_BYTES);
    memset(rows_hit, 0, sizeof(rows_hit));
    memset(&dc, 0, sizeof(dc));
    slots_bad = max_waiting = pushes_shared = pushes_own = frozen_own = 0;
    dc.push = fake_push;
    dc.mem_sync = fake_sync;
    dc.set_blending = fake_blending;
    strcpy(dc.osd_text, "ANALOG R1 5658MHZ");
    memset(big_hit, 0, sizeof(big_hit));
    memset(big_kinds, 0, sizeof(big_kinds));
    plane_x = (FB_W - YUV_W) / 2;
    if (big_mode) {
        dc.scale = big_read(SCALE_PATH, 0);
        dc.big = big_buffer(&dc);
    }
    for (int i = 0; i < NBUF; i++) {
        dc.mem[i] = (duss_hal_mem_handle_t)(uintptr_t)((unsigned)(i + 1) * 0x100000u);
        dc.va[i] = buffers[i];
        dc.fb[i].buffer = dc.mem[i];
        dc.fb[i].frame_id = (uint32_t)i;
    }
    stop_all = 0;
    g_analog_active = 1;
    *w2(XC_DRAW_ARM) = (uint32_t)dsp2.arm;
    pthread_create(&b, NULL, second_dsp, NULL);
    pthread_create(&c, NULL, viewer, NULL);
    pthread_create(&a, NULL, first_dsp, (void *)(uintptr_t)v);
    usleep((useconds_t)run_ms * 1000);
    g_analog_active = 0;
    pthread_join(c, NULL);
    pthread_join(b, NULL);
    stop_all = 1;
    pthread_join(a, NULL);
    printf("%-22s shared %u own %u still %u slots %u bad %u most waiting %u left out %u own rows %u fields %u\n", name,
           pushes_shared, pushes_own, frozen_own, *w2(XC_DRAW_WRITTEN), slots_bad, max_waiting, g_draw.w.dropped,
           g_draw.own_rows, g_draw.fields);
    if (strstr(name, "it ") && *word(XC_FEED_PHYS + XC_FEED_COUNT_OFF) < 180000)
        FAIL("the PC is too slow for this test");
    if (slots_bad || g_draw.w.dropped)
        FAIL("wrong or lost slots");
    if (dsp2.arm && !*w2(XC_DRAW_STOP))
        FAIL("the second DSP was not told to stop");
}

static void make_video(int kinds)
{
    enum { N = SECONDS * 7680000 };
    int k, i;
    for (k = 0; k < kinds; k++) {
        video[k] = malloc(N);
        interlaced = 1;
        for (i = 0; i < N; i++)
            video[k][i] = (int8_t)(signal_at((double)i / 7680000, k == 0, 1.0) >> 8);
    }
}

static void set_scale(const char *text)
{
    FILE *f = fopen(SCALE_PATH, "w");
    fputs(text, f);
    fclose(f);
}

static void *later(void *arg)
{
    (void)arg;
    usleep(700000);
    big_step(SCALE_PATH, -10);
    big_step(SCALE_PATH, -10);
    g_menu = 0x4011u; /* the menu is opened */
    dc.rec_on = 1;    /* as the recorder will say it */
    strcpy(dc.rec_text, "REC 0:07");
    return NULL;
}

/* The bigger picture: rows that were never drawn, in a picture of this size. */
static int big_missing(int size)
{
    int y, missing = 0;
    for (y = 0; y < CVBS_BIG_HEIGHT(size); y++)
        missing += big_hit[(int)XC_BIG_TOP(size) + y] < 5 || big_hit[XC_BIG_ROWS + (XC_BIG_TOP(size) + (uint32_t)y) / 2] < 5;
    return missing;
}

static uint32_t lit(uint32_t from, uint32_t rows)
{
    const uint8_t *shared = memory + (XC_DRAW_FRAMES_PHYS - XC_FEED_PHYS) + from * XC_BIG_STRIDE;
    uint32_t n = 0, i;
    for (i = 0; i < rows * XC_BIG_STRIDE; i++)
        n += shared[i] > 128;
    return n;
}

static __attribute__((unused)) void big_scenes(void)
{
    pthread_t t;
    int k;
    big_mode = 1;
    for (k = 0; k < 2; k++) {
        set_scale("100\n");
        run(k ? "bigger, PAL" : "bigger, it draws", video[k]);
        if (pushes_shared != 1 || pushes_own || big_missing(5) || *w2(XC_DRAW_WRITTEN) < 15000 || g_draw.own_rows)
            FAIL("%d rows were not drawn", big_missing(5));
        if (lit(0, XC_BIG_STRIP) < 800 || lit(XC_BIG_STRIP, 100))
            FAIL("the text is not above the picture");
        if (strcmp(g_draw.strip.channel, "R1 5658MHZ") || g_draw.strip.pal != k || g_draw.strip.signal != 5 || g_draw.strip.percent != 100)
            FAIL("the strip shows %s, PAL %d, signal %d, %d %%", g_draw.strip.channel, g_draw.strip.pal, g_draw.strip.signal,
                 g_draw.strip.percent);
    }
    pthread_create(&t, NULL, later, NULL);
    run("bigger, two buttons", video[0]);
    pthread_join(t, NULL);
    g_menu = 0;
    if (!big_kinds[5] || big_kinds[3] < 5000 || big_missing(3) || g_draw.strip.percent != 80 || g_draw.strip.menu != 0x4011u || !g_draw.strip.rec_on || strcmp(g_draw.strip.rec, "REC 0:07") || pushes_shared != 1)
        FAIL("not another size");
    if (big_read(SCALE_PATH, 0) != 80)
        FAIL("the size is not kept");
    dsp2.die_after = 4000;
    run("bigger, it hangs", video[0]);
    if (pushes_own < 10 || plane_x != (FB_W - YUV_W) / 2)
        FAIL("the viewer did not take over in its own size");
    dsp2.die_after = 0;
    push_result = -1;
    run("bigger, refused", video[0]);
    if (*w2(XC_DRAW_WRITTEN) || plane_x != (FB_W - YUV_W) / 2)
        FAIL("slots for a frame that is not shown");
    push_result = 0;
    unlink(SCALE_PATH);
    big_step(SCALE_PATH, 10);
    if (access(SCALE_PATH, F_OK) == 0)
        FAIL("a button switched it on");
    set_scale("50");
    big_step(SCALE_PATH, -10);
    k = big_read(SCALE_PATH, 0);
    set_scale("45");
    if (k != 50 || big_read(SCALE_PATH, 0) || big_signal(2300, 15734, 1) != 5 || big_signal(0, 15734, 0) || big_signal(15734, 15734, 1) != 1)
        FAIL("wrong size or signal");
    unlink(SCALE_PATH);
    big_mode = 0;
}

#ifndef DRAW_VIEW_PART
int main(void)
{
    int i, y, missing = 0;
    make_video(2);
    memory = aligned_alloc(16384, XC_FEED_MAP_BYTES);

    run("no second DSP", video[0]);
    if (pushes_shared || pushes_own < 60 || *w2(XC_DRAW_WRITTEN))
        FAIL("not as before");
    uint32_t normal = pushes_own;

    dsp2.arm = 1;
    dsp2.start_ms = 60;
    run("it draws", video[0]);
    for (y = 48; y < 528; y++)
        missing += rows_hit[y] < 20;
    if (pushes_shared != 1 || pushes_own || missing || *w2(XC_DRAW_WRITTEN) < 15000)
        FAIL("%d rows were not drawn", missing);
    const uint8_t *shared = memory + (XC_DRAW_FRAMES_PHYS - XC_FEED_PHYS);
    for (y = 0, i = 0; y < 48 * YUV_STRIDE; y++)
        i += shared[y] != 0;
    if (i < 100 || shared[576 * YUV_STRIDE] != 128)
        FAIL("no text above the picture");

    dsp2.slow = 1;
    run("it is slower", video[0]);
    if (pushes_own)
        FAIL("given up for being slow");
    dsp2.slow = 0;

    dsp2.die_after = 4000;
    run("it hangs", video[0]);
    if (pushes_shared != 1 || pushes_own < normal / 3 || frozen_own > pushes_own / 4)
        FAIL("the viewer did not take over");
    dsp2.die_after = 0;

    dsp2.end_after = 4000;
    run("it ends", video[0]);
    if (pushes_shared != 1 || pushes_own < normal / 3 || frozen_own > pushes_own / 4)
        FAIL("the viewer did not take over");
    dsp2.end_after = 0;

    dsp2.start_ms = 900;
    run("it starts too late", video[0]);
    if (pushes_shared || pushes_own < normal / 3 || *w2(XC_DRAW_WRITTEN))
        FAIL("used all the same");
    dsp2.start_ms = 0;

    push_result = -1;
    run("the display refuses", video[0]);
    if (*w2(XC_DRAW_WRITTEN))
        FAIL("slots for a frame that is not shown");
    push_result = 0;

    run("PAL", video[1]);
    missing = 0;
    for (y = DRAW_TEXT_ROWS; y < YUV_H; y++)
        missing += rows_hit[y] < 10;
    if (pushes_shared != 1 || pushes_own || missing || g_draw.own_rows)
        FAIL("PAL: %d rows were not drawn", missing);
    if (g_draw.text != 1 || rows_hit[20] > 5)
        FAIL("PAL: the text is not kept free"); /* it has been there for less than its time */
    if (!g_fm_cvbs.color_locked)
        FAIL("PAL without colour");
    fclose(fopen(PAL_GREY_PATH, "w"));
    run("PAL in grey", video[1]);
    if (g_fm_cvbs.color_lines || pushes_own || *w2(XC_DRAW_WRITTEN) < 15000)
        FAIL("the switch for grey does not work");
    unlink(PAL_GREY_PATH);
    if (overruns_seen())
        FAIL("video was lost while the viewer took over");

    big_scenes();

    /* 0.4 s NTSC, 1.8 s PAL, then NTSC. The DSP goes on all the time. */
    enum { PART = 768000, PARTS = 42 };
    video[2] = malloc((size_t)PART * PARTS);
    for (i = 0; i < PARTS; i++) /* whole parts of 0.1 s, from the two videos of 2 s */
        memcpy(video[2] + (size_t)i * PART, video[i >= 4 && i < 22] + (size_t)(i % 20) * PART, PART);
    records = PARTS * 12000u;
    run_ms = 4000;
    run("NTSC, PAL, NTSC", video[2]);
    if (pushes_shared != 1 || pushes_own || rows_hit[570] < 5 || g_draw.w.top != DRAW_TOP || *w2(XC_DRAW_WRITTEN) < 40000)
        FAIL("the DSP does not draw all of it");
    for (y = 0, i = 0; y < 48 * YUV_STRIDE; y++)
        i += shared[y] != 0;
    if (i < 100 || i > 6000)
        FAIL("rows of PAL are left above the NTSC picture: %d", i);

    /* The PAL text gives its rows back. */
    for (i = 0; i < 2; i++)
        memcpy(video[2] + (size_t)i * 20 * PART, video[1], (size_t)20 * PART);
    run_ms = 3000;
    text_ms = 600;
    run("PAL, for longer", video[2]);
    if (g_draw.text || rows_hit[0] < 5 || rows_hit[20] < 5)
        FAIL("the first rows stay empty");
    puts(failed ? "FAILED" : "draw view passed");
    return failed;
}
#endif
