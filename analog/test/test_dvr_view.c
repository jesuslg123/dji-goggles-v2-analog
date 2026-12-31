/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The DVR in the viewer, on a PC: the viewer's own loop and its own thread for the buttons, against made-up
 * DSPs, buttons, encoder and card. The files are looked at by their boxes; test_dvr_rec checks what is in them.
 */
#define DRAW_VIEW_PART
#define DVR_PATH "build/draw-view/analog_view.dvr"
#define DVR_CARD "build/draw-view/card"
#define DVR_CARD_THERE() card_there
static int card_there = 1;
#include <sys/ioctl.h>
#define ioctl(fd, what, arg) ((void)(arg), 0)
#include "test_draw_view.c"
#include <sys/stat.h>
#undef FAIL
#define FAIL(...) do { printf("FAIL %s: ", scene); printf(__VA_ARGS__); puts(""); failed = 1; } while (0)
#define LOG "build/draw-view/analog_view.log"
#define KEYS "build/draw-view/keys" /* takes the place of /dev/input/event0 */

static int keys_fd, enc_fails, enc_open, enc_opened;
static uint32_t enc_n;
static int enc_pal;
static int e_open(void) { enc_pal = 0; enc_open++; enc_opened++; enc_n = 0; return 0; }
static int e_open_pal(void) { e_open(); enc_pal = 1; return 0; }
static void e_close(void) { enc_open--; }
static uint32_t e_head(uint8_t *to, uint32_t max)
{
    static const uint8_t h[] = {0, 0, 0, 1, 0x67, 100, 0, 50, 9, 0, 0, 0, 1, 0x68, 1, 2};
    (void)max;
    memcpy(to, h, sizeof(h));
    return sizeof(h);
}
static uint32_t e_picture(uint8_t *to, uint32_t max, int *key)
{
    (void)max;
    if (enc_fails)
        return 0;
    usleep(4000);
    *key = enc_n++ % (enc_pal ? 25 : 30) == 0;
    memset(to, 0x55, 3000);
    memcpy(to, "\0\0\0\1", 4);
    to[4] = *key ? 0x65 : 0x41;
    return 3000;
}
static const dvr_encoder_t made_up = {720, 480, e_open, e_head, e_picture, e_close};
static const dvr_encoder_t made_up_pal = {720, 576, e_open_pal, e_head, e_picture, e_close};

static void key(int code, int value, int64_t ms)
{
    struct input_event e;
    memset(&e, 0, sizeof(e));
    e.type = EV_KEY;
    e.code = (unsigned short)code;
    e.value = value;
    e.time.tv_sec = ms / 1000;
    e.time.tv_usec = (int)(ms % 1000) * 1000;
    if (write(keys_fd, &e, sizeof(e)) != sizeof(e))
        FAIL("no button");
}
static void press(int code, int held_ms)
{
    static int64_t t = 1000;
    key(code, 1, t);
    key(code, 0, t += held_ms);
    t += 1000;
}

static int logged(const char *what)
{
    char line[512];
    int n = 0;
    FILE *f = fopen(LOG, "r");
    while (f && fgets(line, sizeof(line), f))
        n += strstr(line, what) != NULL;
    if (f)
        fclose(f);
    return n;
}

static int file_height; /* as the file says */
/* Pictures and length in ms of a file, or -1. */
static int file_pictures(int number, uint32_t *ms)
{
    static uint8_t b[4 << 20];
    char path[96];
    uint32_t at, n, i, total = 0;
    int count = 0;
    snprintf(path, sizeof(path), "build/draw-view/card/DCIM/100MEDIA/ANLG%04d.mp4", number);
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    n = (uint32_t)fread(b, 1, sizeof(b), f);
    fclose(f);
    file_height = 0;
    for (at = 0; at + 40 < n && !file_height; at++)
        if (!memcmp(b + at, "avc1", 4) && b[at + 28] == 720 / 256 && b[at + 29] == 720 % 256)
            file_height = b[at + 30] << 8 | b[at + 31];
#define BE(p) ((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (p)[3])
    for (at = 0; at + 8 <= n; at += BE(b + at)) {
        if (at + BE(b + at) > n || BE(b + at) < 8)
            return -1;
        if (!memcmp(b + at + 4, "moof", 4)) {
            const uint8_t *run = b + at + 64;
            for (i = 0; i < BE(run + 12); i++, count++)
                total += BE(run + 20 + 12 * i);
        }
    }
    *ms = total / 90;
    return count;
}

/* Bright dots of the text beside the channel. */
static int text_dots(void)
{
    const uint8_t *shared = memory + (XC_DRAW_FRAMES_PHYS - XC_FEED_PHYS);
    int n = 0;
    for (int y = 16; y < 32; y++)
        for (int x = 16 + 10 * 12; x < 720; x++)
            n += shared[y * YUV_STRIDE + x] == 245;
    return n;
}

