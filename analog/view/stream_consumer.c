/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * stream_consumer.c: Linux-side consumer for the Phase 4 video_ring_t in 0x0B6E0000.
 *
 * Maps the 7.68 MB/s int8 baseband video ring via /dev/mem, decodes NTSC/PAL fields in
 * low-latency mode (cvbs_decoder), and optionally records raw 8-bit luma frames (Y8,
 * 720x480 or 720x576) for conversion to MP4 via ffmpeg:
 *   ffmpeg -f rawvideo -pix_fmt gray -s 720x480 -r 60 -i out.y8 -c:v libx264 out.mp4
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "cvbs_decoder.h"
#include "video_ring.h"

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

static cvbs_decoder_t g_cvbs;

struct rec_ctx {
    FILE *fp;
    uint32_t frames;
};

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    struct rec_ctx *r = (struct rec_ctx *)user;
    if (r->fp)
        fwrite(luma, 1, (size_t)w * (size_t)h, r->fp);
    r->frames++;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [--seconds N] [--pal|--ntsc] [--record out.y8] [--addr 0x0B6E0000]\n",
            prog);
}

int main(int argc, char **argv)
{
    uint32_t phys_addr = VRING_DEFAULT_PHYS_ADDR;
    double duration = 5.0;
    cvbs_standard_t std = CVBS_NTSC;
    const char *rec_path = NULL;
    int fd, i;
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
        } else if (strcmp(argv[i], "--addr") == 0 && i + 1 < argc) {
            phys_addr = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else {
            usage(argv[0]);
            return 2;
        }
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
