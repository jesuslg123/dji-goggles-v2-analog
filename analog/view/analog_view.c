/*
 * analog_view: show a picture on the DJI Goggles V2 screens from inside the stock GUI process.
 *
 * Output-path test for the analog receiver: the receiver will hand frames to this code.
 * For now it shows /blackbox/analog_view.pgm (8-bit grey P5, e.g. a frame decoded by
 * analog_rx) or a test pattern if the file is missing, for ANALOG_VIEW_SECONDS, then
 * makes the plane transparent again.
 *
 * Method (as used by fpv-wtf/msp-osd, reimplemented here):
 *   - be loaded into dji_gls_wm150_original (LD_PRELOAD for a manual test),
 *   - interpose duss_hal_mem_alloc / duss_hal_display_aquire_plane to learn the GUI's
 *     ion handle and display instance (the GUI owns /dev/dmi_display_tx exclusively),
 *   - acquire an extra plane, set per-pixel-alpha blending, allocate two ion buffers,
 *     push buffer 0 once and then update it in place.
 * V2 pixel layout: bytes B, G, R, A with A inverted (0 = opaque, 255 = transparent).
 *
 * Build: view/build.sh (Android NDK, armv7). Log: /blackbox/analog_view.log
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "frame_mailbox.h"
#include "analog_rx.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

/* ---- minimal libduml_hal declarations (layouts from public reverse engineering) ---- */

typedef int32_t duss_result_t;
typedef struct duss_hal_obj *duss_hal_obj_handle_t;
typedef struct duss_hal_mem_buf *duss_hal_mem_handle_t;
typedef struct duss_disp_instance duss_disp_instance_t; /* opaque here */
typedef int8_t duss_disp_plane_id_t;

