/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * iq_find: scan memory dumps for regions that look like complex baseband (IQ) samples.
 *
 *   iq_find [-w bytes] [-f s16|s8] [-s Hz] [-a] file...
 *
 * Files named s<snap>_dsp_mem_<HEXADDR>_<KB>.bin (as written by iq_probe.sh) are grouped
 * by address; with two or more snapshots of a region, windows that changed between
 * snapshots are marked "live". Other file names are scanned on their own, base 0.
 *
 * Per window the samples are read as interleaved I,Q and classified:
 *   gauss      complex-Gaussian-like (OFDM link or receiver noise): |z|^4 / (|z|^2)^2 ~ 2
 *   const-env  constant envelope (FM analog video, a CW tone): ratio ~ 1
 *   tone-table const-env with a perfectly regular phase step: FFT twiddles, oscillator
 *              tables. Expected to be static; a live one would be a real tone.
 * Windows that fail basic IQ plausibility (zero mean, equal I/Q power, low I/Q
 * correlation, sane level, few zeros) are not reported.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FILES 256
#define MAX_SNAP 8

enum cls { C_NONE = 0, C_GAUSS, C_CONST, C_TABLE };
static const char *cls_name[] = {"-", "gauss", "const-env", "tone-table"};

typedef struct {
    uint32_t addr;
    uint32_t len;
    enum cls cls;
    double live;     /* fraction of 32-bit words that changed between snapshots */
    double std;      /* RMS of I and Q */
    double env;      /* |z|^4 / (|z|^2)^2 */
    double freq;     /* mean phase step as a fraction of fs (-0.5..0.5) */
    int windows;
} iq_run_t;

typedef struct {
    int win;      /* bytes */
    int s8;       /* 8-bit samples instead of 16-bit */
    double fs;    /* for reporting only */
    int show_all; /* also list static runs */
} iq_opts_t;

typedef struct {
    enum cls cls;
    double std, env, freq;
} win_stats_t;

static double sample(const uint8_t *p, int s8, int idx)
{
    if (s8)
        return (double)(int8_t)p[idx];
    return (double)(int16_t)(p[2 * idx] | (p[2 * idx + 1] << 8));
}

static win_stats_t analyse_window(const uint8_t *p, int bytes, int s8)
{
    win_stats_t w = {C_NONE, 0, 0, 0};
    int n = bytes / (s8 ? 2 : 4);
    double si = 0, sq = 0, sii = 0, sqq = 0, siq = 0, m2 = 0, m4 = 0;
    double pr = 0, pim = 0, inc_r = 0, inc_i = 0, inc_abs = 0;
    double pi_ = 0, pq_ = 0, vi, vq, ci, cq, corr, mi, mq, ratio;
    int zeros = 0, k;

    if (n < 64)
        return w;
    for (k = 0; k < n; k++) {
        double i = sample(p, s8, 2 * k), q = sample(p, s8, 2 * k + 1);
        double a2 = i * i + q * q;
        si += i;
        sq += q;
        sii += i * i;
        sqq += q * q;
        siq += i * q;
        m2 += a2;
        m4 += a2 * a2;
        if (i == 0 && q == 0)
            zeros++;
        if (k > 0) {
            /* z[k] * conj(z[k-1]) */
            pr = i * pi_ + q * pq_;
            pim = q * pi_ - i * pq_;
            inc_r += pr;
            inc_i += pim;
            inc_abs += sqrt(pr * pr + pim * pim);
        }
        pi_ = i;
        pq_ = q;
    }
    mi = si / n;
    mq = sq / n;
    vi = sii / n - mi * mi;
    vq = sqq / n - mq * mq;
    ci = sqrt(vi > 0 ? vi : 0);
    cq = sqrt(vq > 0 ? vq : 0);
    w.std = sqrt((vi + vq) / 2);
    m2 /= n;
    m4 /= n;
    w.env = m2 > 0 ? m4 / (m2 * m2) : 0;
    w.freq = atan2(inc_i, inc_r) / (2 * M_PI);

    /* --- plausibility --- */
    {
        double lo = s8 ? 2 : 8, hi = s8 ? 75 : 12000; /* AGC keeps real IQ well below full scale; high-entropy code sits at ~14000-16000 */
        if (ci < lo || cq < lo || ci > hi || cq > hi)
            return w;
    }
    ratio = vi < vq ? vi / vq : vq / vi;
    if (ratio < 0.6)
        return w;
    corr = (siq / n - mi * mq) / (ci * cq);
    if (fabs(corr) > 0.25)
        return w;
    if (fabs(mi) > 0.25 * ci || fabs(mq) > 0.25 * cq)
        return w;
    if (zeros > n / 5)
        return w;

    /* --- class --- */
    if (w.env >= 1.6 && w.env <= 2.6) {
        w.cls = C_GAUSS;
    } else if (w.env >= 0.9 && w.env <= 1.35) {
        /* Regularity of the phase step: |sum| / sum|.| == 1 for a perfect tone. */
        double reg = inc_abs > 0 ? sqrt(inc_r * inc_r + inc_i * inc_i) / inc_abs : 0;
        w.cls = (reg > 0.999) ? C_TABLE : C_CONST;
    }
    return w;
}

