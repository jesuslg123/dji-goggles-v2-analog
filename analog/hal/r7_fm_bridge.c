/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_fm_bridge.c: Standalone integer-only 30.72 Msps IQ -> 7.68 Msps int8 FM video bridge.
 *
 * 100% freestanding (zero libc/libgcc dependencies: no 64-bit division, no FPU, no heap).
 * Local register-cached filter history minimizes memory traffic in the hot loop.
 *
 * Pipeline per 4 input complex samples:
 *   1. Integer NCO frequency shift (256-entry Q15 sin LUT)
 *   2. 7-tap half-band IQ LPF [-1, 0, 9, 16, 9, 0, -1] >> 5 with /2 decimation (15.36 Msps)
 *   3. Fast FM discriminator (fm_demod_process_fast)
 *   4. 2-tap averaging LPF with /2 decimation (7.68 Msps) -> Q7 int8 (7.68 MB/s)
 */
#include "r7_fm_bridge.h"
#include "video_ring.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static const int16_t br_sin_q15[256] = {
        0,    804,   1608,   2410,   3212,   4011,   4808,   5602,
     6393,   7179,   7962,   8739,   9512,  10278,  11039,  11793,
    12539,  13279,  14010,  14732,  15446,  16151,  16846,  17530,
    18204,  18868,  19519,  20159,  20787,  21403,  22005,  22594,
    23170,  23731,  24279,  24811,  25329,  25832,  26319,  26790,
    27245,  27683,  28105,  28510,  28898,  29268,  29621,  29956,
    30273,  30571,  30852,  31113,  31356,  31580,  31785,  31971,
    32137,  32285,  32412,  32521,  32609,  32678,  32728,  32757,
    32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
    32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,
    30273,  29956,  29621,  29268,  28898,  28510,  28105,  27683,
    27245,  26790,  26319,  25832,  25329,  24811,  24279,  23731,
    23170,  22594,  22005,  21403,  20787,  20159,  19519,  18868,
    18204,  17530,  16846,  16151,  15446,  14732,  14010,  13279,
    12539,  11793,  11039,  10278,   9512,   8739,   7962,   7179,
     6393,   5602,   4808,   4011,   3212,   2410,   1608,    804,
        0,   -804,  -1608,  -2410,  -3212,  -4011,  -4808,  -5602,
    -6393,  -7179,  -7962,  -8739,  -9512, -10278, -11039, -11793,
   -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530,
   -18204, -18868, -19519, -20159, -20787, -21403, -22005, -22594,
   -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
   -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956,
   -30273, -30571, -30852, -31113, -31356, -31580, -31785, -31971,
   -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
   -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285,
   -32137, -31971, -31785, -31580, -31356, -31113, -30852, -30571,
   -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
   -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731,
   -23170, -22594, -22005, -21403, -20787, -20159, -19519, -18868,
   -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
   -12539, -11793, -11039, -10278,  -9512,  -8739,  -7962,  -7179,
    -6393,  -5602,  -4808,  -4011,  -3212,  -2410,  -1608,   -804,
};

static inline int16_t br_sat16(int32_t x)
{
    return (int16_t)(x > 32767 ? 32767 : (x < -32768 ? -32768 : x));
}

static inline int8_t br_sat8(int32_t x)
{
    /* Reserve -128 exclusively for VRING_GAP_SAMPLE (-32768 on int16 unpack). */
    return (int8_t)(x > 127 ? 127 : (x < -127 ? -127 : x));
}

/* Compute round(shift_hz * 2^32 / fs_hz) using 32-bit restoring division (no __aeabi_ldivmod). */
static uint32_t compute_nco_step(int32_t shift_hz, int32_t fs_hz)
{
    int neg = shift_hz < 0;
    uint32_t rem = (uint32_t)(neg ? -shift_hz : shift_hz);
    uint32_t den = (uint32_t)fs_hz;
    uint32_t q = 0;
    int bit;

    if (den == 0 || rem == 0)
        return 0;
    while (rem >= den)
        rem -= den;
    for (bit = 31; bit >= 0; bit--) {
        int carry = (rem >> 31) != 0;
        rem <<= 1;
        if (carry || rem >= den) {
            rem -= den;
            q |= (1u << bit);
        }
    }
    return neg ? (uint32_t)(0u - q) : q;
}