struct duss_object_s {
    int ref_count; /* missing this shifted every field: push_frame read the pixel format as the buffer */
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
#define PIXFMT_YUV8_SP420 2            /* NV12 */
#define PIXFMT_SINGLE_PLANE_8BIT 40000 /* untested: maybe luma-only */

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

/* ---- settings ---- */

#define FB_W 1440
#define FB_H 810
#define FB_BYTES (FB_W * FB_H * 4) /* 0x473100 */
#define PLANE_ID 6
#define VOFFSET 575 /* value msp-osd uses for the injected plane */
#define ANALOG_VIEW_SECONDS 45
#define IMAGE_PATH "/blackbox/analog_view.pgm"
#define MODE_PATH "/blackbox/analog_view.cfg" /* "rgba" (default), "nv12" or "y8" */
#define YUV_W 720
#define YUV_H 576
#define YUV_STRIDE 768 /* 128-aligned, as test_disp expects for streams */

enum { MODE_RGBA, MODE_NV12, MODE_Y8 };
static const char *mode_name[] = {"rgba", "nv12", "y8"};
#define LOG_PATH "/blackbox/analog_view.log"

static void *g_hal;
static mem_alloc_fn real_mem_alloc;
static aquire_plane_fn real_aquire_plane;
static duss_hal_obj_handle_t g_ion;
static duss_disp_instance_t *g_disp;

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

/* Interposed: the first call tells us the GUI's ion handle. */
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

/* Interposed: the GUI acquiring its plane 5 tells us its display instance. */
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

/* ---- picture ---- */

/* Reads a binary PGM (P5, maxval 255). Returns a malloc'd buffer or NULL. */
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
    fgetc(f); /* single whitespace after header */
    buf = malloc((size_t)*w * *h);
    if (buf && fread(buf, 1, (size_t)*w * *h, f) != (size_t)*w * *h) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

/* Fit the grey picture to the 1440x810 plane (aspect kept, centred); outside is transparent. */
static void draw_grey(uint8_t *fb, const uint8_t *img, int w, int h)
{
    int dh = FB_H, dw = (int)((int64_t)w * FB_H / h), x0, y, x;
    if (dw > FB_W) {
        dw = FB_W;
        dh = (int)((int64_t)h * FB_W / w);
    }
    x0 = (FB_W - dw) / 2;
    memset(fb, 0xFF, FB_BYTES); /* transparent */
    for (y = 0; y < dh; y++) {
        const uint8_t *src = img + (size_t)(y * h / dh) * w;
        uint8_t *dst = fb + ((size_t)(y + (FB_H - dh) / 2) * FB_W + x0) * 4;
        for (x = 0; x < dw; x++) {
            uint8_t g = src[x * w / dw];
            dst[4 * x] = g;     /* B */
            dst[4 * x + 1] = g; /* G */
            dst[4 * x + 2] = g; /* R */
            dst[4 * x + 3] = 0; /* inverted alpha: opaque */
        }
    }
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
    if (!strcmp(s, "nv12"))
        return MODE_NV12;
    if (!strcmp(s, "y8"))
        return MODE_Y8;
    return MODE_RGBA;
}

/* Grey picture resampled to YUV_W x YUV_H into a luma plane; NV12 also gets neutral chroma. */
static void draw_luma(uint8_t *buf, const uint8_t *img, int w, int h, int nv12)
{
    int x, y;
    for (y = 0; y < YUV_H; y++) {
        const uint8_t *src = img + (size_t)(y * h / YUV_H) * w;
        for (x = 0; x < YUV_W; x++)
            buf[y * YUV_STRIDE + x] = src[x * w / YUV_W];
    }
    if (nv12)
        memset(buf + YUV_STRIDE * YUV_H, 128, YUV_STRIDE * YUV_H / 2);
}

static uint8_t *make_pattern(int *w, int *h)
{
    uint8_t *img = malloc(720 * 576);
    int x, y;
    if (!img)
        return NULL;
    for (y = 0; y < 576; y++)
        for (x = 0; x < 720; x++)
            img[y * 720 + x] = y < 288 ? (uint8_t)(x / 90 * 255 / 7) : ((x / 40 + y / 40) & 1) ? 255 : 0;
    *w = 720;
    *h = 576;
    return img;
}


/* ---- live frames from the radio (frame mailbox) ---- */

#define MAILBOX_PATH "/blackbox/analog_view.mailbox" /* "HEXADDR" (modem DDR) or "file:/path" (test) */
#define STOP_PATH "/blackbox/analog_view.stop"

/* Regions of the modem DDR that bin/sdrs_log itself dumps; the only physical memory read here. */
static const struct { uint32_t base, bytes; } allowed[] = {
    {0x0B6DA000u, 5120u * 1024u}, {0x11A00000u, 4100u * 1024u}, {0x11F00000u, 4096u * 1024u}};

static int g_snap;

static const uint8_t *mailbox_open(void)
{
    char s[256] = {0};
    FILE *f = fopen(MAILBOX_PATH, "r");
    void *p;
    int fd;
    if (!f)
        return NULL;
    if (fscanf(f, "%255s", s) != 1)
        s[0] = 0;
    fclose(f);
    if (!strcmp(s, "snap")) {
        g_snap = 1;
        return (const uint8_t *)1; /* no mailbox: snapshot mode */
    }
    if (!strncmp(s, "file:", 5)) {
        fd = open(s + 5, O_RDONLY);
        if (fd < 0) {
            logf_("analog_view: mailbox file %s: cannot open", s + 5);
            return NULL;
        }
        p = mmap(NULL, FM_TOTAL_BYTES, PROT_READ, MAP_SHARED, fd, 0);
    } else {
        unsigned long base = strtoul(s, NULL, 16);
        unsigned i;
        int ok = 0;
        for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++)
            if (base >= allowed[i].base && base + FM_TOTAL_BYTES <= (unsigned long)allowed[i].base + allowed[i].bytes)
                ok = 1;
        if (!ok || (base & 0xfff)) {
            logf_("analog_view: mailbox address %s refused (outside the sdrs_log regions or unaligned)", s);
            return NULL;
        }
        fd = open("/dev/mem", O_RDONLY | O_SYNC);
        if (fd < 0) {
            logf_("analog_view: /dev/mem cannot be opened");
            return NULL;
        }
        p = mmap(NULL, FM_TOTAL_BYTES, PROT_READ, MAP_SHARED, fd, (off_t)base);
    }
    if (p == MAP_FAILED) {
        logf_("analog_view: mailbox mmap failed");
        return NULL;
    }
    logf_("analog_view: mailbox %s mapped", s);
    return (const uint8_t *)p;
}

