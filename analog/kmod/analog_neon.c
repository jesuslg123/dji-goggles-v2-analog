/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_neon.c: Single-pass zero-spill ARMv7 SIMD32 FM discriminator for the radio IQ ring.
 *
 * The inner loop is picked by FM_RAW_PER_OUT (ring samples per FM output, analog_neon.h):
 *   - FM_DECIM=4 (7.68 Msps, default for single-core Cortex-A7): 1-cycle SHADD16 complex IQ /2
 *     decimation to 15.36 Msps (+6 dB FM baseband SNR, AC_1H = 0.71..0.80 across all 3 X1643 AGC
 *     states including RMS=8.7!) -> 2 x SMUAD/SMUSDX per output -> [1, 2, 1] FIR (exact zero at
 *     7.68 MHz) -> hardware-SDIV 0.07-deg quadrant Q14 atan2 + outlier-gated 3-tap median despiker.
 *     Runs in ~330 us per 1 ms slot (~33% CPU), leaving 67% CPU for 60 FPS NV12 color decoding.
 *   - FM_DECIM=3 (10.24 Msps): lag-1 SHADD16 prefilter + [1, 2, 2, 1] FIR (exact zero at 10.24 MHz).
 *     The scan ring at FM_DECIM=6 (15.36 -> 5.12 Msps) uses the same FIR (zeros at 7.68 and
 *     5.12 MHz) but no SHADD16 prefilter: at 15.36 Msps that lag-1 average is a low-pass with
 *     |H| ~0.6 at 4.5 MHz deviation, which shrank the vector at white peaks and made the dead-carrier
 *     squelch fire on the weakest AGC state (host bench, test_kmod_sim).
 *   - Scan ring, FM_DECIM=4 (15.36 -> 7.68 Msps): the radio already decimated to 15.36 Msps with
 *     its own channel filter, so the SHADD16 /2 stage is dropped: 1 SMUAD/SMUSDX pair per ring
 *     sample, then the same [1, 2, 1] FIR as the watch /4 loop.
 *
 * Plain C apart from the SIMD32 asm, which has a portable fallback: the host test bench
 * (analog/test/test_kmod_sim.c) runs this exact file.
 */
#include <stddef.h>
#include "analog_neon.h"

#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(__aarch64__) && \
    !defined(FM_PORTABLE_C) && !defined(FM_XC_MODEL) && \
    FM_RAW_PER_OUT == 4U && IQ_RING_DECIM == 1U
#include <arm_neon.h>
#define FM_USE_NEON_W4 1
#endif

#define FM_TINY_VEC   8
#define FM_STEP_POW2  6
#define FM_SH_NONE    (-100)
#define FM_CLICK_THR  6500      /* outlier gate in Q14 (+-16384 = +-7.68 MHz for D=4) */

/* Match SMUAD wrap at the single positive overflow (+2^31). */
#if defined(FM_XC_MODEL)
#include "xc4500_iq.h"
#elif defined(__ARM_FEATURE_SIMD32) && !defined(__aarch64__) && !defined(FM_PORTABLE_C)
#define FM_ARM_SIMD32
#else
static inline int32_t fm_dot(int16_t a, int16_t b, int16_t c, int16_t d)
{
    uint32_t v = (uint32_t)((int32_t)a * b) + (uint32_t)((int32_t)c * d);
    return (int32_t)v;
}
#endif

#include "fm_ratio.h"

