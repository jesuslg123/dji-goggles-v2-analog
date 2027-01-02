/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_view: Phase 5 low-latency NV12 double-buffered viewer for the DJI Goggles V2.
 *
 * Loaded inside dji_gls_wm150_original (via wtfos-modloader in normal operation so
 * /dev/watchdog and RCCommon stay healthy).
 *
 * Improvements over the prototype:
 *   - Right-sized NV12 ION buffers (768x576x1.5 = 663 KB instead of 4.66 MB).
 *   - Triple-buffering (rotates fb[0..2] with mem_sync + push_frame, optional return tracking via
 *     /blackbox/analog_view.cycle), driven by a dedicated present thread in /dev/analog_fm mode.
 *   - Supports live sources via /blackbox/analog_view.mailbox:
 *       * "vring:0B6E0000"  Phase 4 7.68 MB/s int8 baseband video ring -> low-latency CVBS
 *       * "dsp"             records of the XC4500 live loop (xc_feed.h), experimental. If the second
 *                           XC4500 is ready too, it draws (xc_draw.h); else this library does
 *       * "auto"            start both XC4500 with view/analog_dsp.c, then as "dsp". If that is not possible or
 *                           the records stop, as "snap"
 *       * "nv12:0B6E0000"  extended DSP mailbox (Y + UV)
 *       * "0B6E0000"        frame_mailbox_t in safe Non-Secure DDR (or "file:/path")
 *       * "snap"            ARM snapshot mosaic using Phase 3 DDC (-1.5 MHz) + IQ LPF /2
 *   - Crisp 5x7 Mini-OSD overlay + live channel switching via /blackbox/analog_view.ch
 *     (invokes /blackbox/analog_tune <ch> without restarting the viewer).
 *   - With /blackbox/analog_view.dvr the record button is for the DVR (dvr_view.h), which has no encoder yet.
 *
 * Build: view/build.sh (Android NDK, armv7, API 23). Log: /blackbox/analog_view.log
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "analog_fm_abi.h"
#include "xc_feed.h"
#include "xc_park.h"
#include "xc_draw.h"
#include "dsp_helper.h"
#include "analog_rx.h"
#include "dmi_cmd.h"
#include "fpv_channels.h"
#include "frame_mailbox.h"
#include "mini_osd.h"
#include "push_stats.h"
#include "icc_wait.h"
#include "frame_cycle.h"
#include "video_ring.h"
#include "dvr_view.h"
#include "big_view.h"
#include "strip_menu.h"

/* ---- minimal libduml_hal declarations ---- */

typedef int32_t duss_result_t;
typedef struct duss_hal_obj *duss_hal_obj_handle_t;
typedef struct duss_hal_mem_buf *duss_hal_mem_handle_t;
typedef struct duss_disp_instance duss_disp_instance_t;
typedef int8_t duss_disp_plane_id_t;

struct duss_object_s {
    int ref_count;
    void *lock;
    void (*on_released)(struct duss_object_s *);
};

struct duss_frame_plane_s {
    int32_t bytes_per_line;
    int32_t offset;
    int32_t plane_height;
    int32_t bytes_written;
};

struct __attribute__((__packed__)) duss_frame_buffer_s {
    struct duss_object_s obj;
    duss_hal_mem_handle_t buffer;
    int32_t pixel_format;
    uint32_t unknown;
    int64_t time_stamp;
    int32_t width;
    int32_t height;
    struct duss_frame_plane_s planes[4];
    int32_t plane_count;
    uint32_t frame_id;
};

struct __attribute__((__packed__)) duss_plane_blending_s {
    uint8_t is_enable;
    uint8_t glb_alpha_en;
    uint8_t pad0[2];
    int32_t glb_alpha_val;
    uint8_t blending_alg;
    int8_t order;
    uint8_t pad1[2];
    int32_t hoffset;
    int32_t voffset;
};

#define PIXFMT_RGBA8888 20002
#define PIXFMT_RGBA8888_GOGGLES_V2 20012
#define PIXFMT_YUV8_SP420 2

typedef duss_result_t (*mem_alloc_fn)(duss_hal_obj_handle_t, duss_hal_mem_handle_t *, uint32_t,
                                      uint32_t, uint32_t, uint32_t);
typedef duss_result_t (*aquire_plane_fn)(duss_disp_instance_t *, uint8_t, duss_disp_plane_id_t *);
typedef duss_result_t (*blending_fn)(duss_disp_instance_t *, duss_disp_plane_id_t,
                                     struct duss_plane_blending_s *);
typedef duss_result_t (*mem_map_fn)(duss_hal_mem_handle_t, void **);
typedef duss_result_t (*mem_sync_fn)(duss_hal_mem_handle_t, uint32_t);
typedef duss_result_t (*phys_fn)(duss_hal_mem_handle_t, void **);
typedef duss_result_t (*push_frame_fn)(duss_disp_instance_t *, duss_disp_plane_id_t,
                                       struct duss_frame_buffer_s *);
typedef duss_result_t (*release_plane_fn)(duss_disp_instance_t *, duss_disp_plane_id_t);
typedef duss_result_t (*cycle_fn)(duss_disp_instance_t *, duss_disp_plane_id_t,
                                   struct duss_frame_buffer_s *, void *);
typedef duss_result_t (*register_cycle_fn)(duss_disp_instance_t *, duss_disp_plane_id_t,
                                            cycle_fn, void *);

/* ---- settings ---- */

#define FB_W 1440
#define FB_H 810
#define FB_BYTES (FB_W * FB_H * 4) /* RGBA fallback */
#define YUV_W 720
#define YUV_H 576
#define YUV_STRIDE 768 /* 128-aligned */
#define NV12_BYTES (YUV_STRIDE * YUV_H * 3 / 2) /* 663,552 B (~648 KB) */

#define PLANE_ID 6
#define NBUF CYCLE_BUFFERS
#define VOFFSET 575
#define ANALOG_VIEW_SECONDS 45
#define IMAGE_PATH "/blackbox/analog_view.pgm"
#define MODE_PATH "/blackbox/analog_view.cfg"
#define MAILBOX_PATH "/blackbox/analog_view.mailbox"
#define CHANNEL_PATH "/blackbox/analog_view.ch"
#define CYCLE_PATH "/blackbox/analog_view.cycle"
#define START_PATH "/blackbox/analog_view.start"
#define STOP_PATH "/blackbox/analog_view.stop"
#define PAL_GREY_PATH "/blackbox/analog_view.palgrey" /* PAL without colour, to compare: see docs/pal.md */
#define OFF_PATH "/blackbox/analog_view.off" /* same as Back: leave analog mode, keep the standby */
#define TUNE_BIN "/blackbox/analog_tune"
#define DSP_BIN "/blackbox/analog_dsp"
#define DSP_IMAGE "/blackbox/analog_dsp.img"
/* The bigger picture (docs/big-picture.md): a size in %, 50 to 100. Without this file the picture is as always. */
#define SCALE_PATH "/blackbox/analog_view.scale"
#define DSP_BIG_IMAGE "/blackbox/analog_dsp_big.img"
#define LOG_PATH "/blackbox/analog_view.log"

enum { MODE_RGBA, MODE_NV12 };
enum { SRC_STATIC, SRC_MAILBOX, SRC_VRING, SRC_SNAP, SRC_DSP, SRC_PANEL, SRC_AUTO };

static void *g_hal;
static mem_alloc_fn real_mem_alloc;
static aquire_plane_fn real_aquire_plane;
static duss_hal_obj_handle_t g_ion;
static duss_disp_instance_t *g_disp;

/* Activation flag: 1 while built-in analog mode is active (Center long-press >=1s; Back exits) */
static volatile int g_analog_active = 0;
static volatile uint32_t g_menu;           /* menu_pack(): the buttons' thread writes it, the drawing one reads it */
static volatile uint32_t g_channel_writes; /* the file's time has whole seconds only: two buttons in one would be one */

#include "dji_osd.h"

typedef struct {
    duss_disp_instance_t *disp;
    duss_disp_plane_id_t plane;
    struct duss_frame_buffer_s fb[NBUF];
    duss_hal_mem_handle_t mem[NBUF];
    uint8_t *va[NBUF];
    uint8_t uv_neutral[NBUF];           /* CbCr plane already holds 128 */
    int front;
    push_stats_t pushes;
    int track_returns;
    mem_sync_fn mem_sync;
    int sync_fails;      /* consecutive mem_sync errors */
    int sync_off;        /* mem_sync kept failing: stop paying for it */
    uint32_t sync_n;     /* calls timed so far (first 64 are logged) */
    uint64_t sync_ns;
    push_frame_fn push;
    char osd_text[48];
    time_t ch_mtime;
    uint32_t ch_writes;
    int rec_on;                /* the recorder: 1 while it records, */
    char rec_text[24];         /* and its words: "REC 2:14", or "SAVED", "NO SD CARD". Empty: nothing to show */
    int rec_ready;             /* it starts by itself when video comes */
    int beside;          /* tune beside the VTX (7.68 Msps records only) */
    blending_fn set_blending;
    struct duss_plane_blending_s pb;
    int scale;           /* % of the bigger picture, or 0 */
    int big;             /* the second XC4500 has the code for it */
    struct duss_frame_buffer_s big_fb;
    duss_hal_mem_handle_t big_mem; /* never shown: the display gets the shared memory in its place */
} disp_ctx_t;

static void logf_(const char *fmt, ...)
{
    FILE *f = fopen(LOG_PATH, "a");
    va_list ap;
    if (!f)
        return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void *hal_sym(const char *name)
{
    void *p = dlsym(RTLD_NEXT, name);
    if (p)
        return p;
    if (!g_hal)
        g_hal = dlopen("/system/lib/libduml_hal.so", RTLD_NOW);
    return g_hal ? dlsym(g_hal, name) : NULL;
}

duss_result_t duss_hal_mem_alloc(duss_hal_obj_handle_t h, duss_hal_mem_handle_t *m, uint32_t size,
                                 uint32_t a, uint32_t b, uint32_t c)
{
    if (!real_mem_alloc)
        real_mem_alloc = (mem_alloc_fn)hal_sym("duss_hal_mem_alloc");
    if (!real_mem_alloc)
        return -1;
    if (!g_ion)
        g_ion = h;
    return real_mem_alloc(h, m, size, a, b, c);
}

/* The display gets the physical address of each picture. For one buffer of ours, and only during the
 * panel test and to start the drawing by the DSP, give it a frame in the memory shared with the DSPs. */
#define PANEL_PHYS 0x0B9E0000u /* after the 3 MB record ring, before 0x0BAE2000 */
static duss_hal_mem_handle_t g_panel_mem;
static int g_panel_used;

duss_result_t duss_hal_mem_get_phys_addr(duss_hal_mem_handle_t m, void **phys)
{
    static phys_fn real;
    if (!real)
        real = (phys_fn)hal_sym("duss_hal_mem_get_phys_addr");
    if (!real)
        return -1;
    duss_result_t rc = real(m, phys);
    if (rc == 0 && m && m == g_panel_mem) {
        *phys = (void *)(uintptr_t)PANEL_PHYS;
        g_panel_used = 1;
    }
    return rc;
}

/* Requests to the display processor: see icc_wait.h. Outside analog mode they pass unchanged. */
static icc_wait_t g_icc = {.lock = PTHREAD_MUTEX_INITIALIZER};

int32_t duss_hal_icc_send(void *h, uint32_t core, uint32_t phys, uint32_t bytes, uint32_t timeout)
{
    static icc_send_fn real;
    if (!real)
        real = (icc_send_fn)hal_sym("duss_hal_icc_send");
    return real ? icc_send(&g_icc, real, gettid(), h, core, phys, bytes, timeout) : -1;
}

int32_t duss_hal_icc_peek(void *h, uint32_t *phys, uint32_t *bytes, uint16_t *flags, uint32_t timeout)
{
    static icc_peek_fn real;
    static icc_receive_fn receive;
    if (!receive)
        receive = (icc_receive_fn)hal_sym("duss_hal_icc_receive");
    if (!real)
        real = (icc_peek_fn)hal_sym("duss_hal_icc_peek");
    if (!real)
        return -1;
    return icc_peek(&g_icc, real, receive, gettid(), g_analog_active && receive, h, phys, bytes, flags, timeout);
}

static void icc_log(void)
{
    pthread_mutex_lock(&g_icc.lock);
    logf_("analog_view: display answers: waited longer=%u longest=%u ms removed=%u gave up: none=%u other=%u full=%d",
          g_icc.longer, g_icc.longest, g_icc.removed, g_icc.gave_up_empty, g_icc.gave_up_other, g_icc.full);
    g_icc.longer = g_icc.longest = g_icc.removed = g_icc.gave_up_empty = g_icc.gave_up_other = 0;
    pthread_mutex_unlock(&g_icc.lock);
}

duss_result_t duss_hal_display_aquire_plane(duss_disp_instance_t *disp, uint8_t type,
                                            duss_disp_plane_id_t *plane_id)
{
    if (!real_aquire_plane)
        real_aquire_plane = (aquire_plane_fn)hal_sym("duss_hal_display_aquire_plane");
    if (!real_aquire_plane)
        return -1;
    if (!g_disp && plane_id && *plane_id == 5)
        g_disp = disp;
    return real_aquire_plane(disp, type, plane_id);
}

/* ---- channel hot-switch watcher (/blackbox/analog_view.ch) ---- */

static int poll_channel_file(disp_ctx_t *dc)
{
    struct stat st;
    FILE *f;
    char ch[16] = {0};
    char off[16] = {0}; /* optional 2nd token: LO offset in MHz for analog_tune */
    uint16_t mhz;

    uint32_t writes = g_channel_writes;
    if (stat(CHANNEL_PATH, &st) != 0 || (st.st_mtime == dc->ch_mtime && writes == dc->ch_writes))
        return 0;
    dc->ch_mtime = st.st_mtime;
    dc->ch_writes = writes;

    f = fopen(CHANNEL_PATH, "r");
    if (!f)
        return 0;
    if (fscanf(f, "%15s %15s", ch, off) < 1) {
        fclose(f);
        return 0;
    }
    fclose(f);

    mhz = fpv_channel_to_mhz(ch);
    if (mhz == 0)
        mhz = (uint16_t)atoi(ch);
    if (mhz >= 5270 && mhz <= 5924) {
        snprintf(dc->osd_text, sizeof(dc->osd_text), "ANALOG %s %uMHZ", ch, (unsigned)mhz);
        if (!off[0])
            snprintf(off, sizeof(off), "%d", dc->beside ? fpv_side_offset(mhz, DMI_RF_MAX_MHZ) : 0);
        logf_("analog_view: tuning channel %s (%u MHz) LO offset %s MHz", ch, (unsigned)mhz, off);
        if (access(TUNE_BIN, X_OK) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
                execl(TUNE_BIN, TUNE_BIN, ch, "--offset", off, (char *)NULL);
                _exit(127);
            } else if (pid > 0) {
                waitpid(pid, NULL, 0);
            }
        }
        return 1;
    }
    return 0;
}

