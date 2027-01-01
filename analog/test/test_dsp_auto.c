/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Source "auto" on a PC: the viewer's dsp_auto() starts the real view/analog_dsp.c, and both work on made-up
 * goggles, whose physical memory is a file. One thread per DSP does what the hooks and loops do with the words.
 * In each scene something else goes wrong. Afterwards all must be as before, or left alone if a DSP did not end.
 */
#define DRAW_VIEW_PART
#include "test_draw_view.c"

#define DIR "build/draw-view/"
#define E1 0x11AB1480u
#define E2 0x11FB1990u
static int memory_fd;
static struct { int no_start_1, die_1, no_start_2, no_end_2; } fault;
static volatile int stop_dsps;
static uint32_t noise_seed;

static volatile uint32_t *phys(uint32_t a)
{
    static struct { uint32_t base; uint8_t *p; } map[256];
    static int used;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    uint32_t base = a & ~16383u;
    int i;
    pthread_mutex_lock(&lock);
    for (i = 0; i < used && map[i].base != base; i++)
        ;
    if (i == used) {
        map[used].base = base;
        map[used++].p = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_SHARED, memory_fd, (off_t)base);
    }
    pthread_mutex_unlock(&lock);
    return (volatile uint32_t *)(void *)(map[i].p + (a - base));
}

/* Core #0: its handler runs all the time. The loop writes records until it is told to stop. */
static void *core_0(void *arg)
{
    (void)arg;
    while (!stop_dsps) {
        if (*phys(E1) == 0x11EFA000u && *phys(0x0BBDF148u) == 1 && !*phys(0x0BBDF14Cu) && !fault.no_start_1) {
            pthread_t t;
            *phys(0xF887BCACu) = 0x11EF2000u;
            *phys(0xF8877100u) = 77;
            stop_all = 0;
            pthread_create(&t, NULL, first_dsp, video[0]);
            double t0 = now_s();
            while (!*phys(0x0BBDF150u) && !(fault.die_1 && now_s() > t0 + 0.6))
                usleep(500);
            stop_all = 1;
            pthread_join(t, NULL);
            *phys(0xF887BCACu) = 0x2584u;
            *phys(0x0BBDF154u) = 1;
        }
        usleep(500);
    }
    return NULL;
}

/* Core #1: the hook runs only when the radio is tuned. */
static void *core_1(void *arg)
{
    (void)arg;
    while (!stop_dsps) {
        *phys(0xF900CE2Cu) += 1;
        if (access(DIR "tuned", F_OK) == 0) {
            unlink(DIR "tuned");
            if (*phys(E2) == 0x11E98000u && *w2(XC_DRAW_ARM) == 1 && !fault.no_start_2) {
                *phys(0xF907C3CCu) = 0x11E9C000u;
                *phys(0xF9033000u) = 77;
                stop_all = 0;
                dsp2.arm = 1;
                second_dsp(NULL); /* until STOP */
                if (fault.no_end_2)
                    *w2(XC_DRAW_ENDED) = 0;
                /* The return address stays as the hook wrote it until the next event: seen on the goggles. */
            } else {
                *phys(0xF907C3CCu) = 0x240Eu;
            }
        }
        usleep(500);
    }
    return NULL;
}

static uint32_t noise(uint32_t i) { return (i + noise_seed) * 2654435761u; }

static void stock(void)
{
    static const uint32_t set[][2] = {{E1, 0x39D4}, {E2, 0x62A8}, {0xF880030C, 0x7B6E0}, {0xF887BCAC, 0x2582}, {0xF900A968, 0x2F0},
                                      {0xF900030C, 0x7BE00}, {0xF907C3CC, 0x240C}, {0xF88142A0, 0x4000B},
                                      {0xF800AAD0, 0}, {0xF800AB48, 1}, {0xF800AB4C, 5}, {0xF800AD28, 2475u << 16}, {0xF800AD2C, 0x10004},
                                      {0xF800AD38, 0x90009}, {0xF800AD3C, 0x90009}};
    for (uint32_t i = 0; i < sizeof(set) / sizeof(set[0]); i++)
        *phys(set[i][0]) = set[i][1];
    for (uint32_t i = 0; i < 11056; i++)
        *phys(0xF9033000u + 4 * i) = noise(i);
    for (uint32_t i = 0; i < 1312; i++)
        *phys(0xF8877000u + 4 * i) = 0;
}
static void blank_code(void)
{
    for (uint32_t a = 0x11E50000u; a < 0x11F00000u; a += 4)
        *phys(a) = 0xFFFFFFFFu;
}