static int8_t *camera;
static pthread_t t_view, t_1, t_2, t_keys;
static void open_view(const char *name, const char *setting, const dvr_encoder_t *e)
{
    FILE *f;
    scene = name;
    unlink(LOG);
    unlink(DVR_PATH);
    if (setting && (f = fopen(DVR_PATH, "w"))) {
        fputs(setting, f);
        fclose(f);
    }
    dvr_encoder = e;
    dvr_encoder_pal = e ? &made_up_pal : NULL;
    memset(memory, 0, XC_FEED_MAP_BYTES);
    memset(&dc, 0, sizeof(dc));
    dc.push = fake_push;
    dc.mem_sync = fake_sync;
    strcpy(dc.osd_text, "ANALOG R1");
    for (int i = 0; i < NBUF; i++) {
        dc.mem[i] = (duss_hal_mem_handle_t)(uintptr_t)((unsigned)(i + 1) * 0x100000u);
        dc.va[i] = buffers[i];
        dc.fb[i].buffer = dc.mem[i];
        dc.fb[i].frame_id = (uint32_t)i;
    }
    stop_all = 0;
    g_joy_stop = 0;
    g_analog_active = 1;
    *w2(XC_DRAW_ARM) = (uint32_t)dsp2.arm;
    pthread_create(&t_2, NULL, second_dsp, NULL);
    pthread_create(&t_view, NULL, viewer, NULL);
    pthread_create(&t_1, NULL, first_dsp, camera);
    pthread_create(&t_keys, NULL, joystick_thread, NULL);
    usleep(700000); /* video is seen after half a second */
}

static void close_view(void)
{
    g_analog_active = 0;
    pthread_join(t_view, NULL);
    pthread_join(t_2, NULL);
    stop_all = 1;
    g_joy_stop = 1;
    pthread_join(t_1, NULL);
    pthread_join(t_keys, NULL);
    if (g_draw.w.dropped)
        FAIL("%u lines left out", g_draw.w.dropped);
}

static int wait_for(volatile int *what, int value, int ms)
{
    for (; ms > 0 && *what != value; ms -= 10)
        usleep(10000);
    return *what == value;
}