/* ---- NV12 triple-buffered presenter (Y + interleaved CbCr) ---- */

/* The HAL rejects NULL callbacks and may retain the registration after
 * release_plane. Keep the cookie and descriptors alive for process lifetime. */
static frame_cycle_t cycles = {.lock = PTHREAD_MUTEX_INITIALIZER};

static uint64_t cycle_now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        return 0;
    return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

static duss_result_t frame_returned(duss_disp_instance_t *disp, duss_disp_plane_id_t plane,
                                    struct duss_frame_buffer_s *frame, void *cookie)
{
    if (cookie == &cycles && frame)
        cycle_finish(&cycles, frame, disp, plane, cycle_now(), 0);
    return 0;
}

static void log_cycles(void)
{
    cycle_stats_t s = cycle_stats(&cycles);
    logf_("analog_view: returns=%u pending=%u busy_drops=%u mean_return_us=%llu max_return_us=%llu",
          s.returned, s.pending, s.busy,
          (unsigned long long)(s.returned ? s.total_ns / s.returned / 1000 : 0),
          (unsigned long long)(s.max_ns / 1000));
}

static duss_result_t push_frame_timed(disp_ctx_t *dc, struct duss_frame_buffer_s *fb)
{
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    duss_result_t rc = dc->push(dc->disp, dc->plane, fb);
    clock_gettime(CLOCK_MONOTONIC, &b);
    push_time(&dc->pushes, rc, (uint32_t)((b.tv_sec - a.tv_sec) * 1000000L + (b.tv_nsec - a.tv_nsec) / 1000));
    return rc;
}
static duss_result_t push_timed(disp_ctx_t *dc, int i) { return push_frame_timed(dc, &dc->fb[i]); }

/* What the display is told of a picture of ours. */
static void describe_nv12(struct duss_frame_buffer_s *fb, duss_hal_mem_handle_t mem, int id, int width, int rows, int stride)
{
    memset(fb, 0, sizeof(*fb));
    fb->buffer = mem;
    fb->frame_id = (uint32_t)id;
    fb->pixel_format = PIXFMT_YUV8_SP420;
    fb->width = width;
    fb->height = rows;
    fb->planes[0].bytes_per_line = stride;
    fb->planes[0].plane_height = rows;
    fb->planes[0].bytes_written = stride * rows;
    fb->planes[1].bytes_per_line = stride;
    fb->planes[1].offset = stride * rows;
    fb->planes[1].plane_height = rows / 2;
    fb->planes[1].bytes_written = stride * rows / 2;
    fb->plane_count = 2;
}

/* The text above the picture: the channel, and what the DVR says. */
#define OSD_CHARS 80
static const char *osd_line(const disp_ctx_t *dc, char line[OSD_CHARS])
{
    snprintf(line, OSD_CHARS, "%s%s%s", dc->osd_text, dc->rec_text[0] ? "  " : "", dc->rec_text);
    return line;
}

static void present_nv12(disp_ctx_t *dc, const uint8_t *luma, const uint8_t *uv, int w, int h)
{
    int back = dc->track_returns ? cycle_choose(&cycles, dc->front) : (dc->front + 1) % NBUF;
    if (back < 0) {
        if (cycle_stats(&cycles).busy == 1)
            logf_("analog_view: all display buffers pending, dropping field");
        return;
    }
    uint8_t *dst = dc->va[back];
    uint8_t *dst_uv = dst + (size_t)YUV_STRIDE * YUV_H;
    int y, copy_w = w < YUV_W ? w : YUV_W;
    int copy_h = (h < YUV_H ? h : YUV_H) & ~1;
    int y_off = ((YUV_H - copy_h) / 2) & ~1;
    int uv_off = y_off / 2, uv_h = copy_h / 2;

    if (y_off > 0) {
        memset(dst, 0, (size_t)y_off * YUV_STRIDE);
        memset(dst + (size_t)(y_off + copy_h) * YUV_STRIDE, 0,
               (size_t)(YUV_H - y_off - copy_h) * YUV_STRIDE);
    }
    for (y = 0; y < copy_h; y++)
        memcpy(dst + (size_t)(y + y_off) * YUV_STRIDE, luma + (size_t)y * (size_t)w, (size_t)copy_w);

    if (uv) {
        if (uv_off > 0) {
            memset(dst_uv, 128, (size_t)uv_off * YUV_STRIDE);
            memset(dst_uv + (size_t)(uv_off + uv_h) * YUV_STRIDE, 128,
                   (size_t)(YUV_H / 2 - uv_off - uv_h) * YUV_STRIDE);
        }
        for (y = 0; y < uv_h; y++)
            memcpy(dst_uv + (size_t)(y + uv_off) * YUV_STRIDE, uv + (size_t)y * (size_t)w,
                   (size_t)(copy_w & ~1));
    } else if (!dc->uv_neutral[back]) {
        memset(dst_uv, 128, (size_t)YUV_STRIDE * (YUV_H / 2));
    }
    dc->uv_neutral[back] = (uint8_t)(uv == NULL);

    if (dc->osd_text[0]) {
        char line[OSD_CHARS];
        int box_w = ((int)strlen(osd_line(dc, line)) * 12 + 24) & ~1;
        if (box_w > YUV_W)
            box_w = YUV_W;
        mini_osd_draw(dst, YUV_STRIDE, YUV_W, YUV_H, 16, 16, 2, line);
        for (y = 6; y < 17; y++)
            memset(dst_uv + (size_t)y * YUV_STRIDE + 12, 128, (size_t)(box_w - 12));
    }

    if (!dc->sync_off) {
        /*
         * Another project reports that duss_hal_mem_sync fails on this firmware (ion_custom_sync -1)
         * and costs ~1.7 ms per push for nothing [I]. Keep calling it while it succeeds; after 8
         * failures in a row stop, since a failing sync was not flushing anyway. Log the cost once.
         */
        struct timespec a, b;
        duss_result_t r;
        clock_gettime(CLOCK_MONOTONIC, &a);
        r = dc->mem_sync(dc->mem[back], 1);
        clock_gettime(CLOCK_MONOTONIC, &b);
        if (dc->sync_n < 64) {
            dc->sync_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000L + (b.tv_nsec - a.tv_nsec));
            if (++dc->sync_n == 64)
                logf_("analog_view: mem_sync mean %u us over 64 pushes (last rc=%d)",
                      (unsigned)(dc->sync_ns / 64000u), (int)r);
        }
        dc->sync_fails = r != 0 ? dc->sync_fails + 1 : 0;
        if (dc->sync_fails >= 8) {
            dc->sync_off = 1;
            logf_("analog_view: mem_sync failed 8 times in a row (rc=%d): skipping it from now on", (int)r);
        }
    }
    if (dc->track_returns)
        cycle_submit(&cycles, back, &dc->fb[back], dc->disp, dc->plane, cycle_now());
    duss_result_t rc = push_timed(dc, back);
    if (rc && dc->track_returns)
        cycle_finish(&cycles, &dc->fb[back], dc->disp, dc->plane, 0, 1);
    push_record(&dc->pushes, rc);
    if (rc && push_failed(&dc->pushes) == 1)
        logf_("analog_view: first push failure plane=%d frame=%d rc=%d", dc->plane, back, (int)rc);
    /* Preserve buffer rotation independently of submission telemetry. */
    dc->front = back;
}

/* ---- static / fallback helpers ---- */

static uint8_t *read_pgm(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    char magic[3] = {0};
    int maxv = 0;
    uint8_t *buf;
    if (!f)
        return NULL;
    if (fscanf(f, "%2s %d %d %d", magic, w, h, &maxv) != 4 || strcmp(magic, "P5") || maxv != 255 ||
        *w <= 0 || *h <= 0 || *w > 4096 || *h > 4096) {
        fclose(f);
        return NULL;
    }
    fgetc(f);
    buf = malloc((size_t)*w * (size_t)*h);
    if (buf && fread(buf, 1, (size_t)*w * (size_t)*h, f) != (size_t)*w * (size_t)*h) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

static uint8_t *make_pattern(int *w, int *h)
{
    uint8_t *img = malloc(YUV_W * YUV_H);
    int x, y;
    if (!img)
        return NULL;
    for (y = 0; y < YUV_H; y++)
        for (x = 0; x < YUV_W; x++)
            img[y * YUV_W + x] =
                y < 288 ? (uint8_t)(x / 90 * 255 / 7) : ((x / 40 + y / 40) & 1) ? 255 : 0;
    *w = YUV_W;
    *h = YUV_H;
    return img;
}

static int read_mode(void)
{
    char s[16] = {0};
    FILE *f = fopen(MODE_PATH, "r");
    if (f) {
        if (fscanf(f, "%15s", s) != 1)
            s[0] = 0;
        fclose(f);
    }
    return strcmp(s, "rgba") == 0 ? MODE_RGBA : MODE_NV12;
}

/* ---- source selection ---- */

static void *map_records(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    void *p = fd < 0 ? MAP_FAILED : mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)XC_FEED_PHYS);
    if (fd >= 0)
        close(fd);
    return p == MAP_FAILED ? NULL : p;
}

