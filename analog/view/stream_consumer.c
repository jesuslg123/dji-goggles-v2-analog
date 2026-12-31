/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * stream_consumer.c: Linux-side consumer for the Phase 4 video_ring_t in 0x0B6E0000.
 *
 * Maps the 7.68 MB/s int8 baseband video ring via /dev/mem, decodes NTSC/PAL fields in
 * low-latency mode (cvbs_decoder), and optionally records raw 8-bit luma frames (Y8,
 * 720x480 or 720x576) for conversion to MP4 via ffmpeg:
 *   ffmpeg -f rawvideo -pix_fmt gray -s 720x480 -r 60 -i out.y8 -c:v libx264 out.mp4
 *
 * --dsp reads the records of the XC4500 live loop instead (xc_feed.h) and reports the CPU time.
 * It keeps that loop running, and stops it at the end.
 */
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "cvbs_decoder.h"
#include "video_ring.h"
#include "xc_feed.h"
#include "xc_park.h"

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

static cvbs_decoder_t g_cvbs;

struct rec_ctx {
    FILE *fp;
    uint32_t frames;
    uint32_t every; /* record one field out of this many */
};

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    struct rec_ctx *r = (struct rec_ctx *)user;
    if (r->fp && r->frames % r->every == 0)
        fwrite(luma, 1, (size_t)w * (size_t)h, r->fp);
    r->frames++;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static volatile sig_atomic_t g_quit;

static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

static double cpu_sec(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) +
           (double)(u.ru_utime.tv_usec + u.ru_stime.tv_usec) * 1e-6;
}

static int run_dsp(double duration, cvbs_standard_t std, struct rec_ctx *rec)
{
    static xc_feed_reader_t feed;
    static int16_t vid[4 * XC_FEED_FS_HZ / 1000]; /* 4 ms, as in the viewer */
    volatile uint32_t *watch, *stop, *hold;
    xc_park_t park = {0};
    uint8_t *map;
    uint64_t samples = 0, last_samples = 0;
    double t0, t_last, c_last, first = 0, last_data = 0;
    uint32_t last_frames = 0, most_behind = 0;
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);

    if (fd < 0) {
        fprintf(stderr, "error: open(/dev/mem): %s\n", strerror(errno));
        return 1;
    }
    map = mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)XC_FEED_PHYS);
    close(fd);
    if (map == MAP_FAILED) {
        fprintf(stderr, "error: mmap: %s\n", strerror(errno));
        return 1;
    }
    watch = (volatile uint32_t *)(void *)(map + XC_FEED_WATCH_OFF);
    stop = (volatile uint32_t *)(void *)(map + XC_FEED_STOP_OFF);
    hold = (volatile uint32_t *)(void *)(map + XC_FEED_HOLD_OFF);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (cvbs_decoder_init(&g_cvbs, (int32_t)XC_FEED_FS_HZ, std, on_field, rec) != 0) {
        munmap(map, XC_FEED_MAP_BYTES);
        return 1;
    }
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);
    setpriority(PRIO_PROCESS, 0, -12);
    xc_feed_attach(&feed, map, (volatile uint32_t *)(void *)(map + XC_FEED_COUNT_OFF));
    printf("dsp: attached\n");
    fflush(stdout);
    t0 = t_last = now_sec();
    c_last = cpu_sec();
    while (!g_quit && now_sec() - t0 < duration) {
        uint32_t got, behind;
        double t;

        *watch = 0; /* the DSP loop ends by itself when nobody clears this */
        *hold = xc_park_step(&park, feed.records, *feed.started, g_cvbs.locked);
        got = xc_feed_pull(&feed, vid, sizeof(vid) / sizeof(vid[0]));
        t = now_sec();
        if (got) {
            if (samples == 0)
                first = t;
            last_data = t;
            samples += got;
            cvbs_decoder_process(&g_cvbs, vid, (int)got);
            behind = *feed.started - feed.next;
            if (behind < 0x80000000u && behind > most_behind)
                most_behind = behind;
        } else {
            usleep(300);
        }
        t = now_sec();
        if (t - t_last >= 1.0) {
            double c = cpu_sec();
            printf("dsp: t=%.1f rate=%.3f MS/s fields=%.1f/s cpu=%.0f%% behind=%.1fms locked=%d "
                   "color=%d relocks=%u missing=%u overruns=%u skipped=%u power=%u hold=%d "
                   "holds=%u lows=%u blinds=%u\n",
                   t - t0, (double)(samples - last_samples) / (t - t_last) / 1e6,
                   (rec->frames - last_frames) / (t - t_last), 100.0 * (c - c_last) / (t - t_last),
                   most_behind / 120.0, g_cvbs.locked, g_cvbs.color_locked, g_cvbs.relocks,
                   feed.clock.missing, feed.overruns, feed.skipped, park.power, park.hold,
                   park.holds, park.lows, park.blinds);
            fflush(stdout);
            t_last = t;
            c_last = c;
            last_samples = samples;
            last_frames = rec->frames;
            most_behind = 0;
        }
    }
    *stop = 1;
    printf("dsp: done samples=%llu in %.2f s fields=%u cpu=%.2f s missing=%u pauses=%u laps=%u "
           "overruns=%u skipped=%u\n",
           (unsigned long long)samples, last_data - first, rec->frames, cpu_sec(), feed.clock.missing,
           feed.clock.pauses, feed.clock.laps, feed.overruns, feed.skipped);
    munmap(map, XC_FEED_MAP_BYTES);
    return samples == 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [--seconds N] [--pal|--ntsc] [--record out.y8] [--every N] "
            "[--addr 0x0B6E0000 | --dsp]\n",
            prog);
}