#if FM_RAW_PER_OUT == 3U && IQ_RING_DECIM == 1U
static inline void iq_mul1(uint32_t w, uint32_t *pw, uint32_t *pzf, int32_t *ox, int32_t *oy)
{
    uint32_t zf;
    int32_t x, y;
#if defined(FM_ARM_SIMD32)
    __asm__("shadd16 %0, %1, %2" : "=r"(zf) : "r"(*pw), "r"(w));
    __asm__("smuad   %0, %1, %2" : "=r"(x) : "r"(*pzf), "r"(zf));
    __asm__("smusdx  %0, %1, %2" : "=r"(y) : "r"(*pzf), "r"(zf));
#else
    int16_t wi = (int16_t)(w & 0xffffU), wq = (int16_t)(w >> 16);
    int16_t pwi = (int16_t)(*pw & 0xffffU), pwq = (int16_t)(*pw >> 16);
    int16_t zi = (int16_t)(((int32_t)pwi + (int32_t)wi) >> 1);
    int16_t zq = (int16_t)(((int32_t)pwq + (int32_t)wq) >> 1);
    int16_t pzi = (int16_t)(*pzf & 0xffffU), pzq = (int16_t)(*pzf >> 16);
    zf = ((uint32_t)(uint16_t)zq << 16) | (uint16_t)zi;
    x = fm_dot(pzi, zi, pzq, zq);
    y = (int32_t)pzi * zq - (int32_t)pzq * zi;
#endif
    *pw = w;
    *pzf = zf;
    *ox = x >> 3;
    *oy = y >> 3;
}
#elif IQ_RING_DECIM == 2U
/* Scan ring: conj(previous) * current on the radio-decimated 15.36 Msps samples, no prefilter. */
static inline void iq_mul0(uint32_t w, uint32_t *pzf, int32_t *ox, int32_t *oy)
{
    int32_t x, y;
#if defined(FM_ARM_SIMD32)
    __asm__("smuad   %0, %1, %2" : "=r"(x) : "r"(*pzf), "r"(w));
    __asm__("smusdx  %0, %1, %2" : "=r"(y) : "r"(*pzf), "r"(w));
#else
    int16_t zi = (int16_t)(w & 0xffffU), zq = (int16_t)(w >> 16);
    int16_t pzi = (int16_t)(*pzf & 0xffffU), pzq = (int16_t)(*pzf >> 16);
    x = fm_dot(pzi, zi, pzq, zq);
    y = (int32_t)pzi * zq - (int32_t)pzq * zi;
#endif
    *pzf = w;
    *ox = x >> 3;
    *oy = y >> 3;
}
#elif !defined(FM_XC_MODEL)
static inline void iq_dec2_mul(uint32_t w0, uint32_t w1, uint32_t *pzf, int32_t *ox, int32_t *oy)
{
    uint32_t zf;
    int32_t x, y;
#if defined(FM_ARM_SIMD32)
    __asm__("shadd16 %0, %1, %2" : "=r"(zf) : "r"(w0), "r"(w1));
    __asm__("smuad   %0, %1, %2" : "=r"(x) : "r"(*pzf), "r"(zf));
    __asm__("smusdx  %0, %1, %2" : "=r"(y) : "r"(*pzf), "r"(zf));
#else
    int16_t i0 = (int16_t)(w0 & 0xffffU), q0 = (int16_t)(w0 >> 16);
    int16_t i1 = (int16_t)(w1 & 0xffffU), q1 = (int16_t)(w1 >> 16);
    int16_t zi = (int16_t)(((int32_t)i0 + (int32_t)i1) >> 1);
    int16_t zq = (int16_t)(((int32_t)q0 + (int32_t)q1) >> 1);
    int16_t pzi = (int16_t)(*pzf & 0xffffU), pzq = (int16_t)(*pzf >> 16);
    zf = ((uint32_t)(uint16_t)zq << 16) | (uint16_t)zi;
    x = fm_dot(pzi, zi, pzq, zq);
    y = (int32_t)pzi * zq - (int32_t)pzq * zi;
#endif
    *pzf = zf;
    *ox = x >> 3;
    *oy = y >> 3;
}
#endif

#ifdef FM_XC_ANGLE
#ifndef FM_XC_MODEL
#error "FM_XC_ANGLE requires the Watch /4 host model"
#endif
#include "xc_angle.h"
#if XC_ANGLE_LANES % 4U || FM_CHUNK_OUT % XC_ANGLE_LANES
#error "angle groups must contain whole FIR groups and divide the FM chunk"
#endif
#else
/* Quadrant Q14 atan2 (-16384..+16384, < 0.07 deg max error, 1 SDIV, no octant swap branch) */
static inline int16_t atan2_quad_q14(int32_t y, int32_t x, uint32_t *mag_out, int16_t fallback)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    uint32_t sum = (uint32_t)ax + (uint32_t)ay;
    int32_t r, ar, ang;

    *mag_out = sum;
    if (fm_unlikely(sum < (uint32_t)FM_TINY_VEC))
        return fallback;
    if (sum > 65535U) {
        int sh = 16 - fm_clz(sum);
        ax >>= sh;
        ay >>= sh;
    }
    r = fm_ratio(ax - ay, ax + ay + 1);
    ar = r < 0 ? -r : r;
    ang = 4096 - ((r * (11003 - ((ar * 2811) >> 13))) >> 14);
    if (x < 0)
        ang = 16384 - ang;
    return (int16_t)(y < 0 ? -ang : ang);
}

#endif