static int open_source(void **out_map, size_t *out_len)
{
    char s[256] = {0};
    FILE *f = fopen(MAILBOX_PATH, "r");
    int fd;
    void *p;

    *out_map = NULL;
    *out_len = 0;
    if (!f)
        return SRC_STATIC;
    if (fscanf(f, "%255s", s) != 1)
        s[0] = 0;
    fclose(f);

    if (!strcmp(s, "snap"))
        return SRC_SNAP;
    if (!strcmp(s, "panel"))
        return SRC_PANEL;
    if (!strcmp(s, "auto"))
        return SRC_AUTO;

    if (!strcmp(s, "dsp")) {
        /* Records and the DSP's mailbox words, all in Non-Secure DDR. */
        p = map_records();
        if (!p)
            return SRC_STATIC;
        *out_map = p;
        *out_len = XC_FEED_MAP_BYTES;
        logf_("analog_view: mapped the DSP record ring");
        return SRC_DSP;
    }

    if (!strncmp(s, "vring:", 6)) {
        unsigned long base = strtoul(s + 6, NULL, 16);
        if (base < VRING_DEFAULT_PHYS_ADDR || base > VRING_DDR_END - VRING_TOTAL_BYTES || (base & 0xfffu)) {
            logf_("analog_view: vring address %s refused (must lie in 0x0B6E0000..0x0BBDA000)", s);
            return SRC_STATIC;
        }
        fd = open("/dev/mem", O_RDONLY | O_SYNC);
        if (fd < 0)
            return SRC_STATIC;
        p = mmap(NULL, VRING_TOTAL_BYTES, PROT_READ, MAP_SHARED, fd, (off_t)base);
        close(fd);
        if (p == MAP_FAILED)
            return SRC_STATIC;
        *out_map = p;
        *out_len = VRING_TOTAL_BYTES;
        logf_("analog_view: mapped video_ring at %s", s);
        return SRC_VRING;
    }

    if (!strncmp(s, "file:", 5)) {
        fd = open(s + 5, O_RDONLY);
        if (fd < 0)
            return SRC_STATIC;
        p = mmap(NULL, FM_TOTAL_BYTES, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED)
            return SRC_STATIC;
        *out_map = p;
        *out_len = FM_TOTAL_BYTES;
        return SRC_MAILBOX;
    }

    {
        int extended = !strcmp(s, "nv12:0B6E0000");
        size_t bytes = extended ? FM_NV12_BYTES : FM_TOTAL_BYTES;
        unsigned long base = extended ? 0x0B6E0000ul : strtoul(s, NULL, 16);
        if (base < VRING_DEFAULT_PHYS_ADDR || base > VRING_DDR_END - bytes || (base & 0xfffu)) {
            logf_("analog_view: mailbox %s refused (use 0x0B6E0000)", s);
            return SRC_STATIC;
        }
        fd = open("/dev/mem", O_RDONLY | O_SYNC);
        if (fd < 0)
            return SRC_STATIC;
        p = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, (off_t)base);
        close(fd);
        if (p == MAP_FAILED)
            return SRC_STATIC;
        *out_map = p;
        *out_len = bytes;
        return SRC_MAILBOX;
    }
}

/* ---- live loops (all double-buffered) ---- */

/* Show a frame that lives in the memory shared with the DSPs. Linux draws it once and pushes it
 * once; what changes on the screen after that was written by somebody else. */
static void panel_loop(disp_ctx_t *dc)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    void *map = fd < 0 ? MAP_FAILED : mmap(NULL, NV12_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)PANEL_PHYS);
    uint32_t *image = malloc(NV12_BYTES);
    if (fd >= 0)
        close(fd);
    if (map == MAP_FAILED || !image) {
        logf_("analog_view: panel: no memory");
    } else {
        uint8_t *y = (uint8_t *)image;
        memset(y, 40, (size_t)YUV_STRIDE * YUV_H);
        memset(y + (size_t)YUV_STRIDE * YUV_H, 128, (size_t)YUV_STRIDE * YUV_H / 2);
        mini_osd_draw(y, YUV_STRIDE, YUV_W, YUV_H, 16, 16, 2, "SHARED MEMORY");
        for (size_t i = 0; i < NV12_BYTES / 4; i++) /* plain words: the mapping is not cached */
            ((volatile uint32_t *)map)[i] = image[i];
        __sync_synchronize();
        g_panel_used = 0;
        g_panel_mem = dc->mem[0];
        duss_result_t rc = push_timed(dc, 0);
        g_panel_mem = NULL;
        push_record(&dc->pushes, rc);
        logf_("analog_view: panel: push rc=%d shared=%d", (int)rc, g_panel_used);
        while (rc == 0 && g_panel_used && g_analog_active && access(STOP_PATH, F_OK) != 0)
            usleep(100000);
    }
    g_analog_active = 0;
    free(image);
    if (map != MAP_FAILED)
        munmap(map, NV12_BYTES);
}

static void mailbox_loop(const uint8_t *box, size_t bytes, disp_ctx_t *dc)
{
    static uint8_t tmp[FM_WIDTH * FM_HEIGHT], uv[FM_UV_BYTES];
    uint32_t seq = 0, frames = 0;
    int ms = 0;

    while (g_analog_active && access(STOP_PATH, F_OK) != 0) {
        int rows, color;
        if (fm_valid(box) && fm_read_planes(box, bytes, tmp, uv, &seq, &rows, &color)) {
            present_nv12(dc, tmp, color ? uv : NULL, FM_WIDTH, rows);
            frames++;
        } else {
            usleep(4000);
            ms += 4;
        }
        if (ms >= 500) {
            poll_channel_file(dc);
            ms = 0;
        }
    }
    logf_("analog_view: mailbox loop stopped after %u attempts", frames);
}

/* vring_loop is implemented below using the 2-thread triple-buffered field_handoff_t pipeline. */
static int vring_loop(void *ring_map, disp_ctx_t *dc, int dsp, const dsp_helper_t *helper);

/* Snapshot mode: 2-thread ping-pong reader/NEON-decoder, single large pread64, zero usleep */
#define SNAP_BASE 0xFAD40000u
#define SNAP_IQ_OFF 0x36780u
#define SNAP_BYTES (0x80000u - SNAP_IQ_OFF)

static analog_rx_t snap_rx;
static uint8_t snap_buf[2][SNAP_BYTES];
static uint8_t snap_canvas[YUV_W * YUV_H];

typedef struct {
    int fd;
    int is_fast_dev; /* 1 = /dev/analog_iq (offset 0..SNAP_BYTES), 0 = /dev/fmem */
    volatile int stop;
    pthread_mutex_t mtx;
    pthread_cond_t cond;
    int ready_idx; /* -1 = none, 0 or 1 = buffer ready for decoder */
    int busy_idx;  /* buffer currently being decoded (-1 = none) */
} snap_pipe_t;

static int snap_read_fast(int fd, int is_fast_dev, uint8_t *dst)
{
    uint32_t off = 0;
    off64_t base = is_fast_dev ? 0 : ((off64_t)SNAP_BASE + SNAP_IQ_OFF);
    while (off < SNAP_BYTES) {
        ssize_t r = pread64(fd, dst + off, SNAP_BYTES - off, base + off);
        if (r <= 0)
            return -1;
        off += (uint32_t)r;
    }
    return 0;
}

static void *snap_reader_thread(void *arg)
{
    snap_pipe_t *p = (snap_pipe_t *)arg;
    int cur = 0;
    while (!p->stop) {
        if (snap_read_fast(p->fd, p->is_fast_dev, snap_buf[cur]) != 0) {
            usleep(5000);
            continue;
        }
        pthread_mutex_lock(&p->mtx);
        p->ready_idx = cur;
        /* Pick the buffer not currently held by the decoder */
        cur = (p->busy_idx == 0) ? 1 : (p->busy_idx == 1) ? 0 : (cur ^ 1);
        pthread_cond_signal(&p->cond);
        pthread_mutex_unlock(&p->mtx);
    }
    pthread_mutex_lock(&p->mtx);
    pthread_cond_signal(&p->cond);
    pthread_mutex_unlock(&p->mtx);
    return NULL;
}

static int snap_decode_buf(const uint8_t *buf)
{
    analog_rx_config_t cfg;
    int n = (int)(SNAP_BYTES / 4u), k, forced = 0;
    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC;
    cfg.ddc_shift_hz = -1500000;
    cfg.iq_decim = 2;
    cfg.decim = 1;
    cfg.auto_polarity = 0;
    if (analog_rx_init(&snap_rx, &cfg) != 0)
        return 0;
    for (k = 0; k < n; k += 2048) {
        int m = n - k < 2048 ? n - k : 2048;
        analog_rx_process(&snap_rx, (const int16_t *)(buf + (size_t)k * 4), m);
        if (snap_rx.cvbs.locked && snap_rx.cvbs.field == 0 && !forced) {
            snap_rx.cvbs.field = 1;
            snap_rx.cvbs.first_k[0] = 0;
            snap_rx.cvbs.cur_k = 0;
            forced = 1;
        }
    }
    return snap_rx.cvbs.locked ? (int)snap_rx.cvbs.lines_rendered : 0;
}

/*
 * Continuous PAL/NTSC stream via /dev/analog_fm.
 *
 * The kernel module keeps a 64 ms FM ring filled by its own kthread, so this side never loses
 * samples while decoding or presenting. Two threads:
 *   - decode (this thread): small continuous reads -> CVBS decoder (state never reset between
 *     reads) -> each finished field is "bobbed" (its rows line-doubled) into a triple-buffered
 *     hand-off slot. Never blocks on the display.
 *   - present: waits for the newest field (latest wins), copies it into the next ION buffer,
 *     optional VSYNC wait, push. Display stalls can no longer stall the decoder.
 * PAL/NTSC is auto-detected from field validity (bad_fields vs fields) and switched on the fly.
 */
#define FM_DEV_PATH            ANALOG_FM_DEV_PATH /* sentinels in analog_fm_abi.h */
#define FM_READ_MS             4u
#define FM_DEFAULT_FS_HZ       5120000u     /* fallback for older kmod without INFO_OFFSET */
#define FM_MAX_FS_HZ           15360000u
#define FM_MAX_READ_SAMPS      (FM_MAX_FS_HZ / 1000u * FM_READ_MS)
#define FM_STATS_PATH          "/blackbox/analog_view.stats"

typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t cond;
    uint8_t img[3][CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    uint8_t uv[3][CVBS_OUT_WIDTH * (CVBS_OUT_MAX_HEIGHT / 2)];
    int h[3];
    uint8_t has_uv[3];                  /* 0 = black and white field */
    int w_idx, ready_idx, r_idx; /* writer / newest ready / presenter-owned */
    int fresh;                   /* ready_idx holds a field not presented yet */
    volatile int stop;
    disp_ctx_t *dc;
    /* stats */
    uint32_t published, dropped;
} field_handoff_t;

static int16_t g_fm_chunk[FM_MAX_READ_SAMPS];
static uint32_t g_fm_fs_hz = 10240000u;
static cvbs_decoder_t g_fm_cvbs;
static field_handoff_t g_ho;
static uint32_t g_fm_lines_at_field;
static uint32_t g_fm_votes_pal, g_fm_votes_ntsc; /* field period votes, per second */

static void handoff_publish(field_handoff_t *ho, int h)
{
    int t;
    pthread_mutex_lock(&ho->mtx);
    ho->h[ho->w_idx] = h;
    if (ho->fresh)
        ho->dropped++; /* presenter did not take the previous one: latest wins */
    t = ho->ready_idx;
    ho->ready_idx = ho->w_idx;
    ho->w_idx = t;
    ho->fresh = 1;
    ho->published++;
    pthread_cond_signal(&ho->cond);
    pthread_mutex_unlock(&ho->mtx);
}

/*
 * Backlog detector for load shedding. The kernel stream tracks wall time (radio pauses are filled
 * with gap samples), so (elapsed time - time worth of samples read) growing above its floor is how
 * far behind we are. Above FM_LAG_ON_MS we stop rendering until back under FM_LAG_OFF_MS, well
 * before the 64 ms kernel ring laps us (which drops samples and makes the picture jump). A step
 * above FM_LAG_LOST_MS means samples were already dropped: take it as the new floor.
 */
#define FM_LAG_ON_MS    20.0
#define FM_LAG_OFF_MS    8.0
#define FM_LAG_LOST_MS  55.0
#define FM_MAX_SKIP        2   /* never drop more fields in a row: the picture must keep moving */
static int g_fm_skip_run;
static int g_fm_behind;
static uint32_t g_fm_skipped, g_fm_lost;

static void fm_update_backlog(const struct timespec *t0, const struct timespec *now, uint64_t bytes)
{
    static double floor_ms;
    static uint64_t prev_bytes;
    double lag = (double)(now->tv_sec - t0->tv_sec) * 1e3 + (double)(now->tv_nsec - t0->tv_nsec) / 1e6 -
                 (double)(bytes / 2) * 1e3 / (double)g_fm_fs_hz;

    if (bytes < prev_bytes || prev_bytes == 0)
        floor_ms = lag; /* new stream */
    prev_bytes = bytes;
    if (lag - floor_ms > FM_LAG_LOST_MS) {
        floor_ms = lag;
        g_fm_lost++;
    } else if (lag < floor_ms) {
        floor_ms = lag;
    } else {
        floor_ms += 0.001; /* follow clock skew, ~0.25 ms/s */
    }
    if (lag - floor_ms > FM_LAG_ON_MS)
        g_fm_behind = 1;
    else if (lag - floor_ms < FM_LAG_OFF_MS)
        g_fm_behind = 0;
}

/* ---- the picture drawn by the second XC4500 ----
 *
 * One frame in shared memory, pushed once. The display reads it again and again, so each line shows
 * as soon as the DSP has drawn it: no copy, no push per field. The fields of the video fill every other row
 * of the same frame, as the decoder's own frame does. A fault hands the drawing back to this library until
 * the viewer is started again. */
