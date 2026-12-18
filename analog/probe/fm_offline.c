/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fm_offline: decode a raw /dev/analog_fm capture (int16 LE) with the real cvbs_decoder on the host
 * and write 24-bit RGB PNG snapshots (from NV12 Y + CbCr) + a contact sheet, so both luma sharpness
 * and PAL/NTSC colour quality can be inspected before deploying.
 *
 *   fm_offline FILE.raw fs_hz pal|ntsc OUT_PREFIX [sheet_fields=12]
 *
 * Writes OUT_PREFIX_sheet.png (contact sheet of evenly spaced fields) and OUT_PREFIX_fNN.png for
 * three individual fields (25 %, 50 %, 75 % of the capture), plus the decoder statistics.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_decoder.h"

#define MAXF 400
static uint8_t *g_rgb[MAXF];
static int g_h[MAXF];
static int g_n;
static cvbs_decoder_t g_d;

static uint8_t clamp_u8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void nv12_to_rgb24(const uint8_t *y_plane, const uint8_t *uv_plane, int w, int h, uint8_t *rgb)
{
    for (int y = 0; y < h; y++) {
        const uint8_t *yr = y_plane + (size_t)y * (size_t)w;
        const uint8_t *uvr = uv_plane + (size_t)(y >> 1) * (size_t)w;
        uint8_t *dst = rgb + (size_t)y * (size_t)w * 3u;
        for (int x = 0; x < w; x++) {
            int Y = (int)yr[x];
            int Cb = (int)uvr[x & ~1] - 128;
            int Cr = (int)uvr[(x & ~1) + 1] - 128;
            int r = Y + ((359 * Cr + 128) >> 8);
            int g = Y - ((88 * Cb + 183 * Cr + 128) >> 8);
            int b = Y + ((454 * Cb + 128) >> 8);
            dst[3 * x + 0] = clamp_u8(r);
            dst[3 * x + 1] = clamp_u8(g);
            dst[3 * x + 2] = clamp_u8(b);
        }
    }
}

static void on_field(const uint8_t *luma, int w, int h, void *u)
{
    (void)u;
    if (g_n < MAXF && w == CVBS_OUT_WIDTH) {
        g_rgb[g_n] = malloc((size_t)w * (size_t)h * 3u);
        nv12_to_rgb24(luma, g_d.frame_uv, w, h, g_rgb[g_n]);
        g_h[g_n++] = h;
    }
}