static double live_fraction(const uint8_t *const *snap, int nsnap, uint32_t off, int bytes)
{
    int words = bytes / 4, changed = 0, k, s;
    if (nsnap < 2)
        return -1;
    for (k = 0; k < words; k++) {
        uint32_t a, b;
        memcpy(&a, snap[0] + off + 4 * k, 4);
        for (s = 1; s < nsnap; s++) {
            memcpy(&b, snap[s] + off + 4 * k, 4);
            if (a != b) {
                changed++;
                break;
            }
        }
    }
    return (double)changed / words;
}

/*
 * Scan one region (nsnap snapshots of len bytes at base). Writes up to max runs.
 * Returns the number of runs.
 */
int iq_scan_region(const uint8_t *const *snap, int nsnap, uint32_t len, uint32_t base,
                   const iq_opts_t *o, iq_run_t *runs, int max)
{
    int nr = 0;
    uint32_t step = (uint32_t)o->win / 2, off;
    iq_run_t cur;
    int open = 0;

    for (off = 0; off + (uint32_t)o->win <= len; off += step) {
        win_stats_t w = analyse_window(snap[0] + off, o->win, o->s8);
        double lv;
        if (w.cls == C_NONE) {
            if (open && nr < max)
                runs[nr++] = cur;
            open = 0;
            continue;
        }
        lv = live_fraction(snap, nsnap, off, o->win);
        if (open && cur.cls == w.cls && cur.addr + cur.len >= base + off) {
            cur.len = base + off + (uint32_t)o->win - cur.addr;
            cur.live += (lv - cur.live) / (cur.windows + 1);
            cur.std += (w.std - cur.std) / (cur.windows + 1);
            cur.env += (w.env - cur.env) / (cur.windows + 1);
            cur.freq += (w.freq - cur.freq) / (cur.windows + 1);
            cur.windows++;
        } else {
            if (open && nr < max)
                runs[nr++] = cur;
            cur.addr = base + off;
            cur.len = (uint32_t)o->win;
            cur.cls = w.cls;
            cur.live = lv;
            cur.std = w.std;
            cur.env = w.env;
            cur.freq = w.freq;
            cur.windows = 1;
            open = 1;
        }
    }
    if (open && nr < max)
        runs[nr++] = cur;
    return nr;
}

#ifndef IQ_FIND_NO_MAIN

typedef struct {
    char path[512];
    uint32_t addr;
    int snap;
    int grouped;
} file_t;