#define DRAW_TOP ((YUV_H - 480) / 2) /* NTSC. PAL fills the frame: 0 */
/* PAL leaves no room for the text. It stands on black in place of the first rows, this long. Even. */
#define DRAW_TEXT_ROWS 36
#ifndef DRAW_TEXT_MS
#define DRAW_TEXT_MS 5000
#endif
/* Two looks without progress end it: 100 ms, while the records hold 137 ms. */
#define DRAW_CHECK_MS 50
#define DRAW_REST_US 500u /* 8 lines: the most this adds to the delay, apart from late wake-ups */
_Static_assert(YUV_STRIDE == XC_DRAW_STRIDE && YUV_H == XC_DRAW_ROWS && PANEL_PHYS == XC_DRAW_FRAMES_PHYS &&
               DRAW_TOP % 2 == 0, "the DSP draws in another frame");
_Static_assert(XC_DRAW_WORDS_PHYS + 64u <= XC_FEED_PHYS + XC_FEED_MAP_BYTES, "outside the mapping");

static struct {
    int on;
    int big;                   /* the bigger picture, in a frame of its own size */
    int pal, signal;           /* for the text above it, */
    uint32_t without;          /* and the decoder's count of lines without sync, at the last look */
    strip_view_t strip;        /* what the strip shows */
    xc_draw_writer_t w;
    volatile uint32_t *words;
    const volatile uint32_t *times;
    volatile uint8_t *frame;
    uint32_t fields, own_rows;
    int text;                  /* 1: PAL, and the text is on the first rows */
    int after_text;            /* the next line has no line before it to take the mean with */
    struct timespec t_text;
} g_draw;

/* The shared memory is not cached: write whole vectors. bytes: a multiple of 16. */
static void draw_copy(volatile uint8_t *to, const uint8_t *from, size_t bytes)
{
    for (size_t i = 0; i < bytes; i += 16)
        vst1q_u8((uint8_t *)(uintptr_t)(to + i), vld1q_u8(from + i));
}

static void on_draw_job(const cvbs_line_job_t *job, const int16_t *sample, void *user)
{
    (void)user;
    if (g_draw.text && job->row < DRAW_TEXT_ROWS) {
        g_draw.after_text = 1;
        return;
    }
    if (g_draw.after_text && !(job->flags & CVBS_JOB_COPY)) {
        cvbs_line_job_t first = *job;
        first.flags &= (uint16_t)~CVBS_JOB_COMB;
        g_draw.after_text = 0;
        xc_draw_put(&g_draw.w, &first, sample, cvbs_sine_q14());
        return;
    }
    xc_draw_put(&g_draw.w, job, sample, cvbs_sine_q14());
}

/* A line too weak for the DSP's code: the decoder drew it. */
static void on_draw_line(int row, const uint8_t *luma, int width, void *user)
{
    int y = row + (int)g_draw.w.top;
    (void)user;
    if (g_draw.big) {
        g_draw.own_rows++; /* left out: what was there stays */
        return;
    }
    if (y >= YUV_H || width != CVBS_OUT_WIDTH || (g_draw.text && row < DRAW_TEXT_ROWS))
        return;
    draw_copy(g_draw.frame + (size_t)y * YUV_STRIDE, luma, CVBS_OUT_WIDTH);
    draw_copy(g_draw.frame + (size_t)(YUV_H + y / 2) * YUV_STRIDE,
              &g_fm_cvbs.frame_uv[(size_t)(row / 2) * CVBS_OUT_WIDTH], CVBS_OUT_WIDTH);
    g_draw.own_rows++;
}

/* Place of the plane on the panel, for the picture as always or for the bigger one. */
static void place_plane(disp_ctx_t *dc, int big)
{
    dc->pb.hoffset = big ? (FB_W - (int)XC_BIG_STRIDE) / 2 : (FB_W - YUV_W) / 2;
    dc->pb.voffset = VOFFSET + (big ? (FB_H - (int)XC_BIG_ROWS) / 2 : (FB_H - YUV_H) / 2);
    if (dc->set_blending)
        dc->set_blending(dc->disp, dc->plane, &dc->pb);
}

static void big_fill(uint32_t from, uint32_t rows, uint8_t value)
{
    uint8x16_t v = vdupq_n_u8(value);
    volatile uint8_t *to = g_draw.frame + (size_t)from * XC_BIG_STRIDE;
    for (size_t i = 0; i < (size_t)rows * XC_BIG_STRIDE; i += 16)
        vst1q_u8((uint8_t *)(uintptr_t)(to + i), v);
}

/* Black in the rows from..end of the picture. Even. */
static void big_black(uint32_t from, uint32_t end)
{
    big_fill(from, end - from, 0);
    big_fill(XC_BIG_ROWS + from / 2u, (end - from) / 2u, 128);
}

/* The strip above the bigger picture, if it does not show this yet. */
static void big_strip(disp_ctx_t *dc)
{
    static uint8_t luma[XC_BIG_STRIP * XC_BIG_STRIDE] __attribute__((aligned(16)));
    static uint8_t uv[sizeof(luma) / 2] __attribute__((aligned(16)));
    const strip_image_t image = {luma, uv, XC_BIG_STRIDE, XC_BIG_STRIP};
    const char *channel = dc->osd_text;
    strip_view_t v;
    memset(&v, 0, sizeof(v)); /* compared as bytes */
    if (strncmp(channel, "ANALOG ", 7) == 0)
        channel += 7;
    snprintf(v.channel, sizeof(v.channel), "%s", channel);
    v.pal = g_draw.pal;
    v.signal = g_draw.signal;
    v.percent = dc->scale;
    v.menu = g_menu;
    v.rec_on = dc->rec_on;
    v.rec_ready = dc->rec_ready;
    snprintf(v.rec, sizeof(v.rec), "%s", dc->rec_text);
    if (!memcmp(&v, &g_draw.strip, sizeof(v)))
        return;
    g_draw.strip = v;
    strip_draw(&image, &v, (int)XC_BIG_LEFT(CVBS_BIG_SIZES - 1));
    draw_copy(g_draw.frame, luma, sizeof(luma));
    draw_copy(g_draw.frame + (size_t)XC_BIG_ROWS * XC_BIG_STRIDE, uv, sizeof(uv));
    __sync_synchronize();
}

/* Give the DSP the size and the kind of video, once it has drawn all it has. */
static void big_set(disp_ctx_t *dc, int pal)
{
    int size = big_size(dc->scale);
    for (int i = 0; i < 20 && g_draw.words[XC_DRAW_DONE] != g_draw.w.written; i++)
        usleep(1000);
    g_draw.pal = pal;
    xc_draw_set_big(&g_draw.w, size, pal ? 576 : 480);
    big_black(XC_BIG_STRIP, XC_BIG_TOP(size));
    big_black(XC_BIG_TOP(size) + CVBS_BIG_HEIGHT(size), XC_BIG_ROWS);
}

/* Five times a second: a new size, from the buttons or from somebody else, and the text. */
static void big_look(disp_ctx_t *dc)
{
    int percent = big_read(SCALE_PATH, dc->scale);
    if (percent != dc->scale) {
        dc->scale = percent;
        big_set(dc, g_draw.pal);
        logf_("analog_view: picture of %d %%", percent);
    }
    big_strip(dc);
}

/* Black, with the text above the picture, where no line is drawn. With PAL, only for a while. */
static int draw_blank(disp_ctx_t *dc)
{
    if (g_draw.big) {
        big_fill(0, XC_BIG_ROWS, 0);
        big_fill(XC_BIG_ROWS, XC_BIG_ROWS / 2u, 128);
        memset(&g_draw.strip, 0, sizeof(g_draw.strip));
        big_strip(dc);
        return 0;
    }
    char line[OSD_CHARS];
    uint8_t *image = malloc(NV12_BYTES);
    if (!image)
        return -1;
    memset(image, 0, (size_t)YUV_STRIDE * YUV_H);
    memset(image + (size_t)YUV_STRIDE * YUV_H, 128, (size_t)YUV_STRIDE * YUV_H / 2);
    if (dc->osd_text[0])
        mini_osd_draw(image, YUV_STRIDE, YUV_W, DRAW_TOP, 16, 16, 2, osd_line(dc, line));
    g_draw.text = g_draw.on && g_draw.w.top < DRAW_TOP && dc->osd_text[0];
    clock_gettime(CLOCK_MONOTONIC, &g_draw.t_text);
    draw_copy(g_draw.frame, image, NV12_BYTES);
    __sync_synchronize();
    free(image);
    return 0;
}

/* Lines on their way to the DSP: 4 ms at most. */
static void draw_wait(void)
{
    for (int i = 0; i < 20 && g_draw.words[XC_DRAW_DONE] != g_draw.w.written; i++)
        usleep(1000);
}

/* Only the text, at most once a second. PAL has no free rows for it: only news take the first rows, for DRAW_TEXT_MS. */
static void draw_text(disp_ctx_t *dc, int news)
{
    static uint8_t strip[YUV_STRIDE * DRAW_TOP];
    char line[OSD_CHARS];
    int from = 10;
    if (g_draw.w.top < DRAW_TOP) {
        if (news) {
            draw_wait();
            memset(strip, 128, sizeof(strip));
            draw_copy(g_draw.frame + YUV_H * YUV_STRIDE, strip, DRAW_TEXT_ROWS / 2 * YUV_STRIDE);
            clock_gettime(CLOCK_MONOTONIC, &g_draw.t_text);
            g_draw.text = 1;
            from = 0;
        } else if (!g_draw.text) {
            return;
        }
    }
    memset(strip, 0, sizeof(strip));
    mini_osd_draw(strip, YUV_STRIDE, YUV_W, DRAW_TOP, 16, 16, 2, osd_line(dc, line));
    draw_copy(g_draw.frame + from * YUV_STRIDE, strip + from * YUV_STRIDE, (size_t)(DRAW_TEXT_ROWS - from) * YUV_STRIDE);
}

static void draw_hook_up(void)
{
    cvbs_decoder_set_jobs(&g_fm_cvbs, g_draw.on ? on_draw_job : NULL);
    cvbs_decoder_set_low_latency(&g_fm_cvbs, 1, g_draw.on ? on_draw_line : NULL);
}

static void draw_stop(const char *why)
{
    if (!g_draw.on)
        return;
    logf_("analog_view: dsp drawing ends (%s): slots=%u done=%u bad=%u dropped=%u refused=%u own rows=%u fields=%u",
          why, g_draw.w.written, g_draw.words[XC_DRAW_DONE], g_draw.words[XC_DRAW_BAD], g_draw.w.dropped,
          g_draw.w.refused, g_draw.own_rows, g_draw.fields);
    g_draw.words[XC_DRAW_STOP] = 1;
    g_draw.on = 0;
    if (g_draw.big) {
        g_draw.big = 0;
        place_plane(g_ho.dc, 0);
    }
    draw_hook_up();
}

/* The same DSP code draws both: only the place of the first row differs. Call before the decoder starts with std. */
static void draw_standard(cvbs_standard_t std)
{
    if (!g_draw.on)
        return;
    if (g_draw.big) {
        big_set(g_ho.dc, std == CVBS_PAL);
        return;
    }
    draw_wait();
    g_draw.w.top = std == CVBS_PAL ? 0 : DRAW_TOP;
}

/* Before anything is published: a later push of the other thread would cover the shared frame. */
static void draw_start(disp_ctx_t *dc, void *map)
{
    volatile uint8_t *shared = (volatile uint8_t *)map;
    memset(&g_draw, 0, sizeof(g_draw));
    g_draw.words = (volatile uint32_t *)(shared + (XC_DRAW_WORDS_PHYS - XC_FEED_PHYS));
    g_draw.times = (const volatile uint32_t *)(shared + (XC_DRAW_TIMES_PHYS - XC_FEED_PHYS));
    g_draw.frame = shared + (XC_DRAW_FRAMES_PHYS - XC_FEED_PHYS);
    /* The tuning just now makes the hook run. */
    for (int i = 0; i < 50 && g_draw.words[XC_DRAW_ARM] == 1u; i++)
        usleep(10000);
    if (!xc_draw_ready(g_draw.words)) {
        if (g_draw.words[XC_DRAW_ARM] != 0u) { /* it must not start later, with nobody to feed it */
            g_draw.words[XC_DRAW_ARM] = 0;
            g_draw.words[XC_DRAW_STOP] = 1;
            logf_("analog_view: the second XC4500 is not ready: drawing here");
        }
        return;
    }
    g_draw.words[XC_DRAW_IDLE] = 0;
    g_draw.big = dc->big;
    if (draw_blank(dc) != 0) {
        g_draw.words[XC_DRAW_STOP] = 1;
        return;
    }
    if (g_draw.big)
        place_plane(dc, 1);
    g_panel_used = 0;
    g_panel_mem = g_draw.big ? dc->big_mem : dc->mem[0];
    duss_result_t rc = push_frame_timed(dc, g_draw.big ? &dc->big_fb : &dc->fb[0]);
    g_panel_mem = NULL;
    push_record(&dc->pushes, rc);
    dc->front = 0;
    logf_("analog_view: dsp drawing: push rc=%d shared=%d", (int)rc, g_panel_used);
    if (rc != 0 || !g_panel_used) {
        g_draw.words[XC_DRAW_STOP] = 1;
        if (g_draw.big)
            place_plane(dc, 0);
        g_draw.big = 0;
        return;
    }
    xc_draw_open(&g_draw.w, g_draw.words, shared + (XC_DRAW_SLOTS_PHYS - XC_FEED_PHYS), XC_DRAW_FRAMES_PHYS, DRAW_TOP);
    g_draw.on = 1;
}

