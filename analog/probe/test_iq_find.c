/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Synthetic check for iq_find: two "snapshots" of a 256 KB memory region with
 * decoys (code-like bytes, zeros, a small-int table, an FFT twiddle table, a static
 * Gaussian block) and two live buffers (Gaussian OFDM-like, FM analog IQ).
 */
#define IQ_FIND_NO_MAIN
#include "iq_find.c"

#include "gen_signal.h"

#define REGION (256 * 1024)
#define BASE 0xF8800000u

static int failures;
#define CHECK(c, ...)                                     \
    do {                                                  \
        printf((c) ? "  ok    " : "  FAIL  ");            \
        printf(__VA_ARGS__);                              \
        printf("\n");                                     \
        if (!(c))                                         \
            failures++;                                   \
    } while (0)

static uint32_t rng = 1;
static uint32_t xr(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static double gauss(void)
{
    double u1 = (xr() + 0.5) / 4294967296.0, u2 = (xr() + 0.5) / 4294967296.0;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}
static void put16(uint8_t *p, int idx, double v)
{
    long x = lrint(v);
    if (x > 32767) x = 32767;
    if (x < -32768) x = -32768;
    p[2 * idx] = (uint8_t)(x & 0xff);
    p[2 * idx + 1] = (uint8_t)((x >> 8) & 0xff);
}

static void fill_gauss(uint8_t *p, int bytes, double rms)
{
    int k;
    for (k = 0; k < bytes / 2; k++)
        put16(p, k, rms * gauss());
}

static void fill_fm(uint8_t *p, int bytes, gen_t *g)
{
    static int16_t iq[65536];
    int n = bytes / 4;
    gen_iq(g, iq, n);
    memcpy(p, iq, (size_t)bytes);
}

static void build(uint8_t *m, int snap, gen_t *g)
{
    int k;
    rng = 99; /* identical background in every snapshot */
    for (k = 0; k < 0x8000; k++) /* code-like bytes */
        m[k] = (uint8_t)xr();
    memset(m + 0x8000, 0, 0x8000); /* zeros */
    for (k = 0; k < 0x4000; k++)   /* small-int table */
        put16(m + 0x14000, k, (double)(k % 37) - 5);
    for (k = 0; k < 2048; k++) {   /* FFT twiddles: cos/sin, static */
        put16(m + 0x20000, 2 * k, 16384 * cos(2 * M_PI * k / 2048));
        put16(m + 0x20000, 2 * k + 1, -16384 * sin(2 * M_PI * k / 2048));
    }
    fill_gauss(m + 0x28000, 0x4000, 1500); /* static Gaussian decoy */
    for (k = 0x2c000; k < 0x30000; k++)
        m[k] = (uint8_t)xr();
    for (k = 0x34000; k < REGION; k++)
        m[k] = (uint8_t)xr();

    rng = 1000 + (uint32_t)snap; /* live content differs per snapshot */
    fill_gauss(m + 0x10000, 0x4000, 2000); /* live OFDM-like buffer */
    fill_fm(m + 0x30000, 0x4000, g);       /* live FM analog IQ */
}

static const iq_run_t *find(const iq_run_t *r, int n, uint32_t addr)
{
    int k;
    for (k = 0; k < n; k++)
        if (addr >= r[k].addr && addr < r[k].addr + r[k].len)
            return &r[k];
    return NULL;
}

int main(void)
{
    static uint8_t s0[REGION], s1[REGION];
    static iq_run_t runs[1024];
    const uint8_t *snaps[2] = {s0, s1};
    iq_opts_t o = {2048, 0, 30.72e6, 1};
    gen_t g;
    const iq_run_t *r;
    int n, k, false_pos = 0;

    gen_init(&g, 30.72e6);
    build(s0, 0, &g);
    build(s1, 1, &g);
    n = iq_scan_region(snaps, 2, REGION, BASE, &o, runs, 1024);

    printf("iq_find synthetic region (%d runs)\n", n);
    for (k = 0; k < n; k++)
        printf("        0x%08x %6u %-10s live %3.0f%% rms %7.1f env %.2f\n", runs[k].addr,
               runs[k].len, cls_name[runs[k].cls], 100 * runs[k].live, runs[k].std, runs[k].env);

    r = find(runs, n, BASE + 0x11000);
    CHECK(r && r->cls == C_GAUSS && r->live > 0.9, "live Gaussian buffer found at +0x10000");
    r = find(runs, n, BASE + 0x31000);
    CHECK(r && r->cls == C_CONST && r->live > 0.9, "live FM analog buffer found at +0x30000");
    r = find(runs, n, BASE + 0x29000);
    CHECK(r && r->cls == C_GAUSS && r->live < 0.01, "static Gaussian decoy reported as static");
    r = find(runs, n, BASE + 0x20400);
    CHECK(!r || (r->cls == C_TABLE && r->live < 0.01), "twiddle table not mistaken for live IQ");
    for (k = 0; k < n; k++) {
        uint32_t a = runs[k].addr - BASE;
        int expected = (a >= 0x10000 && a < 0x14000 + 0x800) ||
                       (a >= 0x30000 - 0x800 && a < 0x34000) ||
                       (a >= 0x28000 - 0x800 && a < 0x2c000) ||
                       (a >= 0x20000 - 0x800 && a < 0x22000);
        if (!expected)
            false_pos++;
    }
    CHECK(false_pos == 0, "no candidates in code bytes, zeros or the small-int table (%d)",
          false_pos);

    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