void r7_bridge_init(r7_fm_bridge_t *b, int32_t fs_in_hz, int32_t ddc_shift_hz, int invert)
{
    int i;
    b->nco_phase = 0;
    b->nco_step = compute_nco_step(ddc_shift_hz, fs_in_hz);
    for (i = 0; i < 6; i++) {
        b->iq_hist_i[i] = 0;
        b->iq_hist_q[i] = 0;
    }
    b->iq_phase = 0;
    b->vid_prev = 0;
    b->vid_phase = 0;
    b->fast_prev_z = 0;
    b->fast_prev_valid = 0;
    b->mag_ref = 0;
    b->sq_hold = 0;
    fm_demod_init(&b->fm, invert);
}

int r7_bridge_process(r7_fm_bridge_t *b, const int16_t *iq, int n, int8_t *out_i8)
{
    int k, n15 = 0, n7 = 0;
    uint32_t phase = b->nco_phase;
    const uint32_t step = b->nco_step;
    int iq_ph = b->iq_phase;
    int16_t hi0 = b->iq_hist_i[0], hi1 = b->iq_hist_i[1], hi2 = b->iq_hist_i[2];
    int16_t hi3 = b->iq_hist_i[3], hi4 = b->iq_hist_i[4], hi5 = b->iq_hist_i[5];
    int16_t hq0 = b->iq_hist_q[0], hq1 = b->iq_hist_q[1], hq2 = b->iq_hist_q[2];
    int16_t hq3 = b->iq_hist_q[3], hq4 = b->iq_hist_q[4], hq5 = b->iq_hist_q[5];
    int16_t *dst_iq = b->scratch_iq;

    if (n > R7_BRIDGE_BLOCK_MAX)
        n = R7_BRIDGE_BLOCK_MAX;

    /* Stage 1: Register-cached DDC + 7-tap half-band IQ LPF /2 (30.72 -> 15.36 Msps) */
    for (k = 0; k < n; k++) {
        int32_t iv = iq[2 * k];
        int32_t qv = iq[2 * k + 1];

        if (step != 0) {
            uint8_t idx = (uint8_t)(phase >> 24);
            int32_t s = br_sin_q15[idx];
            int32_t c = br_sin_q15[(uint8_t)(idx + 64u)];
            int32_t ri = (iv * c - qv * s) >> 15;
            int32_t rq = (iv * s + qv * c) >> 15;
            phase += step;
            iv = br_sat16(ri);
            qv = br_sat16(rq);
        }

        if (iq_ph == 0) {
            int32_t fi = (-hi0 + 9 * hi2 + 16 * hi3 + 9 * hi4 - iv + 16) >> 5;
            int32_t fq = (-hq0 + 9 * hq2 + 16 * hq3 + 9 * hq4 - qv + 16) >> 5;
            dst_iq[2 * n15] = br_sat16(fi);
            dst_iq[2 * n15 + 1] = br_sat16(fq);
            n15++;
        }
        hi0 = hi1; hi1 = hi2; hi2 = hi3; hi3 = hi4; hi4 = hi5; hi5 = (int16_t)iv;
        hq0 = hq1; hq1 = hq2; hq2 = hq3; hq3 = hq4; hq4 = hq5; hq5 = (int16_t)qv;
        iq_ph ^= 1;
    }

    b->nco_phase = phase;
    b->iq_phase = iq_ph;
    b->iq_hist_i[0] = hi0; b->iq_hist_i[1] = hi1; b->iq_hist_i[2] = hi2;
    b->iq_hist_i[3] = hi3; b->iq_hist_i[4] = hi4; b->iq_hist_i[5] = hi5;
    b->iq_hist_q[0] = hq0; b->iq_hist_q[1] = hq1; b->iq_hist_q[2] = hq2;
    b->iq_hist_q[3] = hq3; b->iq_hist_q[4] = hq4; b->iq_hist_q[5] = hq5;

    /* Stage 2: Fast FM discriminator at 15.36 Msps */
    fm_demod_process_fast(&b->fm, dst_iq, b->scratch_fm, n15);

    /* Stage 3: /2 averaging decimation to 7.68 Msps int8 (7.68 MB/s) */
    {
        int16_t prev = b->vid_prev;
        int vph = b->vid_phase;
        const int16_t *fm = b->scratch_fm;
        for (k = 0; k < n15; k++) {
            int32_t v = fm[k];
            if (vph == 1) {
                int32_t avg = (v + prev + 256) >> 9;
                out_i8[n7++] = br_sat8(avg);
            }
            prev = (int16_t)v;
            vph ^= 1;
        }
        b->vid_prev = prev;
        b->vid_phase = vph;
    }
    return n7;
}