/* Everything of DJI's as before? */
static void restored(int core_1_too)
{
    uint32_t i, bad = 0;
    if (*phys(E1) != 0x39D4 || *phys(E2) != 0x62A8 || *phys(0x0BBDF148u) == 1 || *w2(XC_DRAW_ARM))
        FAIL("a handler is not put back, or a hook is armed");
    for (i = 0; i < 1312; i++)
        bad += *phys(0xF8877000u + 4 * i) != 0;
    for (i = 0; i < 11056 && core_1_too; i++)
        bad += *phys(0xF9033000u + 4 * i) != noise(i);
    if (bad)
        FAIL("%u words of the DSPs' memory are not put back", bad);
    if (!core_1_too && *phys(0xF9033000u) != 77)
        FAIL("wrote into the memory of a loop that still runs");
}

static void *user(void *arg)
{
    usleep(*(useconds_t *)arg);
    g_analog_active = 0;
    return NULL;
}

/* What the viewer asks analog_tune for, with this in the channel file. */
static void tunes(const char *channel, int beside, const char *want)
{
    char got[64] = {0};
    FILE *f = fopen(DIR "analog_view.ch", "w");
    fprintf(f, "%s\n", channel);
    fclose(f);
    unlink(DIR "tune_args");
    dc.beside = beside;
    dc.ch_mtime = 0;
    poll_channel_file(&dc);
    dc.beside = 0;
    unlink(DIR "tuned");
    f = fopen(DIR "tune_args", "r");
    if (f) {
        if (!fgets(got, sizeof(got), f))
            got[0] = 0;
        fclose(f);
    }
    got[strcspn(got, "\n")] = 0;
    printf("channel file '%s': analog_tune %s\n", channel, got);
    if (strcmp(got, want))
        FAIL("wrong tuning");
}

/* Returns what dsp_auto() returned. */
static int open_menu(const char *name, useconds_t time)
{
    pthread_t t;
    double t0 = now_s();
    int r;
    scene = name;
    noise_seed += 1000;
    stock();
    memset(memory, 0, XC_FEED_MAP_BYTES);
    slots_bad = max_waiting = pushes_shared = pushes_own = frozen_own = 0;
    memset(&g_draw, 0, sizeof(g_draw));
    g_analog_active = 1;
    pthread_create(&t, NULL, user, &time);
    r = dsp_auto(&dc);
    double took = now_s() - t0;
    pthread_join(t, NULL);
    printf("%-26s failed %d shared %u own %u slots %u done %u bad %u records %u, %.1f s\n", name, r, pushes_shared, pushes_own,
           *w2(XC_DRAW_WRITTEN), *w2(XC_DRAW_DONE), slots_bad, *word(0x0BBDF14Cu), took);
    if (slots_bad)
        FAIL("wrong slots");
    return r;
}