/* Mean and longest time per slot, in tenths of a us, over the last ones that were finished. */
static void draw_times(uint32_t *mean, uint32_t *longest)
{
    uint32_t done = g_draw.words[XC_DRAW_DONE], n = 0, sum = 0, most = 0;
    for (uint32_t k = 1; k <= 32 && k <= done; k++, n++) {
        uint32_t at = (done - k) % XC_DRAW_SLOTS;
        uint32_t t = g_draw.times[2 * at] - g_draw.times[2 * at + 1]; /* the timer counts down, 3.25 MHz */
        sum += t;
        most = t > most ? t : most;
    }
    *mean = n ? sum * 40u / (13u * n) : 0;
    *longest = most * 40u / 13u;
}

static void on_fm_field(const uint8_t *luma, int w, int h, void *user)
{
    field_handoff_t *ho = (field_handoff_t *)user;
    uint32_t new_lines = g_fm_cvbs.lines_rendered - g_fm_lines_at_field;
    uint8_t *dst = ho->img[ho->w_idx];
    uint8_t *dst_uv = ho->uv[ho->w_idx];
    (void)w;

    g_fm_lines_at_field = g_fm_cvbs.lines_rendered;
    /*
     * PAL/NTSC auto-detect from pre-gate raw VSYNC period (works even when the current standard's
     * VSYNC gate rejects the other standard's VSYNCs!): 20.00 ms PAL vs 16.68 ms NTSC.
     */
    {
        uint32_t period = g_fm_cvbs.raw_vs_period;
        uint32_t ntsc = g_fm_fs_hz / 1000u * 16683u / 1000u, pal = g_fm_fs_hz / 50u;
        if (g_fm_cvbs.locked && period != 0) {
            if (period > pal - pal / 25u && period < pal + pal / 25u)
                g_fm_votes_pal++;
            else if (period > ntsc - ntsc / 25u && period < ntsc + ntsc / 25u)
                g_fm_votes_ntsc++;
            g_fm_cvbs.raw_vs_period = 0;
        }
    }
    /*
     * Full 50/60 Hz field-rate rendering (preserves all 480/576 MAX7456 OSD strokes & keeps
     * 3.2 ms radio-pause coast lines <16.7 ms fresh, matching fm_offline 1:1); only shed load
     * dynamically if g_fm_behind triggers.
     */
    int skipped = g_fm_cvbs.skip_render;
    g_fm_skip_run = skipped ? g_fm_skip_run + 1 : 0;
    /* Hold the next decision across reads until the field is complete. */
    g_fm_cvbs.skip_render = g_fm_behind && g_fm_skip_run < FM_MAX_SKIP;
    if (skipped) {
        g_fm_skipped++;
        return;
    }
    if (g_draw.on) {
        g_draw.fields++;
        return;
    }
    /* Skip stubs (field cut short by a sync glitch); snow/free-run fields still pass. */
    if (new_lines < (uint32_t)g_fm_cvbs.active_lines / 2u)
        return;
    if (h > CVBS_OUT_MAX_HEIGHT)
        h = CVBS_OUT_MAX_HEIGHT;
    memcpy(dst, luma, (size_t)CVBS_OUT_WIDTH * (size_t)h);
    ho->has_uv[ho->w_idx] = (uint8_t)(g_fm_cvbs.color_locked != 0);
    if (g_fm_cvbs.color_locked)
        memcpy(dst_uv, g_fm_cvbs.frame_uv, (size_t)CVBS_OUT_WIDTH * (size_t)(h / 2));
    handoff_publish(ho, h);
}

static void publish_black(field_handoff_t *ho)
{
    if (g_draw.on) {
        draw_blank(ho->dc);
        return;
    }
    memset(ho->img[ho->w_idx], 0, sizeof(ho->img[0]));
    ho->has_uv[ho->w_idx] = 0;
    handoff_publish(ho, g_fm_cvbs.height);
}

static void *present_thread(void *arg)
{
    field_handoff_t *ho = (field_handoff_t *)arg;
    setpriority(PRIO_PROCESS, (id_t)gettid(), -14);
    /* Optional bench capture in tmpfs: eight one-second snapshots of presented luma. */
    int capture = access("/tmp/analog_view.capture", F_OK) == 0;
    unsigned snapshots = 0;
    struct timespec last;
    clock_gettime(CLOCK_MONOTONIC, &last);
    for (;;) {
        int idx, h, has_uv;
        pthread_mutex_lock(&ho->mtx);
        while (!ho->fresh && !ho->stop)
            pthread_cond_wait(&ho->cond, &ho->mtx);
        if (ho->stop) {
            pthread_mutex_unlock(&ho->mtx);
            break;
        }
        idx = ho->ready_idx;
        ho->ready_idx = ho->r_idx;
        ho->r_idx = idx;
        ho->fresh = 0;
        h = ho->h[idx];
        has_uv = ho->has_uv[idx];
        pthread_mutex_unlock(&ho->mtx);

        present_nv12(ho->dc, ho->img[idx], has_uv ? ho->uv[idx] : NULL, CVBS_OUT_WIDTH, h);
        if (capture && snapshots < 8) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec - last.tv_sec > 1 ||
                (now.tv_sec - last.tv_sec == 1 && now.tv_nsec >= last.tv_nsec)) {
                char path[64];
                snprintf(path, sizeof(path), "/tmp/analog_view-%u.pgm", snapshots++);
                FILE *out = fopen(path, "wb");
                if (out) {
                    fprintf(out, "P5\n%d %d\n255\n", CVBS_OUT_WIDTH, h);
                    fwrite(ho->img[idx], CVBS_OUT_WIDTH, h, out);
                    fclose(out);
                }
                last = now;
            }
        }
    }
    return NULL;
}

static void fm_decoder_start(cvbs_standard_t std)
{
    int had_lv = g_fm_cvbs.levels_valid;
    int32_t tip = g_fm_cvbs.tip, blank = g_fm_cvbs.blank;
    int32_t thr = g_fm_cvbs.thr, hyst = g_fm_cvbs.hyst;

    draw_standard(std);
    cvbs_decoder_init(&g_fm_cvbs, (int32_t)g_fm_fs_hz, std, on_fm_field, &g_ho);
    if (std == CVBS_PAL && access(PAL_GREY_PATH, F_OK) == 0)
        g_fm_cvbs.chroma_capable = 0;
    draw_hook_up();
    if (had_lv) {
        g_fm_cvbs.tip = tip;
        g_fm_cvbs.blank = blank;
        g_fm_cvbs.thr = thr;
        g_fm_cvbs.hyst = hyst;
        g_fm_cvbs.levels_valid = 1;
    }
    g_fm_skip_run = 0;
    g_fm_lines_at_field = 0;
}


static int fm_stream_loop(disp_ctx_t *dc)
{
    int fd = open(FM_DEV_PATH, O_RDONLY);
    pthread_t pth;
    cvbs_standard_t std = CVBS_NTSC;
    uint32_t qfs = 0, read_bytes;
    uint64_t bytes = 0, bytes_win = 0;
    uint32_t reads = 0, fields_win0 = 0;
    struct timespec t_start, t_win, t_ch;

    if (fd < 0)
        return -1;

    if (pread64(fd, &qfs, sizeof(qfs), ANALOG_FM_INFO_OFFSET) == (ssize_t)sizeof(qfs) &&
        qfs >= 3000000u && qfs <= FM_MAX_FS_HZ)
        g_fm_fs_hz = qfs;
    else
        g_fm_fs_hz = FM_DEFAULT_FS_HZ;
    read_bytes = (g_fm_fs_hz / 1000u) * FM_READ_MS * (uint32_t)sizeof(int16_t);

    memset(&g_ho, 0, sizeof(g_ho));
    pthread_mutex_init(&g_ho.mtx, NULL);
    pthread_cond_init(&g_ho.cond, NULL);
    g_ho.w_idx = 0;
    g_ho.ready_idx = 1;
    g_ho.r_idx = 2;
    g_ho.dc = dc;
    if (pthread_create(&pth, NULL, present_thread, &g_ho) != 0) {
        close(fd);
        return -1;
    }

    setpriority(PRIO_PROCESS, (id_t)gettid(), -12);
    fm_decoder_start(std);
    publish_black(&g_ho);
    logf_("analog_view: /dev/analog_fm continuous stream started (fs=%u Hz, %u ms reads, NV12 color)",
          g_fm_fs_hz, FM_READ_MS);
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    t_win = t_start;
    t_ch = t_start;

    while (g_analog_active && access(STOP_PATH, F_OK) != 0) {
        ssize_t got;
        struct timespec now;

        got = read(fd, g_fm_chunk, read_bytes);
        if (got <= 0) {
            usleep(5000);
            continue;
        }
        bytes += (uint64_t)got;
        bytes_win += (uint64_t)got;
        reads++;
        clock_gettime(CLOCK_MONOTONIC, &now);
        fm_update_backlog(&t_start, &now, bytes);
        cvbs_decoder_process(&g_fm_cvbs, g_fm_chunk, (int)(got / 2));

        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - t_ch.tv_sec) * 1000 + (now.tv_nsec - t_ch.tv_nsec) / 1000000 >= 200) {
            t_ch = now;
            if (poll_channel_file(dc)) {
                fm_decoder_start(std);
                fields_win0 = 0;
                publish_black(&g_ho);
            }
        }
        if (now.tv_sec - t_win.tv_sec >= 1) {
            /* Once a second: PAL/NTSC auto-detect + stats */
            uint32_t df = g_fm_cvbs.fields - fields_win0;
            uint32_t vp = g_fm_votes_pal, vn = g_fm_votes_ntsc;
            double secs = (double)(now.tv_sec - t_win.tv_sec) +
                          (double)(now.tv_nsec - t_win.tv_nsec) * 1e-9;
            FILE *sf;

            /* Decoding with the wrong standard still yields some votes for it, so 1.5x suffices
             * (measured: NTSC camera decoded as PAL -> NTSC 21 / PAL 13; as NTSC -> 21 / 0). */
            if ((std == CVBS_PAL && vn > 10 && 2 * vn > 3 * vp) ||
                (std == CVBS_NTSC && vp > 10 && 2 * vp > 3 * vn)) {
                std = (std == CVBS_PAL) ? CVBS_NTSC : CVBS_PAL;
                logf_("analog_view: field length votes PAL=%u NTSC=%u -> switching to %s", vp, vn,
                      std == CVBS_PAL ? "PAL" : "NTSC");
                fm_decoder_start(std);
                publish_black(&g_ho);
                df = 0;
            }
            g_fm_votes_pal = g_fm_votes_ntsc = 0;
            sf = fopen(FM_STATS_PATH, "w");
            if (sf) {
                cycle_stats_t cs = dc->track_returns ? cycle_stats(&cycles) : (cycle_stats_t){0};
                fprintf(sf, "std=%s fs=%u rate=%.2fMB/s (exp %.2f) fields=%.1f/s votes=%u/%u "
                            "published=%u presented=%u dropped=%u skipped=%u lost=%u relocks=%u locked=%d "
                            "color=%d clines=%u losses=%u lv=%d tip=%d blank=%d thr=%d mn=%d mx=%d push_errors=%u "
                            "cycle=%d returned=%u pending=%u busy_drops=%u\n",
                        std == CVBS_PAL ? "PAL" : "NTSC", g_fm_fs_hz, (double)bytes_win / secs / 1e6,
                        g_fm_fs_hz * 2.0 / 1e6,
                        (double)df / secs, vp, vn, g_ho.published, push_accepted(&dc->pushes), g_ho.dropped, g_fm_skipped, g_fm_lost,
                        g_fm_cvbs.relocks, g_fm_cvbs.locked, g_fm_cvbs.color_locked, g_fm_cvbs.color_lines,
                        g_fm_cvbs.lock_losses, g_fm_cvbs.levels_valid, g_fm_cvbs.tip, g_fm_cvbs.blank,
                        g_fm_cvbs.thr, g_fm_cvbs.mn, g_fm_cvbs.mx, push_failed(&dc->pushes),
                        dc->track_returns, cs.returned, cs.pending, cs.busy);
                fclose(sf);
            }
            fields_win0 = g_fm_cvbs.fields; /* 0 after a decoder restart */
            bytes_win = 0;
            t_win = now;
        }
    }

    pthread_mutex_lock(&g_ho.mtx);
    g_ho.stop = 1;
    pthread_cond_signal(&g_ho.cond);
    pthread_mutex_unlock(&g_ho.mtx);
    pthread_join(pth, NULL);
    pthread_cond_destroy(&g_ho.cond);
    pthread_mutex_destroy(&g_ho.mtx);
    close(fd);
    logf_("analog_view: /dev/analog_fm stream stopped: reads=%u bytes=%llu fields=%u presented=%u "
          "dropped=%u",
          reads, (unsigned long long)bytes, g_fm_cvbs.fields, push_accepted(&dc->pushes), g_ho.dropped);
    return 0;
}