static __attribute__((noinline)) int16_t despike_slow(int16_t s0, int16_t s1, int16_t a)
{
    int16_t m0 = s0, m1 = s1, m2 = a, t;
    int32_t d;
    if (m0 > m1) { t = m0; m0 = m1; m1 = t; }
    if (m1 > m2) { t = m1; m1 = m2; m2 = t; }
    if (m0 > m1) { m1 = m0; }
    d = (int32_t)s1 - (int32_t)m1;
    if (d < 0)
        d = -d;
    return (d > FM_CLICK_THR) ? m1 : s1;
}

void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset)
{
    uint32_t pw, pzf;
    int32_t px, py;
    int16_t last, s0, s1;
    uint32_t c, k;

    if (reset) {
        uint32_t w0 = iq[0];
        st->prev_w = w0;
        st->prev_zf = w0;
        st->px = 0;
        st->py = 0;
        st->prev_sh = FM_SH_NONE;
        st->dead = 0;
        st->n_dead = 0;
        st->last_ang = 0;
        st->dsp_s0 = 0;
        st->dsp_s1 = 0;
        st->dsp_init = 1;
    }

    pw = st->prev_w;
    pzf = st->prev_zf;
    px = st->px;
    py = st->py;
    last = st->last_ang;
    s0 = st->dsp_s0;
    s1 = st->dsp_s1;

    for (c = 0; c < nchunks; c++) {
        const uint32_t *s = iq + (size_t)c * FM_CHUNK_RAW;
        int16_t *o = out + (size_t)c * FM_CHUNK_OUT;
        uint32_t env_sum = 0;
        int32_t sh;
        int was_dead = (int)st->dead;
#ifdef FM_XC_MODEL
#ifdef FM_XC_ANGLE
        int32_t angles[XC_ANGLE_LANES];
        uint32_t magnitudes[XC_ANGLE_LANES];
#else
        int32_t bx[4], by[4];
#endif
#endif

#ifdef FM_USE_NEON_W4
        /*
         * 4-wide NEON Watch /4 loop (16 IQ samples -> 4 Q14 FM outputs per iteration):
         * exact same SHADD16 /2 prefilter + conj(prev)*curr >> 3 + [1, 2, 1] FIR +
         * <0.07 deg quadrant atan2 (via vrecpeq_f32 + 1 Newton-Raphson step, zero SDIV).
         */
        {
            int16_t prev_i = (int16_t)(pzf & 0xffffU);
            int16_t prev_q = (int16_t)(pzf >> 16);
            const float32x4_t v_one   = vdupq_n_f32(1.0f);
            const float32x4_t v_zero  = vdupq_n_f32(0.0f);
            const float32x4_t v_4096  = vdupq_n_f32(4096.0f);
            const float32x4_t v_16384 = vdupq_n_f32(16384.0f);
            const float32x4_t v_c1    = vdupq_n_f32(5501.5f);
            const float32x4_t v_c2    = vdupq_n_f32(1405.5f);
            const uint32x4_t  v_sign  = vdupq_n_u32(0x80000000U);

            (void)pw;
            for (k = 0; k < FM_CHUNK_OUT; k += 4U) {
                const int16_t *p = (const int16_t *)s;
                int16x8x2_t a_iq = vld2q_s16(p);
                int16x8x2_t b_iq = vld2q_s16(p + 16);
                int16x8x2_t i_uzp = vuzpq_s16(a_iq.val[0], b_iq.val[0]);
                int16x8x2_t q_uzp = vuzpq_s16(a_iq.val[1], b_iq.val[1]);
                int16x8_t zI = vhaddq_s16(i_uzp.val[0], i_uzp.val[1]);
                int16x8_t zQ = vhaddq_s16(q_uzp.val[0], q_uzp.val[1]);
                int16x8_t pI = vextq_s16(vdupq_n_s16(prev_i), zI, 7);
                int16x8_t pQ = vextq_s16(vdupq_n_s16(prev_q), zQ, 7);
                int32x4_t x_lo, y_lo, x_hi, y_hi;
                int32x4x2_t x_uzp, y_uzp;
                int32x4_t x_prev, y_prev, fx_i, fy_i;
                float32x4_t fx, fy, ax, ay, sum, den, inv, r, ar, ang, ang_neg;
                uint32x4_t x_lt0;
                int32_t ang_buf[4];
                uint32_t mag_buf[4];
                uint32_t j;

                s += 16;
                prev_i = vgetq_lane_s16(zI, 7);
                prev_q = vgetq_lane_s16(zQ, 7);

                /* conj(prev) * curr >> 3 (matches iq_dec2_mul) */
                x_lo = vshrq_n_s32(vmlal_s16(vmull_s16(vget_low_s16(pI), vget_low_s16(zI)),
                                             vget_low_s16(pQ), vget_low_s16(zQ)), 3);
                y_lo = vshrq_n_s32(vmlsl_s16(vmull_s16(vget_low_s16(pI), vget_low_s16(zQ)),
                                             vget_low_s16(pQ), vget_low_s16(zI)), 3);
                x_hi = vshrq_n_s32(vmlal_s16(vmull_s16(vget_high_s16(pI), vget_high_s16(zI)),
                                             vget_high_s16(pQ), vget_high_s16(zQ)), 3);
                y_hi = vshrq_n_s32(vmlsl_s16(vmull_s16(vget_high_s16(pI), vget_high_s16(zQ)),
                                             vget_high_s16(pQ), vget_high_s16(zI)), 3);

                /* [1, 2, 1] FIR: fx[m] = x_prev[m] + 2*x_even[m] + x_odd[m] */
                x_uzp = vuzpq_s32(x_lo, x_hi); /* val[0]=x0,x2,x4,x6  val[1]=x1,x3,x5,x7 */
                y_uzp = vuzpq_s32(y_lo, y_hi);
                x_prev = vextq_s32(vdupq_n_s32(px), x_uzp.val[1], 3);
                y_prev = vextq_s32(vdupq_n_s32(py), y_uzp.val[1], 3);
                px = vgetq_lane_s32(x_uzp.val[1], 3);
                py = vgetq_lane_s32(y_uzp.val[1], 3);

                fx_i = vaddq_s32(vaddq_s32(x_prev, x_uzp.val[1]), vshlq_n_s32(x_uzp.val[0], 1));
                fy_i = vaddq_s32(vaddq_s32(y_prev, y_uzp.val[1]), vshlq_n_s32(y_uzp.val[0], 1));

                /* Quadrant Q14 atan2 (<0.07 deg max error) via vrecpeq_f32 + 1 NR step */
                fx = vcvtq_f32_s32(fx_i);
                fy = vcvtq_f32_s32(fy_i);
                ax = vabsq_f32(fx);
                ay = vabsq_f32(fy);
                sum = vaddq_f32(ax, ay);
                den = vaddq_f32(sum, v_one);
                inv = vrecpeq_f32(den);
                inv = vmulq_f32(inv, vrecpsq_f32(den, inv));

                r = vmulq_f32(vsubq_f32(ax, ay), inv);
                ar = vabsq_f32(r);
                ang = vmlsq_f32(v_4096, r, vmlsq_f32(v_c1, ar, v_c2));
                x_lt0 = vcltq_f32(fx, v_zero);
                ang_neg = vsubq_f32(v_16384, ang);
                ang = vbslq_f32(x_lt0, ang_neg, ang);
                /* Copy sign of fy onto ang */
                ang = vreinterpretq_f32_u32(
                    vorrq_u32(vreinterpretq_u32_f32(ang),
                              vandq_u32(vreinterpretq_u32_f32(fy), v_sign)));

                vst1q_s32(ang_buf, vcvtq_s32_f32(ang));
                vst1q_u32(mag_buf, vcvtq_u32_f32(sum));

                for (j = 0; j < 4U; j++) {
                    uint32_t mag = mag_buf[j];
                    int16_t a = fm_unlikely(mag < (uint32_t)FM_TINY_VEC) ? last : (int16_t)ang_buf[j];
                    int16_t out_v;
                    last = a;
                    env_sum += (mag > (1U << 24)) ? (1U << 24) : mag;
                    if (fm_unlikely((uint32_t)((int32_t)a - (int32_t)s1 + FM_CLICK_THR) >
                                         (uint32_t)(2 * FM_CLICK_THR)))
                        out_v = despike_slow(s0, s1, a);
                    else
                        out_v = s1;
                    s0 = s1;
                    s1 = a;
                    o[k + j] = was_dead ? (int16_t)-32768 : out_v;
                }
            }
            pzf = ((uint32_t)(uint16_t)prev_q << 16) | (uint16_t)prev_i;
        }
#else
        for (k = 0; k < FM_CHUNK_OUT; k++) {
            uint32_t mag;
#ifndef FM_XC_ANGLE
            int32_t fx, fy;
#endif
            int16_t a, out_v;
#if FM_RAW_PER_OUT == 3U
            int32_t x0, y0, x1, y1, x2, y2;
#if IQ_RING_DECIM == 1U
            iq_mul1(s[0], &pw, &pzf, &x0, &y0);
            iq_mul1(s[1], &pw, &pzf, &x1, &y1);
            iq_mul1(s[2], &pw, &pzf, &x2, &y2);
#else
            (void)pw;
            iq_mul0(s[0], &pzf, &x0, &y0);
            iq_mul0(s[1], &pzf, &x1, &y1);
            iq_mul0(s[2], &pzf, &x2, &y2);
#endif
            s += 3;
            fx = px + (x0 + x1) * 2 + x2;
            fy = py + (y0 + y1) * 2 + y2;
            px = x2;
            py = y2;
#elif FM_RAW_PER_OUT == 2U
            int32_t x0, y0, x1, y1;
            (void)pw;
            iq_mul0(s[0], &pzf, &x0, &y0);
            iq_mul0(s[1], &pzf, &x1, &y1);
            s += 2;
            /* 3-tap [1, 2, 1] FIR at 15.36 Msps (exact zero at 7.68 MHz) */
            fx = px + x0 * 2 + x1;
            fy = py + y0 * 2 + y1;
            px = x1;
            py = y1;
#elif defined(FM_XC_MODEL)
#ifdef FM_XC_ANGLE
            if (k % XC_ANGLE_LANES == 0) {
                int32_t bx[XC_ANGLE_LANES], by[XC_ANGLE_LANES];
                for (unsigned j = 0; j < XC_ANGLE_LANES; j += 4)
                    xc_filter8(s + 4*(k+j), &pzf, &px, &py, bx+j, by+j);
                xc_angle_batch(bx, by, angles, magnitudes);
            }
            mag = magnitudes[k % XC_ANGLE_LANES];
            /* Tiny vectors inherit the last valid angle in stream order. */
            a = mag < FM_TINY_VEC ? last : (int16_t)angles[k % XC_ANGLE_LANES];
#else
            if ((k & 3U) == 0)
                xc_filter8(s + 4*k, &pzf, &px, &py, bx, by);
            fx = bx[k & 3U];
            fy = by[k & 3U];
#endif
#elif FM_RAW_PER_OUT == 4U
            int32_t x0, y0, x1, y1;
            (void)pw;
            iq_dec2_mul(s[0], s[1], &pzf, &x0, &y0);
            iq_dec2_mul(s[2], s[3], &pzf, &x1, &y1);
            s += 4;
            /* 3-tap [1, 2, 1] FIR at 15.36 Msps (exact zero at 7.68 MHz) */
            fx = px + x0 * 2 + x1;
            fy = py + y0 * 2 + y1;
            px = x1;
            py = y1;
#else
#error "unsupported FM_RAW_PER_OUT (see analog_neon.h)"
#endif
#ifndef FM_XC_ANGLE
            a = atan2_quad_q14(fy, fx, &mag, last);
#endif
            last = a;
            env_sum += (mag > (1U << 24)) ? (1U << 24) : mag;

            if (fm_unlikely((uint32_t)((int32_t)a - (int32_t)s1 + FM_CLICK_THR) >
                                 (uint32_t)(2 * FM_CLICK_THR)))
                out_v = despike_slow(s0, s1, a);
            else
                out_v = s1;
            s0 = s1;
            s1 = a;
            o[k] = was_dead ? (int16_t)-32768 : out_v;
        }
#endif /* FM_USE_NEON_W4 */

        if (st->dead)
            st->dead = (env_sum <= FM_DEAD_OFF);
        else
            st->dead = (env_sum < FM_DEAD_ON);

        sh = (int32_t)(32 - fm_clz(env_sum | 1U));
        if (st->dead) {
            if (!was_dead) {
                for (k = 0; k < FM_CHUNK_OUT; k++)
                    o[k] = -32768;
            }
            st->n_dead += FM_CHUNK_OUT;
        } else if (st->prev_sh != FM_SH_NONE &&
                   (sh - st->prev_sh >= FM_STEP_POW2 || st->prev_sh - sh >= FM_STEP_POW2)) {
            o[0] = o[3];
            o[1] = o[3];
            o[2] = o[3];
        }
        st->prev_sh = sh;
    }

    st->prev_w = pw;
    st->prev_zf = pzf;
    st->px = px;
    st->py = py;
    st->last_ang = last;
    st->dsp_s0 = s0;
    st->dsp_s1 = s1;
}