int r7_bridge_process_to_ring(r7_fm_bridge_t *b, const int16_t *iq, int n, void *ring_base)
{
    int n7 = r7_bridge_process(b, iq, n, b->scratch_out);
    if (n7 > 0)
        vring_producer_push(ring_base, b->scratch_out, (uint32_t)n7);
    return n7;
}

/* Amplitude-invariant fast atan2 in Q14 ([-16384, +16384] == [-pi, +pi]), 0 libc/libgcc deps. */
static inline int16_t br_fast_atan2_q14(int32_t y, int32_t x)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    uint32_t mag = (uint32_t)ax + (uint32_t)ay;

    if (mag == 0u)
        return 0;
    if (mag > 65535u) {
        int sh = 16 - __builtin_clz(mag);
        if (sh > 0) {
            x >>= sh;
            y >>= sh;
            ax >>= sh;
            ay >>= sh;
            mag = (uint32_t)ax + (uint32_t)ay;
        }
    }
    if (x >= 0) {
        return (int16_t)((y << 13) / (int32_t)(mag + 1u));
    } else {
        int32_t q = 8192 + ((ax << 13) / (int32_t)(mag + 1u));
        return (int16_t)(y >= 0 ? q : -q);
    }
}

static inline uint32_t br_pack_iq(int16_t iv, int16_t qv)
{
    return ((uint32_t)(uint16_t)iv) | (((uint32_t)(uint16_t)qv) << 16);
}