/* With a helper: this long without records, and the DSP counts as stopped. */
#define RECORDS_FIRST_MS 3000
#define RECORDS_MS 1000

/* dsp: ring_map holds the records of the XC4500 loop instead of a video ring. helper: it waits for our word to start
 * them, or NULL. Returns 1 if they stopped, or never came, with a helper. */
static int vring_loop(void *ring_map, disp_ctx_t *dc, int dsp, const dsp_helper_t *helper)
{
    video_ring_consumer_t cons = {0};
    static xc_feed_reader_t feed;
    volatile uint32_t *watch = (volatile uint32_t *)((uint8_t *)ring_map + XC_FEED_WATCH_OFF);
    volatile uint32_t *hold = (volatile uint32_t *)((uint8_t *)ring_map + XC_FEED_HOLD_OFF);
    xc_park_t park = {0};
    pthread_t pth;
    cvbs_standard_t std = CVBS_NTSC;
    int attached = 0, stopped = 0;
    uint32_t pull_max = FM_MAX_READ_SAMPS;
    uint64_t samples_total = 0, samples_win = 0;
    uint32_t pulls = 0, fields_win0 = 0;
    struct timespec t_start, t_win, t_ch, t_draw = {0}, t_got = {0};

    memset(&g_ho, 0, sizeof(g_ho));
    pthread_mutex_init(&g_ho.mtx, NULL);
    pthread_cond_init(&g_ho.cond, NULL);
    g_ho.w_idx = 0;
    g_ho.ready_idx = 1;
    g_ho.r_idx = 2;
    g_ho.dc = dc;
    g_draw.on = 0;
    if (pthread_create(&pth, NULL, present_thread, &g_ho) != 0) {
        pthread_cond_destroy(&g_ho.cond);
        pthread_mutex_destroy(&g_ho.mtx);
        return helper != NULL;
    }

    setpriority(PRIO_PROCESS, (id_t)gettid(), -12);
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    t_win = t_start;
    t_ch = t_start;

    while (g_analog_active && access(STOP_PATH, F_OK) != 0) {
        struct timespec now;
        uint32_t got;

        if (!attached) {
            if (dsp || (vring_consumer_attach(&cons, ring_map) == 0 &&
                        cons.hdr->fs_hz >= 3000000u && cons.hdr->fs_hz <= FM_MAX_FS_HZ)) {
                if (dsp)
                    draw_start(dc, ring_map); /* may wait: before the records are attached */
                if (dsp)
                    xc_feed_attach(&feed, ring_map,
                                   (volatile uint32_t *)((uint8_t *)ring_map + XC_FEED_COUNT_OFF));
                g_fm_fs_hz = dsp ? XC_FEED_FS_HZ : cons.hdr->fs_hz;
                pull_max = (g_fm_fs_hz / 1000u) * FM_READ_MS;
                if (pull_max > FM_MAX_READ_SAMPS)
                    pull_max = FM_MAX_READ_SAMPS;
                g_fm_behind = 0;
                g_fm_skip_run = 0;
                g_fm_skipped = g_fm_lost = 0;
                g_fm_votes_pal = g_fm_votes_ntsc = 0;
                fm_decoder_start(std);
                publish_black(&g_ho);
                clock_gettime(CLOCK_MONOTONIC, &t_start);
                t_win = t_start;
                t_ch = t_start;
                samples_total = samples_win = 0;
                fields_win0 = 0;
                attached = 1;
                t_got = t_start;
                if (helper)
                    dsp_helper_go(helper);
                dvr_view_start(DVR_SHAPE(g_draw.big, std == CVBS_PAL));
                logf_("analog_view: attached to %s (fs=%u Hz, %u-sample NEON pulls, 2-thread NV12 color)",
                      dsp ? "XC4500 records" : "rta7 video_ring", g_fm_fs_hz, pull_max);
            } else {
                poll_channel_file(dc);
                usleep(50000);
                continue;
            }
        }

        if (dsp) {
            *watch = 0; /* the DSP loop ends by itself when nobody clears this */
            *hold = xc_park_step(&park, feed.records, *feed.started, g_fm_cvbs.locked);
            if (g_draw.on)
                g_draw.words[XC_DRAW_IDLE] = 0;
            /* Never more lines at once than there are free slots. The records wait: they hold 137 ms. */
            if (!g_draw.on)
                got = xc_feed_pull(&feed, g_fm_chunk, pull_max);
            else if (g_draw.w.written - g_draw.words[XC_DRAW_DONE] <= XC_DRAW_SLOTS / 2)
                got = xc_feed_pull(&feed, g_fm_chunk, pull_max / 2);
            else
                got = 0;
        } else {
            got = vring_consumer_pull_i16(&cons, g_fm_chunk, pull_max);
        }
        if (got == 0) {
            usleep(300);
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (helper && (now.tv_sec - t_got.tv_sec) * 1000 + (now.tv_nsec - t_got.tv_nsec) / 1000000 >
                              (samples_total ? RECORDS_MS : RECORDS_FIRST_MS)) {
                stopped = 1;
                break;
            }
        } else {
            samples_total += (uint64_t)got;
            samples_win += (uint64_t)got;
            pulls++;
            clock_gettime(CLOCK_MONOTONIC, &now);
            t_got = now;
            fm_update_backlog(&t_start, &now, samples_total * 2ULL);
            cvbs_decoder_process(&g_fm_cvbs, g_fm_chunk, (int)got);
            /* Without the drawing this thread is ahead of the video. Then rest, or it reads a few samples at
             * a time and takes the whole core: 21000 pulls per second, measured on the goggles. */
            if (g_draw.on && got < g_fm_fs_hz / 1000000u * DRAW_REST_US)
                usleep(DRAW_REST_US);
        }

        int said = dvr_view_step(got, g_fm_cvbs.locked && g_fm_cvbs.coast_cnt <= DVR_LOCK_COAST, g_draw.fields, g_draw.on,
                                 DVR_SHAPE(g_draw.big, std == CVBS_PAL));
        dc->rec_ready = dvr_ready();
        if (said) {
            memcpy(dc->rec_text, g_dvr.text, sizeof(dc->rec_text));
            dc->rec_on = g_dvr.counting;
            if (g_draw.on && g_draw.big)
                big_strip(dc);
            else if (g_draw.on)
                draw_text(dc, said == 2);
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - t_ch.tv_sec) * 1000 + (now.tv_nsec - t_ch.tv_nsec) / 1000000 >= 200) {
            t_ch = now;
            if (poll_channel_file(dc)) {
                fm_decoder_start(std);
                fields_win0 = 0;
                publish_black(&g_ho);
            }
            if (g_draw.big)
                big_look(dc);
        }
        if (g_draw.on && g_draw.big && g_menu != g_draw.strip.menu)
            big_look(dc); /* a button: at once */
        if (g_draw.on && (now.tv_sec - t_draw.tv_sec) * 1000 + (now.tv_nsec - t_draw.tv_nsec) / 1000000 >= DRAW_CHECK_MS) {
            t_draw = now;
            if (!xc_draw_alive(&g_draw.w))
                draw_stop("no progress");
            else if (g_draw.w.refused > 0)
                draw_stop("lines of another kind");
            else if (g_draw.text && (now.tv_sec - g_draw.t_text.tv_sec) * 1000 +
                                    (now.tv_nsec - g_draw.t_text.tv_nsec) / 1000000 >= DRAW_TEXT_MS)
                g_draw.text = 0; /* the picture takes its rows back */
        }
        if (now.tv_sec - t_win.tv_sec >= 1) {
            uint32_t df = g_fm_cvbs.fields - fields_win0;
            uint32_t vp = g_fm_votes_pal, vn = g_fm_votes_ntsc;
            double secs = (double)(now.tv_sec - t_win.tv_sec) +
                          (double)(now.tv_nsec - t_win.tv_nsec) * 1e-9;
            FILE *sf;

            if (g_draw.big) { /* before the decoder may start again below, without lock */
                uint32_t n = g_fm_cvbs.coasted_lines;
                /* The count starts again with the decoder. */
                g_draw.signal = big_signal(n >= g_draw.without ? n - g_draw.without : n, (uint32_t)(secs * 15700), g_fm_cvbs.locked);
                g_draw.without = n;
            }
            if ((std == CVBS_PAL && vn > 10 && 2 * vn > 3 * vp) ||
                (std == CVBS_NTSC && vp > 10 && 2 * vp > 3 * vn)) {
                std = (std == CVBS_PAL) ? CVBS_NTSC : CVBS_PAL;
                logf_("analog_view: vring field votes PAL=%u NTSC=%u -> switching to %s", vp, vn,
                      std == CVBS_PAL ? "PAL" : "NTSC");
                fm_decoder_start(std);
                publish_black(&g_ho);
                df = 0;
            }
            g_fm_votes_pal = g_fm_votes_ntsc = 0;
            sf = fopen(FM_STATS_PATH, "w");
            if (sf) {
                cycle_stats_t cs = dc->track_returns ? cycle_stats(&cycles) : (cycle_stats_t){0};
                if (g_draw.on) {
                    uint32_t mean, longest;
                    draw_times(&mean, &longest);
                    if (g_draw.big)
                        fprintf(sf, "scale=%d signal=%d ", dc->scale, g_draw.signal);
                    fprintf(sf, "draw=dsp slots=%u waiting=%u bad=%u left_out=%u own_rows=%u line_us=%u.%u longest_us=%u.%u ",
                            g_draw.w.written, g_draw.w.written - g_draw.words[XC_DRAW_DONE],
                            g_draw.words[XC_DRAW_BAD], g_draw.w.dropped, g_draw.own_rows, mean / 10, mean % 10,
                            longest / 10, longest % 10);
                }
                fprintf(sf, "src=%s std=%s fs=%u rate=%.2fMB/s (exp %.2f) fields=%.1f/s votes=%u/%u "
                            "published=%u presented=%u dropped=%u skipped=%u lost=%u overruns=%u "
                            "relocks=%u locked=%d color=%d clines=%u losses=%u lv=%d tip=%d blank=%d "
                            "thr=%d push_errors=%u cycle=%d returned=%u pending=%u busy_drops=%u "
                            "power=%u hold=%d holds=%u lows=%u blinds=%u\n",
                        dsp ? "dsp" : "vring", std == CVBS_PAL ? "PAL" : "NTSC", g_fm_fs_hz,
                        (double)samples_win / secs / 1e6, (double)g_fm_fs_hz / 1e6,
                        (double)df / secs, vp, vn, g_ho.published, push_accepted(&dc->pushes),
                        g_ho.dropped, g_fm_skipped, g_fm_lost, dsp ? feed.overruns : cons.overruns,
                        g_fm_cvbs.relocks, g_fm_cvbs.locked, g_fm_cvbs.color_locked,
                        g_fm_cvbs.color_lines, g_fm_cvbs.lock_losses, g_fm_cvbs.levels_valid,
                        g_fm_cvbs.tip, g_fm_cvbs.blank, g_fm_cvbs.thr, push_failed(&dc->pushes),
                        dc->track_returns, cs.returned, cs.pending, cs.busy, park.power,
                        park.hold, park.holds, park.lows, park.blinds);
                fclose(sf);
            }
            fields_win0 = g_fm_cvbs.fields;
            samples_win = 0;
            t_win = now;
        }
    }

    dvr_view_stop();
    draw_stop("viewer leaves");
    pthread_mutex_lock(&g_ho.mtx);
    g_ho.stop = 1;
    pthread_cond_signal(&g_ho.cond);
    pthread_mutex_unlock(&g_ho.mtx);
    pthread_join(pth, NULL);
    pthread_cond_destroy(&g_ho.cond);
    pthread_mutex_destroy(&g_ho.mtx);
    dc->rec_text[0] = 0;
    dc->rec_on = dc->rec_ready = 0;
    logf_("analog_view: vring loop stopped: pulls=%u samples=%llu fields=%u presented=%u "
          "dropped=%u overruns=%u",
          pulls, (unsigned long long)samples_total, g_fm_cvbs.fields,
          push_accepted(&dc->pushes), g_ho.dropped, dsp ? feed.overruns : cons.overruns);
    if (dsp) {
        *(volatile uint32_t *)((uint8_t *)ring_map + XC_FEED_STOP_OFF) = 1;
        logf_("analog_view: dsp feed: missing chunks=%u pauses=%u laps=%u skipped=%u "
              "holds=%u lows=%u blinds=%u",
              feed.clock.missing, feed.clock.pauses, feed.clock.laps, feed.skipped, park.holds,
              park.lows, park.blinds);
    }
    return stopped;
}