int main(void)
{
    pthread_t a, b;
    dsp_helper_t h;
    FILE *f;
    int i;

    make_video(1);
    memory_fd = open(DIR "memory", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (memory_fd < 0 || ftruncate(memory_fd, (off_t)1 << 32) != 0)
        return puts("no memory file"), 1;
    memory = mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, memory_fd, XC_FEED_PHYS);
    f = fopen(DIR "analog_tune", "w");
    fputs("#!/bin/sh\necho \"$*\" > " DIR "tune_args\ntouch " DIR "tuned\n", f);
    fclose(f);
    chmod(DIR "analog_tune", 0755);
    unlink(DIR "tuned");
    f = fopen(DIR "analog_view.ch", "w");
    fputs("R1\n", f);
    fclose(f);
    memset(&dc, 0, sizeof(dc));
    dc.push = fake_push;
    dc.mem_sync = fake_sync;
    for (i = 0; i < NBUF; i++) {
        dc.mem[i] = (duss_hal_mem_handle_t)(uintptr_t)((unsigned)(i + 1) * 0x100000u);
        dc.va[i] = buffers[i];
        dc.fb[i].buffer = dc.mem[i];
        dc.fb[i].frame_id = (uint32_t)i;
    }
    scene = "tuning";
    tunes("F4", 1, "F4 --offset 3");
    tunes("5923", 1, "5923 --offset -3");
    tunes("R1 0", 1, "R1 --offset 0");
    tunes("R1", 0, "R1 --offset 0");
    tunes("R1", 1, "R1 --offset 3");
    blank_code();
    stock();
    pthread_create(&a, NULL, core_0, NULL);
    pthread_create(&b, NULL, core_1, NULL);

    for (i = 0; i < 2; i++) { /* the second time the code is there already */
        if (open_menu(i ? "again" : "all works", 1800000) != 0 || pushes_shared != 1 || pushes_own || *w2(XC_DRAW_WRITTEN) < 12000)
            FAIL("not drawn by the DSP");
        restored(1);
    }
    if (*phys(0xF800AD38u) != 0x90009u || *phys(0xF800AD3Cu) != 0x90009u)
        FAIL("touched the gain without the switch");
    f = fopen(DIR "analog_view.gain", "w"); /* our own gain. The made-up level is good: it stays at 20 */
    fputs("1 0 5 0\n", f);
    fclose(f);
    if (open_menu("our gain", 1800000) != 0 || pushes_shared != 1 || *phys(0xF800AD38u) != 0x140014u || *phys(0xF800AD3Cu) != 0x140014u)
        FAIL("the gain is not 20: %08X", *phys(0xF800AD38u));
    restored(1);
    f = fopen(DIR "analog_view.gain", "w");
    fputs("1 0 2 0\n", f);
    fclose(f);
    if (open_menu("our gain, another state", 1800000) != 0 || pushes_shared != 1 || *phys(0xF800AD38u) != 0x90009u)
        FAIL("wrote in another state");
    restored(1);
    unlink(DIR "analog_view.gain");
    *phys(0x11E60000u) ^= 0x100u; /* a bit that fell over during a warm start */
    if (open_menu("a worn bit", 1000000) != 0 || pushes_shared != 1)
        FAIL("not repaired");
    restored(1);

    fault.no_start_2 = 1;
    if (open_menu("core #1 does not start", 1800000) != 0 || pushes_own < 30 || *w2(XC_DRAW_WRITTEN))
        FAIL("the viewer does not draw by itself");
    restored(1);
    fault.no_start_2 = 0;

    fault.no_start_1 = 1;
    if (open_menu("core #0 does not start", 9000000) != 1)
        FAIL("not noticed");
    restored(1);
    fault.no_start_1 = 0;

    fault.die_1 = 1;
    if (open_menu("core #0 stops", 9000000) != 1)
        FAIL("not noticed");
    restored(1);
    fault.die_1 = 0;

    fault.no_end_2 = 1;
    open_menu("core #1 does not end", 1000000);
    restored(0);
    fault.no_end_2 = 0;
    *phys(0xF907C3CCu) = 0x240Cu;

    /* A viewer that dies in the middle. */
    scene = "the viewer dies";
    stock();
    memset(memory, 0, XC_FEED_MAP_BYTES);
    if (fork() == 0) {
        i = dsp_helper_start(&h, DSP_BIN, DSP_IMAGE, LOG_PATH);
        if (system(DIR "analog_tune") == 0)
            dsp_helper_go(&h);
        usleep(300000);
        _exit(!i);
    }
    wait(&i);
    if (i)
        FAIL("the helper did not start");
    sleep(1);
    if (*word(0x0BBDF14Cu) == 0)
        FAIL("nothing ran");
    restored(1);

    /* Refused: nothing may be written. */
    static const struct { const char *name; uint32_t address, value; } refuse[] = {
        {"the code memory is in use", 0, 0}, {"another handler", E1, 0x1234}, {"core #1 is busy", 0xF900A968u, 0x300},
        {"core #0's memory is in use", 0xF8877010u, 5}, {"core #0 is busy", 0xF887BCACu, 0x1111}};
    for (uint32_t k = 0; k < sizeof(refuse) / sizeof(refuse[0]); k++) {
        scene = refuse[k].name;
        stock();
        blank_code();
        memset(memory, 0x5A, XC_FEED_MAP_BYTES);
        if (refuse[k].address)
            *phys(refuse[k].address) = refuse[k].value;
        for (i = 0; i < 6000 && !refuse[k].address; i++)
            *phys(0x11E9C000u + 4 * (uint32_t)i) = noise((uint32_t)i);
        if (dsp_helper_start(&h, DSP_BIN, DSP_IMAGE, LOG_PATH)) {
            FAIL("started all the same");
            dsp_helper_stop(&h);
        }
        if (*phys(0x11E60000u) != 0xFFFFFFFFu || *phys(0xF9033000u) != noise(0) || *w2(XC_DRAW_ARM) != 0x5A5A5A5Au ||
            (refuse[k].address != E1 && *phys(E1) != 0x39D4) || *phys(E2) != 0x62A8)
            FAIL("something was written");
        if (refuse[k].address == E1 && *phys(E1) != 0x1234)
            FAIL("another's handler was replaced");
    }

    scene = "no helper installed";
    if (dsp_helper_start(&h, DIR "nothing", DSP_IMAGE, LOG_PATH))
        FAIL("started");
    f = fopen(DIR "bad.img", "w");
    fputs("XCI1 but not really", f);
    fclose(f);
    if (dsp_helper_start(&h, DSP_BIN, DIR "bad.img", LOG_PATH))
        FAIL("a bad image");

    stop_dsps = 1;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    puts(failed ? "FAILED" : "dsp auto passed");
    return failed;
}