int r7_bridge_process_fast(r7_fm_bridge_t *b, const int16_t *iq, int n, int8_t *out_i8,
                           int tail_blank)
{
    int n_out = n >> 2;
    int k;
    uint32_t prev = b->fast_prev_z;
    uint32_t slot_peak = 0u;
    uint32_t sq_thr = 0u;
    uint32_t hold = b->sq_hold;
    int invert = b->fm.invert;

    if (n_out <= 0)
        return 0;

    b->mag_ref -= (b->mag_ref >> 9);
    if (b->mag_ref >= 4096u) {
        sq_thr = b->mag_ref >> 11;
        if (sq_thr < 128u)
            sq_thr = 128u;
        else if (sq_thr > 512u)
            sq_thr = 512u;
    }

    if (!b->fast_prev_valid) {
        int16_t i0 = (int16_t)(((int32_t)iq[0] + (int32_t)iq[2]) >> 1);
        int16_t q0 = (int16_t)(((int32_t)iq[1] + (int32_t)iq[3]) >> 1);
        prev = br_pack_iq(i0, q0);
        b->fast_prev_valid = 1;
    }

    for (k = 0; k < n_out; k++) {
        int32_t xs, ys;
        uint32_t mag;

#if defined(__arm__) && defined(__ARM_ARCH) && (__ARM_ARCH >= 7) && !defined(__thumb__)
        const uint32_t *s = (const uint32_t *)iq + ((uint32_t)k << 2);
        uint32_t z0, z1;
        int32_t x0, y0, x1, y1;
        __asm__("shadd16 %0, %1, %2" : "=r"(z0) : "r"(s[0]), "r"(s[1]));
        __asm__("shadd16 %0, %1, %2" : "=r"(z1) : "r"(s[2]), "r"(s[3]));
        __asm__("smuad   %0, %1, %2" : "=r"(x0) : "r"(prev), "r"(z0));
        __asm__("smusdx  %0, %1, %2" : "=r"(y0) : "r"(prev), "r"(z0));
        __asm__("smuad   %0, %1, %2" : "=r"(x1) : "r"(z0),   "r"(z1));
        __asm__("smusdx  %0, %1, %2" : "=r"(y1) : "r"(z0),   "r"(z1));
        xs = (x0 >> 1) + (x1 >> 1);
        ys = (y0 >> 1) + (y1 >> 1);
        prev = z1;
#else
        const int16_t *s = iq + (k << 3);
        int32_t pi = (int16_t)(prev & 0xffffu);
        int32_t pq = (int16_t)(prev >> 16);
        int32_t i0 = ((int32_t)s[0] + (int32_t)s[2]) >> 1;
        int32_t q0 = ((int32_t)s[1] + (int32_t)s[3]) >> 1;
        int32_t i1 = ((int32_t)s[4] + (int32_t)s[6]) >> 1;
        int32_t q1 = ((int32_t)s[5] + (int32_t)s[7]) >> 1;
        int32_t x0 = pi * i0 + pq * q0;
        int32_t y0 = pi * q0 - pq * i0;
        int32_t x1 = i0 * i1 + q0 * q1;
        int32_t y1 = i0 * q1 - q0 * i1;
        xs = (x0 >> 1) + (x1 >> 1);
        ys = (y0 >> 1) + (y1 >> 1);
        prev = br_pack_iq((int16_t)i1, (int16_t)q1);
#endif
        mag = (uint32_t)(xs < 0 ? -xs : xs) + (uint32_t)(ys < 0 ? -ys : ys);
        if (mag > slot_peak)
            slot_peak = mag;

        if (sq_thr && mag < sq_thr) {
            out_i8[k] = VRING_GAP_SAMPLE;
            hold = 4u;
        } else if (hold) {
            out_i8[k] = VRING_GAP_SAMPLE;
            hold--;
        } else {
            int32_t ang = br_fast_atan2_q14(ys, xs); /* [-16384, +16384] */
            if (invert)
                ang = -ang;
            /* Q14 -> Q7 (>> 7) maps [-16384, +16384] -> [-127, +127], reserving -128 for gap */
            out_i8[k] = br_sat8((ang + 64) >> 7);
        }
    }

    if (tail_blank > 0) {
        int start = n_out - tail_blank;
        if (start < 0)
            start = 0;
        for (k = start; k < n_out; k++)
            out_i8[k] = VRING_GAP_SAMPLE;
    }

    if (slot_peak > b->mag_ref)
        b->mag_ref = slot_peak;
    b->sq_hold = hold;
    b->fast_prev_z = prev;
    return n_out;
}

