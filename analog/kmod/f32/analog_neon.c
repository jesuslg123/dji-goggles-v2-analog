/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_neon.c: NEON FM discriminator for the 30.72 Msps IQ ring.
 *
 *   conj-product vectors  p[n] = z[n] * conj(z[n-1])          (amplitude-invariant frequency phasor)
 *   12-tap Hamming low-pass + decimate by FM_DECIM on p        (video channel filter, ~4 MHz -3 dB;
 *                                                               -63 dB at 10.24 MHz = alias image)
 *   out = atan2(Im, Re) in Q14, polynomial (error 1e-5 rad), float32 NEON with vrecpe/vrecps division.
 *
 *   dead carrier: hysteresis on a ~1.6 us envelope of |Re| + |Im| (see FM_DEAD_ON / FM_DEAD_OFF).
 *
 * Must only run inside kernel_neon_begin()/kernel_neon_end().
 */
#include <stddef.h>
#include <arm_neon.h>

#include "analog_neon.h"

static const float W[FM_FIR_LEN] = {
    -0.0004425f, -0.0101260f, -0.0225705f, 0.0248240f, 0.1765564f, 0.3317586f,
    0.3317586f,  0.1765564f,  0.0248240f,  -0.0225705f, -0.0101260f, -0.0004425f,
};

#define Q_TAPS (FM_FIR_LEN / FM_DECIM)

#if FM_DECIM == 3U
#define LOAD_STREAMS(p) vld3q_f32(p)
typedef float32x4x3_t streams_t;
#elif FM_DECIM == 4U
#define LOAD_STREAMS(p) vld4q_f32(p)
typedef float32x4x4_t streams_t;
#else
#error "FM_DECIM must be 3 or 4"
#endif

/* acc += sum over q of W[D*q + j] * stream_j[k + q] for the 4 lanes k..k+3 */
#define TAP(acc, j, cur, nxt)                                                                     \
    do {                                                                                          \
        acc = vmlaq_n_f32(acc, cur.val[j], W[FM_DECIM * 0 + (j)]);                                \
        acc = vmlaq_n_f32(acc, vextq_f32(cur.val[j], nxt.val[j], 1), W[FM_DECIM * 1 + (j)]);      \
        acc = vmlaq_n_f32(acc, vextq_f32(cur.val[j], nxt.val[j], 2), W[FM_DECIM * 2 + (j)]);      \
        if (Q_TAPS > 3)                                                                           \
            acc = vmlaq_n_f32(acc, vextq_f32(cur.val[j], nxt.val[j], 3),                          \
                              W[FM_DECIM * (Q_TAPS > 3 ? 3 : 0) + (j)]);                          \
    } while (0)

static inline int16x4_t atan2_q14(float32x4_t ay, float32x4_t ax)
{
    const float32x4_t c0 = vdupq_n_f32(0.9998660f), c1 = vdupq_n_f32(-0.3302995f),
                      c2 = vdupq_n_f32(0.1801410f), c3 = vdupq_n_f32(-0.0851330f),
                      c4 = vdupq_n_f32(0.0208351f);
    const float32x4_t pi = vdupq_n_f32(3.14159265f), hpi = vdupq_n_f32(1.57079633f);
    const float32x4_t scale = vdupq_n_f32(5215.189f); /* 16384 / pi */
    float32x4_t absx = vabsq_f32(ax), absy = vabsq_f32(ay);
    float32x4_t mx = vmaxq_f32(absx, absy), mn = vminq_f32(absx, absy);
    float32x4_t d = vaddq_f32(mx, vdupq_n_f32(1e-6f));
    float32x4_t r = vrecpeq_f32(d), z, z2, p, a;
    uint32x4_t swap, xneg, sgn;
    int32x4_t q;
    int16x4_t o;

    r = vmulq_f32(vrecpsq_f32(d, r), r);
    r = vmulq_f32(vrecpsq_f32(d, r), r);
    z = vmulq_f32(mn, r);
    z2 = vmulq_f32(z, z);
    p = vmlaq_f32(c3, c4, z2);
    p = vmlaq_f32(c2, p, z2);
    p = vmlaq_f32(c1, p, z2);
    p = vmlaq_f32(c0, p, z2);
    a = vmulq_f32(z, p);
    swap = vcgtq_f32(absy, absx);
    a = vbslq_f32(swap, vsubq_f32(hpi, a), a);
    xneg = vcltq_f32(ax, vdupq_n_f32(0.0f));
    a = vbslq_f32(xneg, vsubq_f32(pi, a), a);
    sgn = vandq_u32(vreinterpretq_u32_f32(ay), vdupq_n_u32(0x80000000u));
    a = vreinterpretq_f32_u32(vorrq_u32(vreinterpretq_u32_f32(a), sgn));
    q = vcvtq_s32_f32(vmulq_f32(a, scale));
    o = vqmovn_s32(q);
    return o;
}

