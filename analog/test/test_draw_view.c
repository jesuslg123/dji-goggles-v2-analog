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
/* The viewer's thread sleeps once, as when Linux gives the core to somebody else. */
static void late_process(cvbs_decoder_t *d, const int16_t *samples, int n);
#define cvbs_decoder_process late_process
#include "analog_view_host.c"
#undef cvbs_decoder_process

#define FAIL(...) do { printf("FAIL %s: ", scene); printf(__VA_ARGS__); puts(""); failed = 1; } while (0)
#define SECONDS 2
#define REAL_PHYS 0x20000000u

int __system_property_get(const char *name, char *value) { (void)name; *value = 0; return 0; }

static uint8_t *memory; /* XC_FEED_MAP_BYTES */
static uint8_t buffers[NBUF][NV12_BYTES];
static int8_t *video[2];
static const char *scene;
static int failed, push_result;
static volatile int stop_all;
static volatile uint32_t pushes_shared, pushes_own, frozen_own;
static struct { int arm, start_ms, die_after, end_after, slow, line_us; } dsp2;
static uint32_t rows_hit[YUV_H], slots_bad, max_waiting;

static volatile uint32_t *word(uint32_t phys) { return (volatile uint32_t *)(void *)(memory + (phys - XC_FEED_PHYS)); }
static volatile uint32_t *w2(int i) { return word(XC_DRAW_WORDS_PHYS) + i; }

static duss_result_t fake_phys(duss_hal_mem_handle_t m, void **phys)
{
    *phys = (void *)(uintptr_t)(REAL_PHYS + (uint32_t)(uintptr_t)m);
    return 0;
}
static duss_result_t fake_sync(duss_hal_mem_handle_t m, uint32_t how) { (void)m; (void)how; return 0; }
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
    return strcmp(name, "duss_hal_mem_get_phys_addr") == 0 ? (void *)fake_phys : NULL;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static struct {
    int ms;             /* how long. 0: no sleep */
    uint64_t samples;   /* given to the decoder, holes too */
    double slept;       /* when it woke up. 0: not yet */
    double first, most, level; /* ms behind: at the first new line after it, the most, and longest above 5 ms */
} late;
static void late_process(cvbs_decoder_t *d, const int16_t *samples, int n)
{
    double behind;
    int hole = 1;
    late.samples += (uint64_t)n;
    behind = (double)*word(XC_FEED_PHYS + XC_FEED_COUNT_OFF) / 120.0 - (double)late.samples / 7680.0;
    for (int i = 0; i < n && hole; i += 64)
        hole = samples[i] == XC_FEED_GAP;
    if (late.slept > 0 && !hole) {
        if (late.first < 0)
            late.first = behind;
        late.most = behind > late.most ? behind : late.most;
        if (behind > 5)
            late.level = (now_s() - late.slept) * 1e3;
    }
    cvbs_decoder_process(d, samples, n);
    if (late.ms && late.slept == 0 && late.samples > 5000000u) {
        usleep((useconds_t)late.ms * 1000);
        late.slept = now_s();
    }
}

static void *first_dsp(void *arg)
{
    const int8_t *v = arg;
    xc_feed_record_t *rec = (xc_feed_record_t *)(void *)memory;
    double t0 = now_s();
    uint32_t n = 0;
    while (!stop_all) {
        uint32_t due = (uint32_t)((now_s() - t0) * 120000);
        for (; n < due && n < SECONDS * 120000u; n++) {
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
        if (s->number != done + 1 || s->sum != s->number + s->kind + s->luma + s->other + s->uv + XC_DRAW_MAGIC ||
            row < 48 || row >= 528 || s->uv != XC_DRAW_FRAMES_PHYS + (576 + row / 2) * XC_DRAW_STRIDE) {
            slots_bad++;
        } else {
            rows_hit[row]++;
            if (s->kind == XC_DRAW_LINE && s->other)
                rows_hit[row ^ 1]++;
        }
        /* 50 us per line, or line_us: wait by the clock. */
        double line = dsp2.line_us ? dsp2.line_us * 1e-6 : 50e-6;
        t0 = now_s() > t0 + line ? now_s() : t0 + line;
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
    strcpy(dc.osd_text, "ANALOG VRX");
    for (int i = 0; i < NBUF; i++) {
        dc.mem[i] = (duss_hal_mem_handle_t)(uintptr_t)((unsigned)(i + 1) * 0x100000u);
        dc.va[i] = buffers[i];
        dc.fb[i].buffer = dc.mem[i];
        dc.fb[i].frame_id = (uint32_t)i;
    }
    stop_all = 0;
    late.samples = 0;
    late.slept = late.most = late.level = 0;
    late.first = -1;
    g_analog_active = 1;
    *w2(XC_DRAW_ARM) = (uint32_t)dsp2.arm;
    pthread_create(&b, NULL, second_dsp, NULL);
    pthread_create(&c, NULL, viewer, NULL);
    pthread_create(&a, NULL, first_dsp, (void *)(uintptr_t)v);
    usleep(1700000);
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
    if (pushes_own < 5)
        FAIL("PAL is not shown");
    if (overruns_seen())
        FAIL("video was lost while the viewer took over");

    /* Linux sleeps once. Without the limit the viewer shows all of it, late; with it, it goes on with the newest. */
    static const struct { int ms, limit; } naps[] = {{10, 20}, {50, 0}, {50, 20}, {100, 0}, {100, 20}, {200, 0}, {200, 20}, {10, 5}};
    dsp2.line_us = 40; /* as measured on the goggles */
    for (i = 0; i < (int)(sizeof(naps) / sizeof(naps[0])); i++) {
        char name[32], path_text[8];
        FILE *f = fopen(LATE_PATH, "w");
        snprintf(path_text, sizeof(path_text), "%d", naps[i].limit);
        fputs(path_text, f);
        fclose(f);
        snprintf(name, sizeof(name), "%d ms late, most %d", naps[i].ms, naps[i].limit);
        late.ms = naps[i].ms;
        run(name, video[0]);
        printf("    behind at the first new line %.1f ms, level again after %.0f ms, fields left out %u\n", late.first,
               late.level, g_fm_skipped);
        if (!g_fm_cvbs.locked || pushes_own || pushes_shared != 1)
            FAIL("the picture is gone");
        if (naps[i].limit && naps[i].ms > naps[i].limit && (late.most > naps[i].limit + 3 || g_fm_skipped)) /* less than 5 as a rule, but a PC is late too */
            FAIL("still late");
        if (!naps[i].limit && (late.first < naps[i].ms * 0.8 || (naps[i].ms > 60 && late.level < naps[i].ms)) /* under 55 it leaves fields out */)
            FAIL("it was not late: this shows nothing");
    }
    unlink(LATE_PATH);
    late.ms = 0;
    puts(failed ? "FAILED" : "draw view passed");
    return failed;
}
#endif