/* The loop of an older file goes round in a longer ring: over the DVR's memory, and not as xc_feed.h reads it. */
static int dsp_image_fits(const char *path)
{
    char mark[4] = {0};
    FILE *f = fopen(path, "rb");
    int fits = f && fread(mark, 1, sizeof(mark), f) == sizeof(mark) && memcmp(mark, "XCI2", 4) == 0;
    if (f)
        fclose(f);
    return fits;
}

/* A buffer as large as the bigger picture, in case the display looks at its size. Kept once made. */
static int big_buffer(disp_ctx_t *dc)
{
    if (!dc->big_mem && duss_hal_mem_alloc(g_ion, &dc->big_mem, XC_BIG_FRAME_BYTES, 0x400, 0, 0x17) != 0) {
        dc->big_mem = NULL;
        logf_("analog_view: no memory for the bigger picture");
        return 0;
    }
    describe_nv12(&dc->big_fb, dc->big_mem, NBUF, XC_BIG_STRIDE, XC_BIG_ROWS, XC_BIG_STRIDE);
    return 1;
}

/* Source "auto". Returns 0 if the user left, 1 if the DSPs could not be used: then nothing of them is left running. */
static int dsp_auto(disp_ctx_t *dc)
{
    dsp_helper_t helper;
    void *map;
    int failed = 1;

    dc->scale = big_read(SCALE_PATH, 0);
    dc->big = dc->scale && dsp_image_fits(DSP_BIG_IMAGE) && big_buffer(dc) &&
              dsp_helper_start(&helper, DSP_BIN, DSP_BIG_IMAGE, LOG_PATH);
    if (dc->scale && !dc->big)
        logf_("analog_view: the bigger picture is not possible: as always");
    if (!dc->big && (!dsp_image_fits(DSP_IMAGE) || !dsp_helper_start(&helper, DSP_BIN, DSP_IMAGE, LOG_PATH))) {
        logf_("analog_view: the DSPs cannot be used now");
        return 1;
    }
    map = map_records();
    if (map) {
        dc->ch_mtime = 0;
        dc->beside = 1;
        poll_channel_file(dc); /* tuning starts core #1 */
        failed = vring_loop(map, dc, 1, &helper);
        dc->beside = 0;
        munmap(map, XC_FEED_MAP_BYTES);
    }
    if (!dsp_helper_stop(&helper))
        logf_("analog_view: analog_dsp does not end");
    dc->big = 0;
    if (failed)
        logf_("analog_view: no records from the DSP");
    return failed;
}

static void snap_loop(disp_ctx_t *dc)
{
    snap_pipe_t pipe;
    pthread_t rth;
    int roll = 0, i, y;
    uint32_t strips = 0;

    if (fm_stream_loop(dc) == 0)
        return;

    memset(&pipe, 0, sizeof(pipe));
    pipe.fd = open("/dev/analog_iq", O_RDONLY);
    if (pipe.fd >= 0) {
        pipe.is_fast_dev = 1;
        logf_("analog_view: snap using /dev/analog_iq (fast cached kernel reader)");
    } else {
        pipe.fd = open("/dev/fmem", O_RDONLY);
        if (pipe.fd < 0)
            return;
        pipe.is_fast_dev = 0;
        logf_("analog_view: snap using /dev/fmem fallback");
    }
    pipe.ready_idx = -1;
    pipe.busy_idx = -1;
    pthread_mutex_init(&pipe.mtx, NULL);
    pthread_cond_init(&pipe.cond, NULL);

    if (pthread_create(&rth, NULL, snap_reader_thread, &pipe) != 0) {
        close(pipe.fd);
        return;
    }

    logf_("analog_view: snap 2-thread fast pipeline started");
    memset(snap_canvas, 0, sizeof(snap_canvas));
    present_nv12(dc, snap_canvas, NULL, YUV_W, YUV_H);

    while (g_analog_active && access(STOP_PATH, F_OK) != 0) {
        int idx, lines;
        if (poll_channel_file(dc)) {
            memset(snap_canvas, 0, sizeof(snap_canvas));
            roll = 0;
            present_nv12(dc, snap_canvas, NULL, YUV_W, YUV_H);
        }
        pthread_mutex_lock(&pipe.mtx);
        while (pipe.ready_idx < 0 && g_analog_active && access(STOP_PATH, F_OK) != 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 50000000L; /* 50 ms wake to poll stop/channel */
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&pipe.cond, &pipe.mtx, &ts);
        }
        idx = pipe.ready_idx;
        pipe.ready_idx = -1;
        pipe.busy_idx = idx;
        pthread_mutex_unlock(&pipe.mtx);

        if (idx < 0)
            continue;

        lines = snap_decode_buf(snap_buf[idx]);

        pthread_mutex_lock(&pipe.mtx);
        pipe.busy_idx = -1;
        pthread_mutex_unlock(&pipe.mtx);

        if (lines >= 8) {
            if (lines > 40)
                lines = 40;
            for (i = 0; i < lines; i++) {
                const uint8_t *src = &snap_rx.cvbs.frame[(size_t)(2 * i) * CVBS_OUT_WIDTH];
                for (y = 0; y < 2; y++)
                    memcpy(snap_canvas + (size_t)((roll + 2 * i + y) % YUV_H) * YUV_W, src, YUV_W);
            }
            roll = (roll + 2 * lines) % YUV_H;
            present_nv12(dc, snap_canvas, NULL, YUV_W, YUV_H);
            strips++;
        }
    }

    pipe.stop = 1;
    pthread_join(rth, NULL);
    pthread_cond_destroy(&pipe.cond);
    pthread_mutex_destroy(&pipe.mtx);
    close(pipe.fd);
    logf_("analog_view: snap stopped after %u strips", strips);
}

/* ---- 5D joystick (/dev/input/event0) channel selector ---- */

/*
 * DJI Goggles V2 gpio_keys codes (verified from /proc/device-tree/gpio_keys):
 *   0xC8 = cancel_key (Record) [I: pressed and seen by the 60v2 project on its goggles, not yet on ours]
 *   0xC9 = func_key   (Back)   [I: the same; DJI's menus take it as Back too, C, simulator]
 *   0xCD = key_a      (5D Down)  -> short: ch+1, long (>=600ms): band+1
 *   0xCE = key_b      (5D Up)    -> short: ch-1, long (>=600ms): band-1
 *   0xCF = key_c      (5D Left)  -> picture 10 % smaller, if /blackbox/analog_view.scale is there
 *   0xD0 = key_d      (5D Right) -> 10 % bigger
 *   0xD1 = key_cen    (5D Center)-> long (>=800ms) while in standby: enter analog mode
 * Back leaves when it is held for BACK_HOLD_MS. With the strip of the bigger picture on the panel, Center opens its menu,
 * which Back closes: strip_menu.h
 */
#define V2_KEY_RECORD 0xC8
#define V2_KEY_BACK   0xC9
#define V2_KEY_DOWN   0xCD
#define V2_KEY_UP     0xCE
#define V2_KEY_LEFT   0xCF
#define V2_KEY_RIGHT  0xD0
#define V2_KEY_CENTER 0xD1

static volatile int g_joy_stop = 0;

static int64_t ev_ms(const struct input_event *ev)
{
    return (int64_t)ev->time.tv_sec * 1000LL + (int64_t)ev->time.tv_usec / 1000LL;
}

static void write_channel_file(int band_idx, int ch_idx)
{
    FILE *f = fopen(CHANNEL_PATH, "w");
    if (f) {
        fprintf(f, "%c%d\n", FPV_BANDS[band_idx].band, ch_idx + 1);
        fclose(f);
        g_channel_writes++;
    }
}

/* The channel of the file, as places in FPV_BANDS. No file, or another text: nothing changes. */
static void read_channel_file(menu_t *m)
{
    FILE *f = fopen(CHANNEL_PATH, "r");
    char ch[16] = {0};
    if (!f)
        return;
    if (fscanf(f, "%15s", ch) == 1 && ch[0] && ch[1] >= '1' && ch[1] <= '8')
        for (size_t b = 0; b < FPV_NUM_BANDS; b++)
            if (FPV_BANDS[b].band == (char)toupper((unsigned char)ch[0])) {
                m->band = (int)b;
                m->channel = ch[1] - '1';
            }
    fclose(f);
}