/* Update the dead-carrier envelope with 4 outputs; returns 1 while the carrier is dead. */
static inline uint32_t dead_update(struct fm_neon_state *st, float32x4_t ax, float32x4_t ay)
{
    float32x4_t m = vaddq_f32(vabsq_f32(ax), vabsq_f32(ay));
    float32x2_t s = vadd_f32(vget_low_f32(m), vget_high_f32(m));
    float m4 = (vget_lane_f32(s, 0) + vget_lane_f32(s, 1)) * 0.25f;

    if (st->env < 0.0f)
        st->env = m4; /* first block after a reset */
    else
        st->env += 0.25f * (m4 - st->env); /* ~16-output (1.6 us at 10.24 Msps) time constant */
    if (st->dead) {
        if (st->env > FM_DEAD_OFF)
            st->dead = 0;
    } else if (st->env < FM_DEAD_ON) {
        st->dead = 1;
    }
    return st->dead;
}

void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset)
{
    float X[FM_HIST + FM_CHUNK_RAW + 16] __attribute__((aligned(16)));
    float Y[FM_HIST + FM_CHUNK_RAW + 16] __attribute__((aligned(16)));
    int16x4_t pI, pQ;
    uint32_t c, i, b;

    if (reset) {
        for (i = 0; i < FM_HIST; i++)
            st->hx[i] = st->hy[i] = 0.0f;
        st->env = -1.0f;
        st->dead = 0;
        st->n_dead = 0;
        st->prev_raw = iq[0];
    }
    pI = vdup_n_s16((int16_t)(st->prev_raw & 0xffffu));
    pQ = vdup_n_s16((int16_t)(st->prev_raw >> 16));

    for (i = 0; i < FM_HIST; i++) {
        X[i] = st->hx[i];
        Y[i] = st->hy[i];
    }
    for (i = 0; i < 16; i++)
        X[FM_HIST + FM_CHUNK_RAW + i] = Y[FM_HIST + FM_CHUNK_RAW + i] = 0.0f;

    for (c = 0; c < nchunks; c++) {
        const int16_t *r = (const int16_t *)(iq + (size_t)c * FM_CHUNK_RAW);
        int16_t *o = out + (size_t)c * FM_CHUNK_OUT;
        streams_t cx, cy, nx, ny;

        /* conj products at the raw rate: p[n] = z[n] * conj(z[n-1]), I = low half, Q = high half */
        for (i = 0; i < FM_CHUNK_RAW; i += 4) {
            int16x4x2_t v = vld2_s16(r + 2 * i);
            int16x4_t I = v.val[0], Q = v.val[1];
            int16x4_t Ip = vext_s16(pI, I, 3), Qp = vext_s16(pQ, Q, 3);
            int32x4_t x = vmull_s16(I, Ip), y = vmull_s16(Q, Ip);
            x = vmlal_s16(x, Q, Qp);
            y = vmlsl_s16(y, I, Qp);
            vst1q_f32(&X[FM_HIST + i], vcvtq_f32_s32(x));
            vst1q_f32(&Y[FM_HIST + i], vcvtq_f32_s32(y));
            pI = I;
            pQ = Q;
        }

        /* FIR + decimate: 4 outputs per iteration */
        cx = LOAD_STREAMS(&X[0]);
        cy = LOAD_STREAMS(&Y[0]);
        for (b = 0; b < FM_CHUNK_OUT; b += 4) {
            float32x4_t ax = vdupq_n_f32(0.0f), ay = vdupq_n_f32(0.0f);
            nx = LOAD_STREAMS(&X[FM_DECIM * (b + 4)]);
            ny = LOAD_STREAMS(&Y[FM_DECIM * (b + 4)]);
            TAP(ax, 0, cx, nx);
            TAP(ay, 0, cy, ny);
            TAP(ax, 1, cx, nx);
            TAP(ay, 1, cy, ny);
            TAP(ax, 2, cx, nx);
            TAP(ay, 2, cy, ny);
#if FM_DECIM == 4U
            TAP(ax, 3, cx, nx);
            TAP(ay, 3, cy, ny);
#endif
            if (dead_update(st, ax, ay)) {
                vst1_s16(o + b, vdup_n_s16(-32768)); /* CVBS_GAP_SAMPLE */
                st->n_dead += 4U;
            }
            else
                vst1_s16(o + b, atan2_q14(ay, ax));
            cx = nx;
            cy = ny;
        }
        /* carry the last FM_HIST products into the next chunk */
        for (i = 0; i < FM_HIST; i++) {
            X[i] = X[FM_CHUNK_RAW + i];
            Y[i] = Y[FM_CHUNK_RAW + i];
        }
    }
    for (i = 0; i < FM_HIST; i++) {
        st->hx[i] = X[i];
        st->hy[i] = Y[i];
    }
    st->prev_raw = (uint32_t)(uint16_t)vget_lane_s16(pI, 3) | ((uint32_t)(uint16_t)vget_lane_s16(pQ, 3) << 16);
}