int r7_bridge_process_neon(r7_fm_bridge_t *b, const int16_t *iq, int n, int8_t *out_i8,
                           int tail_blank)
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    int n_out = n >> 2;
    int k = 0;
    uint32_t prev = b->fast_prev_z;
    uint32_t slot_peak = 0u;
    uint32_t sq_thr = 0u;
    int invert = b->fm.invert;

    if (n_out <= 0)
        return 0;

    b->mag_ref -= (b->mag_ref >> 9);
    if (b->mag_ref >= 4096u) {
        sq_thr = b->mag_ref >> 11;
        if (sq_thr < 128u)
            sq_thr = 128u;
        else if (sq_thr > 512u)
            sq_thr = 512u;
    }

    if (!b->fast_prev_valid) {
        int16_t i0 = (int16_t)(((int32_t)iq[0] + (int32_t)iq[2]) >> 1);
        int16_t q0 = (int16_t)(((int32_t)iq[1] + (int32_t)iq[3]) >> 1);
        prev = br_pack_iq(i0, q0);
        b->fast_prev_valid = 1;
    }

    int16_t prev_i = (int16_t)(prev & 0xffffu);
    int16_t prev_q = (int16_t)(prev >> 16);
    float32x4_t v_c64   = vdupq_n_f32(64.0f);
    float32x4_t v_one   = vdupq_n_f32(1.0f);
    float32x4_t v_zero  = vdupq_n_f32(0.0f);
    float32x4_t v_sq    = vdupq_n_f32((float)(sq_thr << 1)); /* xs,ys are 2x averaged */
    float32x4_t v_peak  = vdupq_n_f32(0.0f);
    int32x4_t   v_hi    = vdupq_n_s32(127);
    int32x4_t   v_lo    = vdupq_n_s32(-127);
    int32x4_t   v_gap   = vdupq_n_s32(VRING_GAP_SAMPLE);
    uint32x4_t  v_sign  = vdupq_n_u32(0x80000000u);

    for (; k + 4 <= n_out; k += 4) {
        /* Load 16 complex IQ samples = 64 bytes -> deinterleave into 16 I and 16 Q */
        const int16_t *p = iq + (k << 3);
        int16x8x2_t a = vld2q_s16(p);       /* 8 complex samples: a.val[0]=I0..7, a.val[1]=Q0..7 */
        int16x8x2_t c = vld2q_s16(p + 16);  /* 8 complex samples: c.val[0]=I8..15, c.val[1]=Q8..15 */

        /* Pair-average adjacent samples (30.72 -> 15.36 Msps): 8 zI and 8 zQ */
        int16x8x2_t i_uzp = vuzpq_s16(a.val[0], c.val[0]);
        int16x8x2_t q_uzp = vuzpq_s16(a.val[1], c.val[1]);
        int16x8_t zI = vhaddq_s16(i_uzp.val[0], i_uzp.val[1]);
        int16x8_t zQ = vhaddq_s16(q_uzp.val[0], q_uzp.val[1]);

        /* Build prevI = [prev_i, zI[0..6]], prevQ = [prev_q, zQ[0..6]] */
        int16x8_t pI = vextq_s16(vdupq_n_s16(prev_i), zI, 7);
        int16x8_t pQ = vextq_s16(vdupq_n_s16(prev_q), zQ, 7);
        prev_i = vgetq_lane_s16(zI, 7);
        prev_q = vgetq_lane_s16(zQ, 7);

        /* Complex conjugate products: x = pI*zI + pQ*zQ, y = pI*zQ - pQ*zI (8 values) */
        int32x4_t x_lo = vmlal_s16(vmull_s16(vget_low_s16(pI), vget_low_s16(zI)),
                                   vget_low_s16(pQ), vget_low_s16(zQ));
        int32x4_t y_lo = vmlsl_s16(vmull_s16(vget_low_s16(pI), vget_low_s16(zQ)),
                                   vget_low_s16(pQ), vget_low_s16(zI));
        int32x4_t x_hi = vmlal_s16(vmull_s16(vget_high_s16(pI), vget_high_s16(zI)),
                                   vget_high_s16(pQ), vget_high_s16(zQ));
        int32x4_t y_hi = vmlsl_s16(vmull_s16(vget_high_s16(pI), vget_high_s16(zQ)),
                                   vget_high_s16(pQ), vget_high_s16(zI));

        /* Pairwise sum (>> 1 avoided because atan2 is scale-invariant!) -> 4 xs, 4 ys */
        int32x4_t xs_i = vcombine_s32(vpadd_s32(vget_low_s32(x_lo), vget_high_s32(x_lo)),
                                      vpadd_s32(vget_low_s32(x_hi), vget_high_s32(x_hi)));
        int32x4_t ys_i = vcombine_s32(vpadd_s32(vget_low_s32(y_lo), vget_high_s32(y_lo)),
                                      vpadd_s32(vget_low_s32(y_hi), vget_high_s32(y_hi)));

        float32x4_t xs = vcvtq_f32_s32(xs_i);
        float32x4_t ys = vcvtq_f32_s32(ys_i);
        float32x4_t ax = vabsq_f32(xs);
        float32x4_t ay = vabsq_f32(ys);
        float32x4_t mag = vaddq_f32(ax, ay);
        v_peak = vmaxq_f32(v_peak, mag);

        /* Reciprocal 1 / (mag + 1) via vrecpeq + 1 Newton-Raphson step */
        float32x4_t den = vaddq_f32(mag, v_one);
        float32x4_t inv = vrecpeq_f32(den);
        inv = vmulq_f32(inv, vrecpsq_f32(den, inv));

        /* Fast atan2 in Q7 ([-128, +128] = [-pi, +pi]):
         *   xs >= 0: ys * 64 / den
         *   xs <  0: copysign(64 + |xs| * 64 / den, ys)
         */
        float32x4_t q_pos = vmulq_f32(vmulq_f32(ys, v_c64), inv);
        float32x4_t q_neg_mag = vmlaq_f32(v_c64, ax, vmulq_f32(v_c64, inv));
        float32x4_t q_neg = vreinterpretq_f32_u32(
            vorrq_u32(vreinterpretq_u32_f32(q_neg_mag),
                      vandq_u32(vreinterpretq_u32_f32(ys), v_sign)));
        uint32x4_t ge0 = vcgeq_f32(xs, v_zero);
        float32x4_t ang = vbslq_f32(ge0, q_pos, q_neg);
        if (invert)
            ang = vnegq_f32(ang);

        /* Round/truncate to int32, clamp to [-127, +127], apply squelch mask */
        int32x4_t ai = vcvtq_s32_f32(ang);
        ai = vminq_s32(vmaxq_s32(ai, v_lo), v_hi);
        if (sq_thr) {
            uint32x4_t sq_mask = vcltq_f32(mag, v_sq);
            ai = vbslq_s32(sq_mask, v_gap, ai);
        }

        /* Pack 4 x int32 -> 4 x int8 and store */
        int16x4_t a16 = vmovn_s32(ai);
        int8x8_t a8 = vmovn_s16(vcombine_s16(a16, a16));
        vst1_lane_u32((uint32_t *)(out_i8 + k), vreinterpret_u32_s8(a8), 0);
    }

    {
        float32x2_t pm = vpmax_f32(vget_low_f32(v_peak), vget_high_f32(v_peak));
        pm = vpmax_f32(pm, pm);
        slot_peak = (uint32_t)(vget_lane_f32(pm, 0) * 0.5f);
    }
    b->fast_prev_z = br_pack_iq(prev_i, prev_q);

    /* Tail (0..3 output samples if n_out not multiple of 4) */
    if (k < n_out) {
        r7_bridge_process_fast(b, iq + (k << 3), (n_out - k) << 2, out_i8 + k, 0);
    }

    if (tail_blank > 0) {
        int start = n_out - tail_blank;
        int j;
        if (start < 0)
            start = 0;
        for (j = start; j < n_out; j++)
            out_i8[j] = VRING_GAP_SAMPLE;
    }

    if (slot_peak > b->mag_ref)
        b->mag_ref = slot_peak;
    return n_out;