/* ---- minimal 24-bit RGB PNG (stored deflate) ---- */
static uint32_t crc_tab[256];
static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
        crc_tab[n] = c;
    }
}
static uint32_t crc_upd(uint32_t c, const uint8_t *p, size_t n)
{
    while (n--)
        c = crc_tab[(c ^ *p++) & 255] ^ (c >> 8);
    return c;
}
static void put32(FILE *f, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    fwrite(b, 1, 4, f);
}
static void chunk(FILE *f, const char *t, const uint8_t *d, size_t n)
{
    uint32_t c = crc_upd(0xffffffffu, (const uint8_t *)t, 4);
    put32(f, (uint32_t)n);
    fwrite(t, 1, 4, f);
    if (n)
        fwrite(d, 1, n, f);
    c = crc_upd(c, d, n) ^ 0xffffffffu;
    put32(f, c);
}
static void write_png_rgb(const char *path, const uint8_t *rgb, int w, int h)
{
    size_t stride = (size_t)w * 3u;
    size_t raw_n = (stride + 1u) * (size_t)h, pos = 0, zn;
    uint8_t *raw = malloc(raw_n), *z;
    uint32_t a = 1, b = 0;
    FILE *f = fopen(path, "wb");
    uint8_t ihdr[13] = {
        (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
        (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
        8, 2 /* 24-bit RGB */, 0, 0, 0
    };
    for (int y = 0; y < h; y++) {
        raw[(size_t)y * (stride + 1u)] = 0;
        memcpy(raw + (size_t)y * (stride + 1u) + 1u, rgb + (size_t)y * stride, stride);
    }
    zn = 2 + raw_n + 5 * (raw_n / 65535 + 1) + 4;
    z = malloc(zn);
    z[0] = 0x78;
    z[1] = 0x01;
    size_t o = 2;
    while (pos < raw_n) {
        size_t n = raw_n - pos > 65535 ? 65535 : raw_n - pos;
        z[o++] = pos + n == raw_n;
        z[o++] = (uint8_t)n;
        z[o++] = (uint8_t)(n >> 8);
        z[o++] = (uint8_t)~n;
        z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, raw + pos, n);
        o += n;
        pos += n;
    }
    for (size_t i = 0; i < raw_n; i++) {
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    z[o++] = (uint8_t)(b >> 8);
    z[o++] = (uint8_t)b;
    z[o++] = (uint8_t)(a >> 8);
    z[o++] = (uint8_t)a;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, o);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
}

int main(int argc, char **argv)
{
    FILE *f;
    long sz;
    int16_t *v;
    int fs, sheet_n = argc > 5 ? atoi(argv[5]) : 12;
    cvbs_standard_t std;
    char path[512];

    if (argc < 5) {
        fprintf(stderr, "usage: %s FILE.raw fs_hz pal|ntsc OUT_PREFIX [sheet_fields]\n", argv[0]);
        return 2;
    }
    crc_init();
    fs = atoi(argv[2]);
    if (fs < 250)
        return 2;
    std = strcmp(argv[3], "ntsc") == 0 ? CVBS_NTSC : CVBS_PAL;
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz % 2) {
        fclose(f);
        return 1;
    }
    v = malloc((size_t)sz);
    if (!v || fread(v, 1, (size_t)sz, f) != (size_t)sz)
        return 1;
    fclose(f);

    cvbs_decoder_init(&g_d, fs, std, on_field, NULL);
    cvbs_decoder_set_low_latency(&g_d, 1, NULL);
    {
        long n = sz / 2, i = 0, gaps = 0;
        long longest = 0, long_runs = 0, long_samples = 0;
        const long five_ms = fs / 200 + (fs % 200 != 0);
        for (long j = 0; j < n;) {
            if (v[j] != CVBS_GAP_SAMPLE) {
                j++;
                continue;
            }
            long start = j;
            while (j < n && v[j] == CVBS_GAP_SAMPLE)
                j++;
            long length = j - start;
            gaps += length;
            if (length > longest)
                longest = length;
            if (length >= five_ms) {
                long_runs++;
                long_samples += length;
            }
        }
        while (i < n) {
            int c = (int)(n - i > fs / 250 ? fs / 250 : n - i);
            cvbs_decoder_process(&g_d, v + i, c);
            i += c;
        }
        printf("%s: %.3f s, gap samples %.1f%%\n", argv[1], (double)n / fs, 100.0 * (double)gaps / (double)n);
        printf("non-gap %.3f s, longest gap %.2f ms, gaps >=5 ms: %ld (%.1f%% of gap samples)\n",
               (double)(n - gaps) / fs, 1000.0 * (double)longest / fs, long_runs,
               gaps ? 100.0 * (double)long_samples / (double)gaps : 0.0);
    }
    printf("fields=%u(on_frame=%d) lines=%u coasted=%u relocks=%u lock_losses=%u false_vsync=%u relearns=%u "
           "locked=%d color_locked=%d color_lines=%u lv=%d tip=%d blank=%d\n",
           g_d.fields, g_n, g_d.lines_rendered, g_d.coasted_lines, g_d.relocks, g_d.lock_losses,
           g_d.false_vsyncs, g_d.relearns, g_d.locked, g_d.color_locked, g_d.color_lines,
           g_d.levels_valid, g_d.tip, g_d.blank);
    if (g_n < 2)
        return 0;

    /* contact sheet: 4 columns, each field shown at 360 x 240 RGB */
    {
        int cols = 4, rows = (sheet_n + cols - 1) / cols, tw = 360, th = 240;
        uint8_t *sh = calloc((size_t)(cols * tw) * (size_t)(rows * th) * 3u, 1);
        for (int i = 0; i < sheet_n; i++) {
            int fi = (int)((long)i * (g_n - 1) / (sheet_n > 1 ? sheet_n - 1 : 1));
            int h = g_h[fi], cx = (i % cols) * tw, cy = (i / cols) * th;
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++) {
                    int sy = y * h / th, sx = x * 2;
                    const uint8_t *p0 = &g_rgb[fi][((size_t)sy * 720u + (size_t)sx) * 3u];
                    const uint8_t *p1 = &g_rgb[fi][((size_t)sy * 720u + (size_t)sx + 1u) * 3u];
                    uint8_t *dst = &sh[((size_t)(cy + y) * (size_t)(cols * tw) + (size_t)(cx + x)) * 3u];
                    dst[0] = (uint8_t)(((int)p0[0] + (int)p1[0]) >> 1);
                    dst[1] = (uint8_t)(((int)p0[1] + (int)p1[1]) >> 1);
                    dst[2] = (uint8_t)(((int)p0[2] + (int)p1[2]) >> 1);
                }
        }
        snprintf(path, sizeof path, "%s_sheet.png", argv[4]);
        write_png_rgb(path, sh, cols * tw, rows * th);
        printf("wrote %s\n", path);
        free(sh);
    }
    for (int q = 1; q <= 3; q++) {
        int fi = g_n * q / 4;
        snprintf(path, sizeof path, "%s_f%d.png", argv[4], q);
        write_png_rgb(path, g_rgb[fi], 720, g_h[fi]);
        printf("wrote %s (field %d, 720x%d)\n", path, fi, g_h[fi]);
    }
    return 0;
}