/* Copy the newest mailbox frame into the displayed luma plane until the stop file appears. */
static void live_loop(const uint8_t *box, uint8_t *dst, mem_sync_fn sync, duss_hal_mem_handle_t mem)
{
    static uint8_t tmp[FM_WIDTH * FM_HEIGHT];
    const fm_header_t *h = (const fm_header_t *)box;
    uint32_t seq = 0, frames = 0, last_beat = 0, last_log_seq = 0;
    int idle_ms = 0, ms = 0, y;
    for (;;) {
        if (access(STOP_PATH, F_OK) == 0)
            return;
        if (fm_valid(box) && fm_read_latest(box, tmp, &seq)) {
            for (y = 0; y < FM_HEIGHT; y++)
                memcpy(dst + (size_t)y * YUV_STRIDE, tmp + (size_t)y * FM_WIDTH, FM_WIDTH);
            if (access("/blackbox/analog_view.nosync", F_OK) != 0)
                sync(mem, 1); /* test switch: the file disables the per-frame cache sync */
            frames++;
            idle_ms = 0;
        }
        usleep(8000);
        idle_ms += 8;
        ms += 8;
        if (ms >= 2000) {
            ms = 0;
            logf_("analog_view: live seq %u (shown %u), radio heartbeat %u%s, lines %u coasted %u relocks %u losses %u",
                  (unsigned)h->seq, frames, (unsigned)h->heartbeat,
                  h->heartbeat == last_beat ? " (STALLED)" : "", (unsigned)h->lines_rendered,
                  (unsigned)h->coasted_lines, (unsigned)h->relocks, (unsigned)h->lock_losses);
            if (h->seq == last_log_seq && idle_ms > 2000)
                logf_("analog_view: no new frame for %d ms", idle_ms);
            last_beat = h->heartbeat;
            last_log_seq = h->seq;
        }
    }
}

/* ---- snapshot mode: decode the IQ buffer on the ARM, a strip at a time ---- */

/*
 * Reads the IQ buffer (0xFAD76780, 294 KB: the radio rewrites it every 2.4 ms) with 4 KB reads from /dev/fmem,
 * decodes it with analog_rx on the ARM (about 17 ms for the 74k samples) and paints the ~34 decoded lines at a
 * rolling vertical position, so the picture is a mosaic of strips refreshed a few times a second. Not video:
 * the ARM cannot follow 123 MB/s (that needs the DSP), and each snapshot has phase jumps from the copy.
 * Only the 0xFAD40000 region (512 KB) that bin/sdrs_log itself dumps is read.
 */
#define SNAP_BASE 0xFAD40000u
#define SNAP_IQ_OFF 0x36780u
#define SNAP_BYTES (0x80000u - SNAP_IQ_OFF)

static analog_rx_t snap_rx;
static uint8_t snap_buf[SNAP_BYTES];

static int snap_read(int fd)
{
    uint32_t off;
    for (off = 0; off < SNAP_BYTES; off += 4096) {
        uint32_t n = SNAP_BYTES - off < 4096 ? SNAP_BYTES - off : 4096;
        if (pread64(fd, snap_buf + off, n, (off64_t)SNAP_BASE + SNAP_IQ_OFF + off) /* 64-bit: 0xFAD40000 > 2 GB */ != (ssize_t)n)
            return -1;
    }
    return 0;
}

/* Decode the snapshot; returns the number of lines rendered (rows 0,2,4... of snap_rx.cvbs.frame). */
static int snap_decode(void)
{
    analog_rx_config_t cfg;
    int n = (int)(SNAP_BYTES / 4u), k, forced = 0;
    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC;
    cfg.auto_polarity = 0;
    if (analog_rx_init(&snap_rx, &cfg) != 0)
        return 0;
    memset(snap_rx.cvbs.frame, 0, sizeof(snap_rx.cvbs.frame));
    for (k = 0; k < n; k += 1024) {
        int m = n - k < 1024 ? n - k : 1024;
        analog_rx_process(&snap_rx, (const int16_t *)(snap_buf + (size_t)k * 4), m);
        if (snap_rx.cvbs.locked && snap_rx.cvbs.field == 0 && !forced) {
            snap_rx.cvbs.field = 1; /* a snapshot holds no usable vertical sync: draw from the first locked line */
            snap_rx.cvbs.first_k[0] = 0;
            snap_rx.cvbs.cur_k = 0;
            forced = 1;
        }
    }
    return snap_rx.cvbs.locked ? (int)snap_rx.cvbs.lines_rendered : 0;
}