int main(void)
{
    uint32_t ms = 0;
    int n;

    if (system("rm -rf build/draw-view/card; mkdir -p build/draw-view/card; rm -f " KEYS " build/draw-view/analog_view.*") != 0 ||
        mkfifo(KEYS, 0600) != 0 || (keys_fd = open(KEYS, O_RDWR)) < 0)
        return perror("prepare"), 1;
    make_video(2);
    camera = video[0];
    memory = aligned_alloc(16384, XC_FEED_MAP_BYTES);
    dsp2.arm = 1;
    dsp2.start_ms = 60;

    open_view("without the setting", NULL, &made_up);
    press(0xC9, 100);
    if (!wait_for(&g_analog_active, 0, 500) || enc_opened)
        FAIL("the record button does not leave, as it did");
    close_view();

    open_view("no encoder", "", NULL);
    press(0xC9, 100);
    usleep(200000);
    if (!g_analog_active || logged("button: start: NO ENCODER") != 1 || text_dots() < 100)
        FAIL("does not say so: %d dots", text_dots());
    press(0xC9, 1600);
    if (!wait_for(&g_analog_active, 0, 500))
        FAIL("holding it does not leave");
    close_view();

    open_view("button, button", "", &made_up);
    if (text_dots())
        FAIL("text before anything was pressed");
    press(0xC9, 100);
    usleep(1000000);
    if (strncmp(dc.dvr_text, "REC 0:0", 7) || text_dots() < 100)
        FAIL("shows '%s'", dc.dvr_text);
    press(0xC9, 100);
    usleep(300000);
    if (strcmp(dc.dvr_text, "SAVED"))
        FAIL("shows '%s' at the end", dc.dvr_text);
    n = file_pictures(1, &ms);
    printf("%s: %d pictures, %u ms\n", scene, n, ms);
    if (n < 20 || n > 34 || ms < 800 || ms > 1200 || enc_open)
        FAIL("%d pictures, %u ms", n, ms);
    press(0xC8, 50);
    if (!wait_for(&g_analog_active, 0, 500))
        FAIL("Back does not leave");
    close_view();

    open_view("the video is lost", "1", &made_up); /* it ends 2 s after the start */
    press(0xC9, 100);
    usleep(3200000);
    n = file_pictures(2, &ms);
    printf("%s: %d pictures, %u ms\n", scene, n, ms);
    if (logged("video lost: stop") != 1 || n < 20 || enc_open || !g_analog_active)
        FAIL("not ended by itself");
    close_view();

    open_view("leaves while it records", "", &made_up);
    press(0xC9, 100);
    usleep(500000);
    close_view();
    usleep(200000);
    n = file_pictures(3, &ms);
    printf("%s: %d pictures, %u ms\n", scene, n, ms);
    if (n < 8 || enc_open)
        FAIL("the file is not closed");

    card_there = 0;
    open_view("no card", "", &made_up);
    press(0xC9, 100);
    usleep(300000);
    if (strcmp(dc.dvr_text, "NO SD CARD") || g_dvr.ctl.recording)
        FAIL("shows '%s'", dc.dvr_text);
    close_view();
    card_there = 1;

    scene = "a card with an unfinished file";
    dvr_encoder = &made_up;
    n = 0;
    if (truncate("build/draw-view/card/DCIM/100MEDIA/ANLG0001.mp4", 20000) != 0 ||
        close(open("build/draw-view/card/DCIM/100MEDIA/ANLG0001.rec", O_WRONLY | O_CREAT, 0644)) != 0)
        FAIL("cannot prepare");
    g_dvr.phase = DVR_WORKING;
    dvr_mend_step(&n);
    if (n || file_pictures(1, &ms) != -1)
        FAIL("mended while something is recorded");
    g_dvr.phase = DVR_IDLE;
    card_there = 0;
    dvr_mend_step(&n);
    card_there = 1;
    dvr_mend_step(&n);
    if (!n || g_dvr.phase != DVR_IDLE || access("build/draw-view/card/DCIM/100MEDIA/ANLG0001.rec", F_OK) == 0 ||
        access("build/draw-view/card/DCIM/100MEDIA/ANLG0001.mp4", F_OK) == 0) /* its only piece was cut */
        FAIL("not mended");

    enc_fails = 1;
    open_view("the encoder fails", "", &made_up);
    press(0xC9, 100);
    usleep(1100000);
    if (strcmp(dc.dvr_text, "ENCODER ERROR") || g_dvr.ctl.recording || enc_open || file_pictures(4, &ms) != -1)
        FAIL("shows '%s'", dc.dvr_text);
    close_view();
    enc_fails = 0;

    dsp2.arm = 0;
    open_view("this program draws", "", &made_up);
    press(0xC9, 100);
    usleep(300000);
    if (strcmp(dc.dvr_text, "NOT WITH THIS PICTURE") || g_dvr.ctl.recording)
        FAIL("shows '%s'", dc.dvr_text);
    close_view();

    /* PAL: 576 rows, 25 pictures/s, and the text only for a while */
    dsp2.arm = 1;
    text_ms = 700;
    enum { PART = 768000, PARTS = 60 }; /* whole parts of 0.1 s, from the videos of 2 s */
    camera = malloc((size_t)PART * PARTS);
    for (n = 0; n < PARTS; n++)
        memcpy(camera + (size_t)n * PART, video[1] + (size_t)(n % 20) * PART, PART);
    records = PARTS * 12000u;
    open_view("PAL", "", &made_up);
    usleep(1500000);
    if (rows_hit[20] < 5 || g_draw.text)
        FAIL("the first rows are not picture");
    press(0xC9, 100);
    usleep(300000);
    if (!g_draw.text || strncmp(dc.dvr_text, "REC 0:0", 7) || text_dots() < 100)
        FAIL("does not show that it records: '%s'", dc.dvr_text);
    usleep(1700000);
    if (g_draw.text || strncmp(dc.dvr_text, "REC 0:0", 7))
        FAIL("the time brings the text back");
    press(0xC9, 100);
    usleep(300000);
    if (!g_draw.text || strcmp(dc.dvr_text, "SAVED"))
        FAIL("does not show '%s'", dc.dvr_text);
    n = file_pictures(1, &ms); /* that number is free again */
    printf("%s: %d pictures, %u ms, %d rows\n", scene, n, ms, file_height);
    if (n * 1000 / (int)ms < 22 || n * 1000 / (int)ms > 28 || ms < 1700 || ms > 2400 || file_height != 576 || enc_open)
        FAIL("%d pictures, %u ms, %d rows", n, ms, file_height);
    close_view();

    /* 2 s NTSC, then PAL, while it records: one file for each */
    for (n = 0; n < PARTS; n++)
        memcpy(camera + (size_t)n * PART, video[n >= 20] + (size_t)(n % 20) * PART, PART);
    open_view("another camera", "", &made_up);
    press(0xC9, 100);
    usleep(3700000);
    press(0xC9, 100);
    usleep(300000);
    for (int k = 4; k < 6; k++) {
        n = file_pictures(k, &ms);
        printf("%s: %d pictures, %u ms, %d rows\n", scene, n, ms, file_height);
        if (n < 20 || file_height != (k == 4 ? 480 : 576))
            FAIL("file %d is not right", k);
    }
    if (file_pictures(6, &ms) != -1 || enc_open || strcmp(dc.dvr_text, "SAVED"))
        FAIL("not two files, '%s'", dc.dvr_text);
    close_view();

    puts(failed ? "FAILED" : "dvr view passed");
    return failed;
}
