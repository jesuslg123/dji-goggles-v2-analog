/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * cvbs_fast_neon.h: 8 and 16-bit line renderer, included by cvbs_decoder.c.
 *
 * It draws the same picture as the 32-bit code there, to within a few levels of 255, with far
 * fewer operations. The Cortex-A7 handles 64 bits of NEON at a time, so every 32-bit
 * multiply saved counts. decoder_init sets fast_ok when the rate allows it. Lines without colour
 * keep the 32-bit code.
 */
#ifndef CVBS_FAST_NEON_H
#define CVBS_FAST_NEON_H

static inline int16_t q15(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* Sine and cosine in Q15. The table has 1024 steps; the rest of the phase is added as a slope. */
static void sincos_q15(uint32_t phase, int16_t *s, int16_t *c)
{
    int32_t rest = (int32_t)(((phase & 0x3fffffU) >> 8) * 201U) >> 14; /* 2*pi/1024 = 201 in Q15 */
    int32_t sn = lut_sin_q14(phase), cs = lut_cos_q14(phase);
    *s = q15(2 * sn + ((cs * rest) >> 14));
    *c = q15(2 * cs - ((sn * rest) >> 14));
}

/* 0..255 levels. gain_q16 must be below 32768. */
static inline uint8x8_t levels8(int16x8_t v, int16x8_t blank, int16_t gain)
{
    return vqmovun_s16(vqdmulhq_n_s16(vhsubq_s16(v, blank), gain));
}

/*
 * raw[-5 .. n+5] -> chroma c[0 .. n+10], and luma with its peaking as levels lv[0 .. n-1].
 * Same filters as separate_yc. lv needs 16 bytes before it and 24 after.
 */
static void separate_yc_fast(const int16_t *raw, int16_t *c, uint8_t *lv, int n, int m, int32_t nb,
                             int32_t blank, int32_t gain_q16)
{
    int16x8_t before = vdupq_n_s16(0), cur = before, v_blank = vdupq_n_s16(q15(blank));
    int16_t side = q15(2 * nb), gain = (int16_t)gain_q16;
    int i;

    raw -= 5;
    for (i = 0; i < n + 11 + 8; i += 8) {
        int16x8_t x = vld1q_s16(raw + i);
        int16x8_t around = vhaddq_s16(vld1q_s16(raw + i - m), vld1q_s16(raw + i + m));
        int16x8_t chroma = vqrdmulhq_n_s16(vqsubq_s16(x, around), side);
        int16x8_t next = vqsubq_s16(x, chroma), detail;
        vst1q_s16(c + i, chroma);
        /* The peaking needs both neighbours, so it runs one block late. */
        detail = vqsubq_s16(cur, vhaddq_s16(vextq_s16(before, cur, 7), vextq_s16(cur, next, 1)));
        vst1_u8(lv + i - 13, levels8(vqaddq_s16(cur, vqdmulhq_n_s16(detail, 6144)), v_blank, gain));
        before = cur;
        cur = next;
    }
}

/* a + (b - a) * f / 256 */
static inline uint8x8_t blend8(uint8x8_t a, uint8x8_t b, uint8x8_t f)
{
    return vrshrn_n_u16(vmlal_u8(vaddw_u8(vmull_u8(a, vmvn_u8(f)), a), b, f), 8);
}

static inline uint8x8x2_t window16(const uint8_t *p)
{
    uint8x16_t w = vld1q_u8(p);
    uint8x8x2_t r = {{ vget_low_u8(w), vget_high_u8(w) }};
    return r;
}

/* Offsets of eight pixels from the first one, Q8. */
static inline uint16x8_t offsets8(int32_t step_q16, int first)
{
    uint16_t o[8];
    int k;
    for (k = 0; k < 8; k++)
        o[k] = (uint16_t)(((first + k) * step_q16 + 128) >> 8);
    return vld1q_u16(o);
}

static void luma_fast(const uint8_t *lv, int32_t pos, int32_t step_q16, uint8_t *out)
{
    uint16x8_t o0 = offsets8(step_q16, 0), o1 = offsets8(step_q16, 8);
    uint8x8_t one = vdup_n_u8(1);
    int x;

    for (x = 0; x < CVBS_OUT_WIDTH; x += 16, pos += 16 * step_q16) {
        uint8x8x2_t w = window16(lv + (pos >> 16));
        uint16x8_t first = vdupq_n_u16((uint16_t)((pos >> 8) & 255));
        uint16x8_t p0 = vaddq_u16(first, o0), p1 = vaddq_u16(first, o1);
        uint8x8_t i0 = vshrn_n_u16(p0, 8), i1 = vshrn_n_u16(p1, 8);
        uint8x8_t a = blend8(vtbl2_u8(w, i0), vtbl2_u8(w, vadd_u8(i0, one)), vmovn_u16(p0));
        uint8x8_t b = blend8(vtbl2_u8(w, i1), vtbl2_u8(w, vadd_u8(i1, one)), vmovn_u16(p1));
        vst1q_u8(out + x, vcombine_u8(a, b));
    }
}

/* c * sin and c * cos, half of what mix_filter_neon keeps. Two phasors turn 8 samples at a time. */
static void mix_fast(const int16_t *c, int16_t *u, int16_t *v, int count, uint32_t phase, uint32_t step)
{
    int16_t s0[8], c0[8], sr, cr;
    int16x8_t sn, cs;
    int i, k;

    sincos_q15(8U * step, &sr, &cr);
    sn = cs = vdupq_n_s16(0);
    for (i = 0; i < count; i += 8) {
        int16x8_t x = vld1q_s16(c + i), t;
        if (i == 0 || i == CVBS_JOB_RESEED) { /* see cvbs_line_job.h */
            for (k = 0; k < 8; k++)
                sincos_q15(phase + (uint32_t)(i + k) * step, &s0[k], &c0[k]);
            sn = vld1q_s16(s0);
            cs = vld1q_s16(c0);
        }
        vst1q_s16(u + i, vqrdmulhq_s16(x, sn));
        vst1q_s16(v + i, vqrdmulhq_s16(x, cs));
        t = vqaddq_s16(vqrdmulhq_n_s16(sn, cr), vqrdmulhq_n_s16(cs, sr));
        cs = vqsubq_s16(vqrdmulhq_n_s16(cs, cr), vqrdmulhq_n_s16(sn, sr));
        sn = t;
    }
}

/*
 * The 8x4 box as five averages of two samples, 1, 1, 2, 2 and 4 apart, in place.
 * Afterwards x[i + 10] is the mean that filter_chroma_neon gives for x[i].
 */
static void box_fast(int16_t *x, int count)
{
    int16x8_t z = vdupq_n_s16(0), pa = z, pb = z, pc = z, pd = z, pe = z;
    int i;
    for (i = 0; i < count; i += 8) {
        int16x8_t a = vld1q_s16(x + i), b, c, d, e;
        b = vhaddq_s16(a, vextq_s16(pa, a, 7));
        c = vrhaddq_s16(b, vextq_s16(pb, b, 7));
        d = vhaddq_s16(c, vextq_s16(pc, c, 6));
        e = vrhaddq_s16(d, vextq_s16(pd, d, 6));
        vst1q_s16(x + i, vhaddq_s16(e, vextq_s16(pe, e, 4)));
        pa = a; pb = b; pc = c; pd = d; pe = e;
    }
}

/*
 * Optional notch (m = 0: none) and gain, to bytes around 128. The notch treats the edges as
 * image_notch does. x needs m samples free on each side.
 */
static void chroma_bytes(int16_t *x, uint8_t *out, int n, int m, int32_t b_q15, int16_t gain)
{
    uint8x8_t middle = vdup_n_u8(128);
    int i;
    if (!m) {
        for (i = 0; i < n; i += 8)
            vst1_u8(out + i, veor_u8(middle, vreinterpret_u8_s8(vqmovn_s16(
                                 vqrdmulhq_n_s16(vld1q_s16(x + i), gain)))));
        return;
    }
    for (i = 1; i <= m; i++) {
        x[-i] = x[2 * m - i];
        x[n - 1 + i] = x[n - 1 + i - 2 * m];
    }
    for (i = 0; i < n; i += 8) {
        int16x8_t c = vld1q_s16(x + i);
        int16x8_t around = vhaddq_s16(vld1q_s16(x + i - m), vld1q_s16(x + i + m));
        c = vqsubq_s16(c, vqrdmulhq_n_s16(vqsubq_s16(c, around), q15(2 * b_q15)));
        vst1_u8(out + i, veor_u8(middle, vreinterpret_u8_s8(vqmovn_s16(vqrdmulhq_n_s16(c, gain)))));
    }
}

static void uv_fast(const uint8_t *u, const uint8_t *v, int32_t pos, int32_t step_q16,
                    uint8_t *prev_u, uint8_t *prev_v, int comb, uint8_t *out)
{
    uint16x8_t offs = offsets8(2 * step_q16, 0);
    uint8x8_t one = vdup_n_u8(1), lo = vdup_n_u8(16), hi = vdup_n_u8(240);
    int x;

    for (x = 0; x < CVBS_OUT_WIDTH / 2; x += 8, pos += 16 * step_q16) {
        int base = pos >> 16;
        uint16x8_t p = vaddq_u16(vdupq_n_u16((uint16_t)((pos >> 8) & 255)), offs);
        uint8x8_t i = vshrn_n_u16(p, 8), j = vadd_u8(i, one), f = vmovn_u16(p);
        uint8x8x2_t wu = window16(u + base), wv = window16(v + base), uv;
        uint8x8_t cu = blend8(vtbl2_u8(wu, i), vtbl2_u8(wu, j), f);
        uint8x8_t cv = blend8(vtbl2_u8(wv, i), vtbl2_u8(wv, j), f);
        uv.val[0] = comb ? vhadd_u8(cu, vld1_u8(prev_u + x)) : cu;
        uv.val[1] = comb ? vhadd_u8(cv, vld1_u8(prev_v + x)) : cv;
        vst1_u8(prev_u + x, cu);
        vst1_u8(prev_v + x, cv);
        uv.val[0] = vmin_u8(vmax_u8(uv.val[0], lo), hi);
        uv.val[1] = vmin_u8(vmax_u8(uv.val[1], lo), hi);
        vst2_u8(out + 2 * x, uv);
    }
}

/* c as separate_yc_fast leaves it. The scales are those of the 32-bit code, Q14. */
static void chroma_fast(cvbs_decoder_t *d, const int16_t *c, uint32_t phase, uint32_t step, int32_t sub,
                        int32_t scale_cb, int32_t scale_cr, uint8_t *out)
{
    enum { ROOM = CVBS_UP_SRC_MAX + 48 };
    int16_t u[ROOM], v[ROOM];
    uint8_t ub[ROOM], vb[ROOM];
    int n = d->up_src_n + 1; /* mean i is at u[i + 10], and the notch needs up to 8 before it */

    mix_fast(c, u, v, n + 10, phase, step);
    box_fast(u, n + 10);
    box_fast(v, n + 10);
    chroma_bytes(u + 10, ub, n, d->image_stride, d->image_b_q15, q15(4 * scale_cb));
    chroma_bytes(v + 10, vb, n, d->image_stride, d->image_b_q15, q15(4 * scale_cr));
    uv_fast(ub, vb, sub, d->step_q16, d->fast_prev_u, d->fast_prev_v, d->pal_comb_valid == 2, out);
}

#endif /* CVBS_FAST_NEON_H */