static uint8_t *load(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long sz;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(sz > 0 ? (size_t)sz : 1);
    if (buf && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *len = (uint32_t)sz;
    return buf;
}

static int cmp_run(const void *a, const void *b)
{
    const iq_run_t *x = a, *y = b;
    if ((x->live > 0.05) != (y->live > 0.05))
        return (y->live > 0.05) - (x->live > 0.05);
    return (y->len > x->len) - (y->len < x->len);
}

static void print_runs(const char *label, iq_run_t *runs, int nr, const iq_opts_t *o)
{
    int k, shown = 0;
    qsort(runs, (size_t)nr, sizeof(*runs), cmp_run);
    for (k = 0; k < nr; k++) {
        const iq_run_t *r = &runs[k];
        int live = r->live > 0.05;
        if (!o->show_all && r->live >= 0 && !live)
            continue;
        if (!shown++)
            printf("%s\n  %-10s %-8s %-10s %6s %8s %6s %10s\n", label, "addr", "bytes",
                   "class", "live", "rms", "env", "freq");
        printf("  0x%08x %-8u %-10s %5.0f%% %8.1f %6.2f ", r->addr, r->len, cls_name[r->cls],
               r->live < 0 ? -1.0 : 100 * r->live, r->std, r->env);
        if (o->fs > 0)
            printf("%+9.3f MHz\n", r->freq * o->fs / 1e6);
        else
            printf("%+9.4f fs\n", r->freq);
    }
    if (!shown)
        printf("%s\n  no %scandidates\n", label, o->show_all ? "" : "live ");
}

int main(int argc, char **argv)
{
    static file_t files[MAX_FILES];
    static iq_run_t runs[4096];
    iq_opts_t o = {2048, 0, 0, 0};
    int nf = 0, k, j;

    for (k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "-w") && k + 1 < argc)
            o.win = atoi(argv[++k]);
        else if (!strcmp(argv[k], "-f") && k + 1 < argc)
            o.s8 = !strcmp(argv[++k], "s8");
        else if (!strcmp(argv[k], "-s") && k + 1 < argc)
            o.fs = atof(argv[++k]);
        else if (!strcmp(argv[k], "-a"))
            o.show_all = 1;
        else if (argv[k][0] == '-') {
            fprintf(stderr, "usage: %s [-w bytes] [-f s16|s8] [-s fs_hz] [-a] file...\n", argv[0]);
            return 2;
        } else if (nf < MAX_FILES) {
            const char *b = strrchr(argv[k], '/');
            unsigned snap, addr;
            file_t *f = &files[nf++];
            snprintf(f->path, sizeof(f->path), "%s", argv[k]);
            b = b ? b + 1 : argv[k];
            if (sscanf(b, "s%u_dsp_mem_%x_", &snap, &addr) == 2 && snap < MAX_SNAP) {
                f->snap = (int)snap;
                f->addr = addr;
                f->grouped = 1;
            }
        }
    }
    if (nf == 0 || o.win < 256 || o.win % 4) {
        fprintf(stderr, "usage: %s [-w bytes] [-f s16|s8] [-s fs_hz] [-a] file...\n", argv[0]);
        return 2;
    }

    for (k = 0; k < nf; k++) {
        const uint8_t *snap[MAX_SNAP];
        uint8_t *own[MAX_SNAP];
        uint32_t len = 0, l;
        int ns = 0, nr;
        char label[600];

        if (files[k].grouped < 0)
            continue; /* already handled with its group */
        own[ns] = load(files[k].path, &len);
        if (!own[ns]) {
            fprintf(stderr, "cannot read %s\n", files[k].path);
            continue;
        }
        snap[ns] = own[ns];
        ns++;
        if (files[k].grouped) {
            for (j = k + 1; j < nf && ns < MAX_SNAP; j++) {
                if (files[j].grouped == 1 && files[j].addr == files[k].addr) {
                    own[ns] = load(files[j].path, &l);
                    if (own[ns] && l == len) {
                        snap[ns] = own[ns];
                        ns++;
                    } else {
                        free(own[ns]);
                    }
                    files[j].grouped = -1;
                }
            }
            snprintf(label, sizeof(label), "region 0x%08x (%u KB, %d snapshot%s)", files[k].addr,
                     len / 1024, ns, ns > 1 ? "s" : "");
        } else {
            snprintf(label, sizeof(label), "%s (%u bytes)", files[k].path, len);
        }
        nr = iq_scan_region(snap, ns, len, files[k].grouped ? files[k].addr : 0, &o, runs, 4096);
        print_runs(label, runs, nr, &o);
        for (j = 0; j < ns; j++)
            free(own[j]);
    }
    return 0;
}
#endif