int main(int argc, char **argv)
{
    uint32_t phys_addr = VRING_DEFAULT_PHYS_ADDR;
    double duration = 5.0;
    cvbs_standard_t std = CVBS_NTSC;
    const char *rec_path = NULL;
    int fd, i, dsp = 0;
    uint32_t every = 1;
    void *map;
    video_ring_consumer_t cons;
    struct rec_ctx rec;
    static int16_t vid[4096];
    double t0, t_last;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--pal") == 0) {
            std = CVBS_PAL;
        } else if (strcmp(argv[i], "--ntsc") == 0) {
            std = CVBS_NTSC;
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            duration = atof(argv[++i]);
        } else if (strcmp(argv[i], "--record") == 0 && i + 1 < argc) {
            rec_path = argv[++i];
        } else if (strcmp(argv[i], "--every") == 0 && i + 1 < argc && atoi(argv[i + 1]) > 0) {
            every = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--dsp") == 0) {
            dsp = 1;
        } else if (strcmp(argv[i], "--addr") == 0 && i + 1 < argc) {
            phys_addr = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (dsp) {
        int rc;
        memset(&rec, 0, sizeof(rec));
        rec.every = every;
        if (rec_path && !(rec.fp = fopen(rec_path, "wb"))) {
            fprintf(stderr, "error: fopen(%s): %s\n", rec_path, strerror(errno));
            return 1;
        }
        rc = run_dsp(duration, std, &rec);
        if (rec.fp)
            fclose(rec.fp);
        return rc;
    }

    if (phys_addr < VRING_DEFAULT_PHYS_ADDR || phys_addr > VRING_DDR_END - VRING_TOTAL_BYTES || (phys_addr & 4095u) != 0) {
        fprintf(stderr, "error: addr 0x%08X must be 4KB-aligned inside 0x0B6E0000..0x0B7D9000\n",
                phys_addr);
        return 2;
    }

    fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "error: open(/dev/mem): %s\n", strerror(errno));
        return 1;
    }
    map = mmap(NULL, VRING_TOTAL_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)phys_addr);
    close(fd);
    if (map == MAP_FAILED) {
        fprintf(stderr, "error: mmap(0x%08X, %u): %s\n", phys_addr, VRING_TOTAL_BYTES,
                strerror(errno));
        return 1;
    }

    if (vring_consumer_attach(&cons, map) != 0) {
        fprintf(stderr, "error: no active video_ring (VRIN magic) at 0x%08X\n", phys_addr);
        munmap(map, VRING_TOTAL_BYTES);
        return 1;
    }

    memset(&rec, 0, sizeof(rec));
    rec.every = every;
    if (rec_path) {
        rec.fp = fopen(rec_path, "wb");
        if (!rec.fp) {
            fprintf(stderr, "error: fopen(%s): %s\n", rec_path, strerror(errno));
            munmap(map, VRING_TOTAL_BYTES);
            return 1;
        }
    }

    if (cvbs_decoder_init(&g_cvbs, (int32_t)cons.hdr->fs_hz, std, on_field, &rec) != 0) {
        fprintf(stderr, "error: cvbs_decoder_init(fs=%u)\n", cons.hdr->fs_hz);
        if (rec.fp)
            fclose(rec.fp);
        munmap(map, VRING_TOTAL_BYTES);
        return 1;
    }
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

    printf("stream_consumer: attached at 0x%08X (fs=%u Hz, %s, %.1f s)\n", phys_addr,
           cons.hdr->fs_hz, std == CVBS_PAL ? "PAL" : "NTSC", duration);

    t0 = t_last = now_sec();
    while (now_sec() - t0 < duration) {
        uint32_t got = vring_consumer_pull_i16(&cons, vid, 4096);
        if (got > 0) {
            cvbs_decoder_process(&g_cvbs, vid, (int)got);
        } else {
            usleep(200);
        }
        if (now_sec() - t_last >= 1.0) {
            t_last = now_sec();
            printf("  t=%.1fs fields=%u locked=%d progressive=%d overruns=%u hb=%u\n",
                   t_last - t0, rec.frames, g_cvbs.locked, g_cvbs.progressive, cons.overruns,
                   cons.hdr->heartbeat);
        }
    }

    printf("done: %u fields in %.2f s (%.1f fps), overruns=%u\n", rec.frames, now_sec() - t0,
           (double)rec.frames / (now_sec() - t0), cons.overruns);
    if (rec.fp)
        fclose(rec.fp);
    munmap(map, VRING_TOTAL_BYTES);
    return 0;
}