static void snap_loop(uint8_t *dst)
{
    int fd = open("/dev/fmem", O_RDONLY), roll = 0, ms = 0, strips = 0, tries = 0, y, i;
    if (fd < 0) {
        logf_("analog_view: snapshot: /dev/fmem cannot be opened");
        return;
    }
    memset(dst, 0, (size_t)YUV_STRIDE * YUV_H);
    memset(dst + (size_t)YUV_STRIDE * YUV_H, 128, (size_t)YUV_STRIDE * YUV_H / 2);
    for (;;) {
        int lines;
        if (access(STOP_PATH, F_OK) == 0)
            break;
        tries++;
        if (snap_read(fd) == 0 && (lines = snap_decode()) >= 10) {
            if (lines > 40)
                lines = 40;
            for (i = 0; i < lines; i++) {
                const uint8_t *src = &snap_rx.cvbs.frame[(size_t)(2 * i) * CVBS_OUT_WIDTH];
                for (y = 0; y < 2; y++)
                    memcpy(dst + (size_t)((roll + 2 * i + y) % YUV_H) * YUV_STRIDE, src, YUV_W);
            }
            roll = (roll + 2 * lines) % YUV_H;
            strips++;
        }
        usleep(150000);
        ms += 150;
        if (ms >= 3000) {
            ms = 0;
            logf_("analog_view: snapshot: %d strips painted of %d tries", strips, tries);
        }
    }
    close(fd);
}

/* ---- display thread ---- */