#else
    return r7_bridge_process_fast(b, iq, n, out_i8, tail_blank);
#endif
}

int r7_bridge_process_fast_to_ring(r7_fm_bridge_t *b, const int16_t *iq, int n, void *ring_base,
                                   int tail_blank)
{
    int done = 0;
    while (done < n) {
        int chunk = n - done;
        int out_n, tb = 0;
        if (chunk > R7_BRIDGE_BLOCK_MAX)
            chunk = R7_BRIDGE_BLOCK_MAX;
        if (tail_blank > 0 && done + chunk >= n)
            tb = tail_blank;
        out_n = r7_bridge_process_fast(b, iq + (done << 1), chunk, b->scratch_out, tb);
        if (out_n > 0)
            vring_producer_push(ring_base, b->scratch_out, (uint32_t)out_n);
        done += chunk;
    }
    return n >> 2;
}

int r7_bridge_process_neon_to_ring(r7_fm_bridge_t *b, const int16_t *iq, int n, void *ring_base,
                                   int tail_blank)
{
    int done = 0;
    while (done < n) {
        int chunk = n - done;
        int out_n, tb = 0;
        if (chunk > R7_BRIDGE_BLOCK_MAX)
            chunk = R7_BRIDGE_BLOCK_MAX;
        if (tail_blank > 0 && done + chunk >= n)
            tb = tail_blank;
        out_n = r7_bridge_process_neon(b, iq + (done << 1), chunk, b->scratch_out, tb);
        if (out_n > 0)
            vring_producer_push(ring_base, b->scratch_out, (uint32_t)out_n);
        done += chunk;
    }
    return n >> 2;
}

void r7_bridge_push_gap_to_ring(r7_fm_bridge_t *b, uint32_t gap_samples, void *ring_base)
{
    b->fast_prev_valid = 0;
    if (gap_samples > 0u)
        vring_producer_push_gap(ring_base, gap_samples);
}