static int menu_key(unsigned code)
{
    switch (code) {
    case V2_KEY_UP: return MENU_UP;
    case V2_KEY_DOWN: return MENU_DOWN;
    case V2_KEY_LEFT: return MENU_LEFT;
    case V2_KEY_RIGHT: return MENU_RIGHT;
    case V2_KEY_CENTER: return MENU_OK;
    /* Until each was pressed and seen in the log of our goggles, the record button is Back too: nobody must be locked in. */
    case V2_KEY_BACK: case V2_KEY_RECORD: case 0xCB: case 0xCC: return MENU_BACK;
    default: return -1;
    }
}

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void *joystick_thread(void *arg)
{
    int fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    menu_t menu = {MENU_CLOSED, MENU_CHANNEL, 4, 0, 0, 0, 0}; /* R1 */
    back_t back = {0, 0, 0};
    int64_t down_ms = 0, up_ms = 0;
    dvr_button_t record = {0};
    int grabbed = 0, leave = 0, left = 0; /* leave: Back was held. left: and its "up" is not ours yet */
    (void)arg;

    if (fd < 0)
        return NULL;
    read_channel_file(&menu);

    while (!g_joy_stop && access(STOP_PATH, F_OK) != 0) {
        struct input_event ev;
        ssize_t r;
        int64_t now = mono_ms();

        if (leave) {
            g_analog_active = leave = 0;
            left = 1;
            logf_("analog_view: Back held -> analog OFF");
        } else if (g_analog_active && left) {
            left = back.code = 0;
        }

        /* Grab /dev/input/event0 exclusively ONLY while Analog is active */
        if (g_analog_active && !grabbed) {
            if (ioctl(fd, EVIOCGRAB, (void *)1) == 0)
                grabbed = 1;
            /* Drain any buffered release events from the menu click */
            while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
            record.down = 0;
            back.code = 0;
        } else if (!g_analog_active && grabbed) {
            /* DJI's menu must not get the button that is still held. 5 s, should its "up" never come. */
            while (back.code && read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
                if (ev.type == EV_KEY && ev.value == 0 && ev.code == back.code)
                    back.code = 0;
            if (!back.code || now - back.seen > 5000) {
                ioctl(fd, EVIOCGRAB, (void *)0);
                grabbed = back.code = 0;
            }
        }

        /* Without the strip nobody would see the menu. */
        int strip = g_analog_active && g_draw.on && g_draw.big;
        if (strip)
            menu_time(&menu, now);
        else
            menu.state = MENU_CLOSED;
        menu.recorder = g_dvr_button;
        menu.auto_on = g_dvr_auto;
        g_menu = menu_pack(&menu);

        if (!g_analog_active) {
            usleep(30000);
            continue;
        }
        if (access(OFF_PATH, F_OK) == 0) {
            unlink(OFF_PATH);
            g_analog_active = 0;
            logf_("analog_view: off file -> analog OFF");
            continue;
        }

        r = read(fd, &ev, sizeof(ev));
        if (r == (ssize_t)sizeof(ev) && ev.type == EV_KEY) {
            int64_t t = ev_ms(&ev);
            int key = menu_key(ev.code), what = MENU_NOTHING;
            if (ev.value == 1)
                logf_("analog_view: key 0x%02X", (unsigned)ev.code);
            /* With the DVR on, 0xC8 records, and is Back only if held: nobody is locked in if it is Back after all. While
             * the menu is open it is Back at once. */
            if (ev.code == V2_KEY_RECORD && g_dvr_button && back.code != V2_KEY_RECORD && (menu.state != MENU_OPEN || record.down)) {
                dvr_key_t k = dvr_button(&record, ev.value, t);
                if (k == DVR_KEY_PRESS)
                    g_dvr_presses++;
                leave = k == DVR_KEY_LEAVE;
                continue;
            }
            if (key == MENU_BACK)
                leave = back_button(&back, ev.code, ev.value, t, now);
            if (strip && key >= 0 && (ev.value == 0 || ev.value == 1)) {
                if (menu.state != MENU_OPEN)
                    read_channel_file(&menu); /* somebody else may have changed it */
                what = menu_button(&menu, key, ev.value, now);
                if (what == MENU_TUNE)
                    write_channel_file(menu.band, menu.channel);
                else if (what == MENU_SMALLER || what == MENU_BIGGER)
                    big_step(SCALE_PATH, what == MENU_SMALLER ? -10 : 10);
                else if (what == MENU_RECORD)
                    dvr_set_auto(menu.auto_on);
                g_menu = menu_pack(&menu);
                if (what != MENU_NOTHING) {
                    down_ms = up_ms = 0;
                    continue;
                }
            }
            if (ev.value == 1 && (ev.code == V2_KEY_LEFT || ev.code == V2_KEY_RIGHT))
                big_step(SCALE_PATH, ev.code == V2_KEY_LEFT ? -10 : 10);
            if (ev.code == V2_KEY_DOWN || ev.code == V2_KEY_UP) {
                int step = ev.code == V2_KEY_DOWN ? 1 : -1;
                int64_t *since = step > 0 ? &down_ms : &up_ms;
                if (ev.value == 1) {
                    *since = t;
                } else if (ev.value == 0 && *since > 0) {
                    if (t - *since >= 600)
                        menu.band = (menu.band + (int)FPV_NUM_BANDS + step) % (int)FPV_NUM_BANDS;
                    else
                        menu.channel = (menu.channel + 8 + step) & 7;
                    write_channel_file(menu.band, menu.channel);
                    *since = 0;
                }
            }
        } else if (!(leave = back_time(&back, now))) {
            usleep(20000);
        }
    }
    if (grabbed)
        ioctl(fd, EVIOCGRAB, (void *)0);
    close(fd);
    return NULL;
}

/* ---- display thread ---- */

static int acquire_analog_plane(disp_ctx_t *dc, int v2)
{
    static const uint8_t try_types[3] = {6, 0, 2};
    static const duss_disp_plane_id_t try_planes[6] = {6, 7, 4, 3, 2, 1};
    int ti, pi;
    for (ti = 0; ti < 3; ti++) {
        uint8_t t = v2 ? try_types[ti] : 0;
        for (pi = 0; pi < 6; pi++) {
            duss_disp_plane_id_t pid = try_planes[pi];
            duss_result_t r = duss_hal_display_aquire_plane(dc->disp, t, &pid);
            if (r == 0) {
                dc->plane = pid;
                logf_("analog_view: acquired plane %d (type=%u)", (int)pid, (unsigned)t);
                return 0;
            }
        }
        if (!v2)
            break;
    }
    logf_("analog_view: all plane candidates busy");
    return -1;
}

static void *view_thread(void *arg)
{
    static disp_ctx_t dc;
    char dev[PROP_VALUE_MAX] = {0};
    int v2, i, w = 0, h = 0, waited = 0, mode, src;
    uint32_t alloc_bytes;
    void *src_map = NULL;
    size_t src_len = 0;
    uint8_t *img;
    blending_fn set_blending = (blending_fn)hal_sym("duss_hal_display_plane_blending_set");
    release_plane_fn release_plane = (release_plane_fn)hal_sym("duss_hal_display_release_plane");
    mem_map_fn mem_map = (mem_map_fn)hal_sym("duss_hal_mem_map");
    (void)arg;

    memset(&dc, 0, sizeof(dc));
    dc.plane = PLANE_ID;
    dc.mem_sync = (mem_sync_fn)hal_sym("duss_hal_mem_sync");
    dc.push = (push_frame_fn)hal_sym("duss_hal_display_push_frame");
    register_cycle_fn register_cycle = (register_cycle_fn)hal_sym("duss_hal_display_register_frame_cycle_callback");
    int want_cycles = access(CYCLE_PATH, F_OK) == 0;
    snprintf(dc.osd_text, sizeof(dc.osd_text), "ANALOG VRX");

    __system_property_get("ro.product.device", dev);
    v2 = strcmp(dev, "pigeon_wm170_gls") == 0;
    logf_("analog_view: start v2=%d cycle_requested=%d", v2, want_cycles);
    dc.set_blending = set_blending;
    if (!set_blending || !mem_map || !dc.mem_sync || !dc.push) {
        logf_("analog_view: missing HAL symbols");
        return NULL;
    }

    while ((!g_ion || !g_disp) && waited < 120000) {
        usleep(100000);
        waited += 100;
    }
    if (!g_ion || !g_disp)
        return NULL;
    sleep(3);

    dc.disp = g_disp;
    src = open_source(&src_map, &src_len);
    mode = (src != SRC_STATIC) ? MODE_NV12 : read_mode();
    alloc_bytes = (mode == MODE_NV12) ? NV12_BYTES : FB_BYTES;

    memset(&dc.pb, 0, sizeof(dc.pb));
    dc.pb.is_enable = 1;
    dc.pb.blending_alg = 1;
    dc.pb.order = 5; /* render cleanly above DJI top menu when Analog is open */
    dc.pb.hoffset = (mode == MODE_NV12) ? (FB_W - YUV_W) / 2 : 0;
    dc.pb.voffset = (mode == MODE_NV12) ? VOFFSET + (FB_H - YUV_H) / 2 : VOFFSET;

    for (i = 0; i < NBUF; i++) {
        void *p = NULL;
        if (duss_hal_mem_alloc(g_ion, &dc.mem[i], alloc_bytes, 0x400, 0, 0x17) ||
            mem_map(dc.mem[i], &p)) {
            logf_("analog_view: ion buffer %d (%u B) failed", i, alloc_bytes);
            return NULL;
        }
        dc.va[i] = (uint8_t *)p;
        memset(&dc.fb[i], 0, sizeof(dc.fb[i]));
        dc.fb[i].buffer = dc.mem[i];
        dc.fb[i].frame_id = (uint32_t)i;
        if (mode == MODE_NV12) {
            memset(dc.va[i], 0, (size_t)YUV_STRIDE * YUV_H);
            memset(dc.va[i] + (size_t)YUV_STRIDE * YUV_H, 128, (size_t)YUV_STRIDE * YUV_H / 2);
            describe_nv12(&dc.fb[i], dc.mem[i], i, YUV_W, YUV_H, YUV_STRIDE);
        } else {
            dc.fb[i].pixel_format = v2 ? PIXFMT_RGBA8888_GOGGLES_V2 : PIXFMT_RGBA8888;
            dc.fb[i].width = FB_W;
            dc.fb[i].height = FB_H;
            dc.fb[i].planes[0].bytes_per_line = FB_W * 4;
            dc.fb[i].planes[0].plane_height = FB_H;
            dc.fb[i].planes[0].bytes_written = FB_BYTES;
            dc.fb[i].plane_count = 1;
        }
    }

    if (src != SRC_STATIC) {
        pthread_t joy_th, mend_th;
        if (pthread_create(&mend_th, NULL, dvr_mend_main, NULL) == 0)
            pthread_detach(mend_th);
        g_joy_stop = 0;
        unlink(START_PATH);
        unlink(STOP_PATH);
        unlink(OFF_PATH);
        if (pthread_create(&joy_th, NULL, joystick_thread, NULL) == 0)
            pthread_detach(joy_th);
        logf_("analog_view: standby (select 'Analog' in top menu to start; Back to exit)");
        while (access(STOP_PATH, F_OK) != 0) {
            if (!g_analog_active) {
                if (access(START_PATH, F_OK) == 0) {
                    unlink(START_PATH);
                    g_analog_active = 1;
                    logf_("analog_view: Analog menu trigger -> analog ON");
                } else {
                    usleep(50000);
                    continue;
                }
            }
            /* Read the source again, so that changing it does not need a reboot. */
            if (src_map)
                munmap(src_map, src_len);
            src = open_source(&src_map, &src_len);
            if (src == SRC_STATIC) {
                logf_("analog_view: no live source in " MAILBOX_PATH ", back to standby");
                g_analog_active = 0;
                continue;
            }
            if (acquire_analog_plane(&dc, v2) != 0) {
                g_analog_active = 0;
                continue;
            }
            dc.track_returns = 0;
            if (want_cycles) {
                cycle_begin(&cycles);
                int rc = register_cycle && dc.plane >= 0 && dc.plane <= 8 ?
                    register_cycle(dc.disp, dc.plane, frame_returned, &cycles) : -1;
                dc.track_returns = rc == 0;
                logf_("analog_view: register cycle plane=%d rc=%d", dc.plane, rc);
                if (rc && cycle_stats(&cycles).pending) {
                    if (release_plane)
                        release_plane(dc.disp, dc.plane);
                    g_analog_active = 0;
                    continue;
                }
            }
            dc.pb.is_enable = 1;
            set_blending(dc.disp, dc.plane, &dc.pb);
            dc.pushes = (push_stats_t){0};
            dc.ch_mtime = 0;
            dc.beside = src == SRC_DSP;
            if (src == SRC_AUTO && dsp_auto(&dc)) {
                src = SRC_SNAP;
                dc.ch_mtime = 0;
            }
            if (src != SRC_AUTO)
                poll_channel_file(&dc);
            if (src == SRC_VRING || src == SRC_DSP)
                vring_loop(src_map, &dc, src == SRC_DSP, NULL);
            else if (src == SRC_MAILBOX)
                mailbox_loop((const uint8_t *)src_map, src_len, &dc);
            else if (src == SRC_SNAP)
                snap_loop(&dc);
            else if (src == SRC_PANEL)
                panel_loop(&dc);
            if (dc.track_returns)
                log_cycles();
            logf_("analog_view: HAL accepted=%u push_errors=%u",
                  push_accepted(&dc.pushes), push_failed(&dc.pushes));
            uint32_t good = push_accepted(&dc.pushes), bad = push_failed(&dc.pushes);
            logf_("analog_view: push time: taken mean=%u max=%u us, refused mean=%u max=%u us, over %u us: %u",
                  good ? dc.pushes.ok_us / good : 0, dc.pushes.ok_max_us, bad ? dc.pushes.failed_us / bad : 0,
                  dc.pushes.failed_max_us, PUSH_SLOW_US, dc.pushes.failed_slow);
            icc_log();
            dc.pb.is_enable = 0;
            set_blending(dc.disp, dc.plane, &dc.pb);
            if (release_plane)
                release_plane(dc.disp, dc.plane);
            /* Restore normal DJI digital mode (SILENT_IND=0, clears Audience eye icon) */
            if (access(TUNE_BIN, X_OK) == 0) {
                pid_t pid = fork();
                if (pid == 0) {
                    execl(TUNE_BIN, TUNE_BIN, "--restore", (char *)NULL);
                    _exit(127);
                } else if (pid > 0) {
                    waitpid(pid, NULL, 0);
                }
            }
            logf_("analog_view: plane released, DJI mode restored, back to standby");
        }
        g_joy_stop = 1;
    } else if (acquire_analog_plane(&dc, v2) == 0) {
        poll_channel_file(&dc);
        img = read_pgm(IMAGE_PATH, &w, &h);
        if (!img)
            img = make_pattern(&w, &h);
        if (img && mode == MODE_NV12) {
            dc.pb.is_enable = 1;
            set_blending(dc.disp, dc.plane, &dc.pb);
            present_nv12(&dc, img, NULL, w, h);
        }
        free(img);
        sleep(ANALOG_VIEW_SECONDS);
        dc.pb.is_enable = 0;
        set_blending(dc.disp, dc.plane, &dc.pb);
        if (release_plane)
            release_plane(dc.disp, dc.plane);
    }

    if (src_map && src_len)
        munmap(src_map, src_len);
    logf_("analog_view: done");
    return NULL;
}

__attribute__((constructor)) static void analog_view_init(void)
{
    pthread_t t;
    pthread_create(&t, NULL, view_thread, NULL);
    pthread_detach(t);
}