static void *view_thread(void *arg)
{
    struct duss_frame_buffer_s fb[2];
    struct duss_plane_blending_s pb;
    duss_hal_mem_handle_t mem[2];
    void *va[2];
    duss_disp_plane_id_t plane = PLANE_ID;
    char dev[PROP_VALUE_MAX] = {0};
    int v2, i, w = 0, h = 0, waited = 0, mode, yuv;
    uint8_t *img;
    const uint8_t *box;
    phys_fn get_phys = (phys_fn)hal_sym("duss_hal_mem_get_phys_addr");
    blending_fn set_blending = (blending_fn)hal_sym("duss_hal_display_plane_blending_set");
    mem_map_fn mem_map = (mem_map_fn)hal_sym("duss_hal_mem_map");
    mem_sync_fn mem_sync = (mem_sync_fn)hal_sym("duss_hal_mem_sync");
    push_frame_fn push = (push_frame_fn)hal_sym("duss_hal_display_push_frame");
    (void)arg;

    __system_property_get("ro.product.device", dev);
    v2 = strcmp(dev, "pigeon_wm170_gls") == 0;
    logf_("analog_view: start, device %s (v2=%d)", dev, v2);
    if (!set_blending || !mem_map || !mem_sync || !push) {
        logf_("analog_view: missing HAL symbols");
        return NULL;
    }
    while ((!g_ion || !g_disp) && waited < 120000) {
        usleep(100000);
        waited += 100;
    }
    if (!g_ion || !g_disp) {
        logf_("analog_view: GUI handles not seen (ion %p disp %p)", (void *)g_ion, (void *)g_disp);
        return NULL;
    }
    sleep(3); /* let the GUI finish its own display setup */
    logf_("analog_view: ion %p disp %p after %d ms", (void *)g_ion, (void *)g_disp, waited);

    if (duss_hal_display_aquire_plane(g_disp, v2 ? 6 : 0, &plane)) {
        logf_("analog_view: acquire plane failed");
        return NULL;
    }
    memset(&pb, 0, sizeof(pb));
    pb.is_enable = 1;
    pb.blending_alg = 1;
    pb.order = 2;
    pb.voffset = VOFFSET;
    if (set_blending(g_disp, plane, &pb)) {
        logf_("analog_view: blending failed");
        return NULL;
    }
    box = mailbox_open();
    mode = box ? MODE_NV12 : read_mode(); /* live frames are 720x576 luma: NV12 window */
    yuv = mode != MODE_RGBA;
    if (yuv) {
        /* 720x576 picture centred in the 1440x810 window, no scaling. */
        pb.hoffset = (FB_W - YUV_W) / 2;
        pb.voffset = VOFFSET + (FB_H - YUV_H) / 2;
        if (set_blending(g_disp, plane, &pb)) {
            logf_("analog_view: blending (yuv window) failed");
            return NULL;
        }
    }
    for (i = 0; i < 2; i++) {
        void *pa = NULL;
        if (duss_hal_mem_alloc(g_ion, &mem[i], FB_BYTES, 0x400, 0, 0x17) || mem_map(mem[i], &va[i])) {
            logf_("analog_view: ion buffer %d failed", i);
            return NULL;
        }
        if (get_phys)
            get_phys(mem[i], &pa);
        logf_("analog_view: ion buffer %d virt %p phys %p", i, va[i], pa);
        memset(&fb[i], 0, sizeof(fb[i]));
        fb[i].buffer = mem[i];
        fb[i].frame_id = (uint32_t)i;
        if (!yuv) {
            fb[i].pixel_format = v2 ? PIXFMT_RGBA8888_GOGGLES_V2 : PIXFMT_RGBA8888;
            fb[i].width = FB_W;
            fb[i].height = FB_H;
            fb[i].plane_count = 1;
            fb[i].planes[0].bytes_per_line = FB_W * 4;
            fb[i].planes[0].plane_height = FB_H;
            fb[i].planes[0].bytes_written = FB_BYTES;
        } else {
            fb[i].pixel_format = mode == MODE_NV12 ? PIXFMT_YUV8_SP420 : PIXFMT_SINGLE_PLANE_8BIT;
            fb[i].width = YUV_W;
            fb[i].height = YUV_H;
            fb[i].planes[0].bytes_per_line = YUV_STRIDE;
            fb[i].planes[0].plane_height = YUV_H;
            fb[i].planes[0].bytes_written = YUV_STRIDE * YUV_H;
            fb[i].plane_count = 1;
            if (mode == MODE_NV12) {
                fb[i].planes[1].bytes_per_line = YUV_STRIDE;
                fb[i].planes[1].offset = YUV_STRIDE * YUV_H;
                fb[i].planes[1].plane_height = YUV_H / 2;
                fb[i].planes[1].bytes_written = YUV_STRIDE * YUV_H / 2;
                fb[i].plane_count = 2;
            }
        }
    }

    img = read_pgm(IMAGE_PATH, &w, &h);
    if (!img) {
        img = make_pattern(&w, &h);
        logf_("analog_view: %s not found, using test pattern", IMAGE_PATH);
    }
    if (yuv)
        draw_luma(va[1], img, w, h, mode == MODE_NV12);
    else
        draw_grey(va[1], img, w, h);
    logf_("analog_view: mode %s, picture %dx%d", mode_name[mode], w, h);
    free(img);

    memcpy(va[0], va[1], FB_BYTES);
    mem_sync(mem[0], 1);
    logf_("analog_view: push_frame -> %d", push(g_disp, plane, &fb[0]));

    if (box) {
        /* keep the plane up and follow the radio; frames are written straight into the displayed buffer */
        unlink(STOP_PATH);
        logf_("analog_view: %s mode, stop with: touch %s", g_snap ? "snapshot" : "live", STOP_PATH);
        if (g_snap)
            snap_loop(va[0]);
        else
            live_loop(box, va[0], mem_sync, mem[0]);
    } else {
        sleep(ANALOG_VIEW_SECONDS);
    }
    pb.is_enable = 0; /* hide the plane again; it stays acquired */
    logf_("analog_view: done, plane disabled -> %d", set_blending(g_disp, plane, &pb));
    return NULL;
}

__attribute__((constructor)) static void analog_view_init(void)
{
    pthread_t t;
    pthread_create(&t, NULL, view_thread, NULL);
    pthread_detach(t);
}
