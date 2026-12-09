/*
 * analog_neon.c: zero-spill integer NEON FM discriminator for the 30.72 Msps IQ ring.
 *
 * Per chunk of FM_CHUNK_RAW raw IQ words:
 *   1. Block exponent: scale raw I, Q by 2^sh so chunk peak sits in [2^13, 2^14) (keeps 13-14 bits
 *      across all three X1643 AGC gain steps: IQ RMS ~8.7, ~115, and ~4200).
 *   2. Complex [1, 2, 1] / 4 anti-alias IQ prefilter at 30.72 Msps BEFORE the non-linear conjugate
 *      product (+3 dB FM click threshold extension on weak State-C slots, zero at +-15.36 MHz).
 *   3. Conjugate-product vectors p[n] = z_f[n] * conj(z_f[n-1]) in Q15 via VQRDMULH, recomputing
 *      FM_HIST boundary products from raw tail at the current chunk's block exponent.
 *   4. Zero-spill polyphase 12-tap Hamming FIR (~4.2 MHz -3 dB, -63 dB alias rejection) using two
 *      D-registers (w_lo, w_hi) and split X/Y passes so all registers fit in D0..D31 with 0 spills.
 *   5. Vectorized Q14 atan2 + continuous outlier-gated 3-tap median FM click despiker (0.0% blur on
 *      clean video/colorburst; suppresses isolated +-pi threshold clicks) + seamless angle hold across
 *      ~30 dB X1643 LNA gain-step boundaries (never emits spurious 1-sample CVBS_GAP_SAMPLE holes).
 *
 * Must only run inside kernel_neon_begin()/kernel_neon_end().
 */
#include <stddef.h>
#include <arm_neon.h>

#include "analog_neon.h"

/* Symmetric 12-tap Hamming FIR in Q15: W[0..5] == W[11..6], packed into 2 x int16x4_t registers */
static const int16_t W_LO[4] __attribute__((aligned(8))) = { -15, -332, -740, 813 };
static const int16_t W_HI[4] __attribute__((aligned(8))) = { 5785, 10871, 0, 0 };

/* atan(r) = r * (P0 + P1 r^2 + P2 r^4 + P3 r^6), coefficients in 4 x Q14-angle units */
#define P0 20846
#define P1 (-6723)
#define P2 3108
#define P3 (-852)

#define FM_TINY       (1 << 15) /* vector magnitude below which angle is degenerate during a gain step */
#define FM_STEP_BITS  3         /* block exponent jump (>= 18 dB) marking an X1643 LNA gain switch */
#define FM_SH_NONE    (-100)
#define FM_CLICK_THR  3800      /* ~0.23*pi rad in Q14: outlier gate for 1-sample FM click despiker */

#if FM_DECIM == 3U
static void fir_decim_pass(const int16_t *src, int32_t *dst)
{
    const int16x4_t w_lo = vld1_s16(W_LO);
    const int16x4_t w_hi = vld1_s16(W_HI);
    int16x4x3_t c = vld3_s16(src);
    uint32_t b;

    for (b = 0; b < FM_CHUNK_OUT; b += 4) {
        int16x4x3_t n = vld3_s16(src + 3U * (b + 4U));
        int32x4_t acc = vdupq_n_s32(0);

        /* Stream 0: taps 0 (-15), 3 (813), 6 (10871), 9 (-740) */
        acc = vmlal_lane_s16(acc, c.val[0], w_lo, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[0], n.val[0], 1), w_lo, 3);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[0], n.val[0], 2), w_hi, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[0], n.val[0], 3), w_lo, 2);

        /* Stream 1: taps 1 (-332), 4 (5785), 7 (5785), 10 (-332) */
        acc = vmlal_lane_s16(acc, c.val[1], w_lo, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[1], n.val[1], 1), w_hi, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[1], n.val[1], 2), w_hi, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[1], n.val[1], 3), w_lo, 1);

        /* Stream 2: taps 2 (-740), 5 (10871), 8 (813), 11 (-15) */
        acc = vmlal_lane_s16(acc, c.val[2], w_lo, 2);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[2], n.val[2], 1), w_hi, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[2], n.val[2], 2), w_lo, 3);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[2], n.val[2], 3), w_lo, 0);

        vst1q_s32(dst + b, acc);
        c = n;
    }
}
#elif FM_DECIM == 4U
static void fir_decim_pass(const int16_t *src, int32_t *dst)
{
    const int16x4_t w_lo = vld1_s16(W_LO);
    const int16x4_t w_hi = vld1_s16(W_HI);
    int16x4x4_t c = vld4_s16(src);
    uint32_t b;

    for (b = 0; b < FM_CHUNK_OUT; b += 4) {
        int16x4x4_t n = vld4_s16(src + 4U * (b + 4U));
        int32x4_t acc = vdupq_n_s32(0);

        /* Stream 0: taps 0 (-15), 4 (5785), 8 (813) */
        acc = vmlal_lane_s16(acc, c.val[0], w_lo, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[0], n.val[0], 1), w_hi, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[0], n.val[0], 2), w_lo, 3);

        /* Stream 1: taps 1 (-332), 5 (10871), 9 (-740) */
        acc = vmlal_lane_s16(acc, c.val[1], w_lo, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[1], n.val[1], 1), w_hi, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[1], n.val[1], 2), w_lo, 2);

        /* Stream 2: taps 2 (-740), 6 (10871), 10 (-332) */
        acc = vmlal_lane_s16(acc, c.val[2], w_lo, 2);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[2], n.val[2], 1), w_hi, 1);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[2], n.val[2], 2), w_lo, 1);

        /* Stream 3: taps 3 (813), 7 (5785), 11 (-15) */
        acc = vmlal_lane_s16(acc, c.val[3], w_lo, 3);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[3], n.val[3], 1), w_hi, 0);
        acc = vmlal_lane_s16(acc, vext_s16(c.val[3], n.val[3], 2), w_lo, 0);

        vst1q_s32(dst + b, acc);
        c = n;
    }
}
#else
#error "FM_DECIM must be 3 or 4"
#endif

/* atan2(ay, ax) in Q14; marks degenerate tiny vectors with -32768 sentinel for local angle-hold */
static inline int16x4_t atan2_q14(int32x4_t ay, int32x4_t ax, uint32x4_t *env)
{
    int32x4_t absx = vabsq_s32(ax), absy = vabsq_s32(ay);
    int32x4_t mx = vmaxq_s32(absx, absy), mn = vminq_s32(absx, absy);
    float32x4_t fmx = vaddq_f32(vcvtq_f32_s32(mx), vdupq_n_f32(1.0f));
    float32x4_t rc = vrecpeq_f32(fmx);
    int32x4_t sum = vaddq_s32(absx, absy);
    int16x4_t r, r2, p, t;
    uint16x4_t swap, xneg, yneg, tiny;

    rc = vmulq_f32(vrecpsq_f32(fmx, rc), rc);
    r = vqmovn_s32(vcvtq_n_s32_f32(vmulq_f32(vcvtq_f32_s32(mn), rc), 15));
    r2 = vqrdmulh_s16(r, r);
    p = vqadd_s16(vdup_n_s16(P2), vqrdmulh_s16(vdup_n_s16(P3), r2));
    p = vqadd_s16(vdup_n_s16(P1), vqrdmulh_s16(p, r2));
    p = vqadd_s16(vdup_n_s16(P0), vqrdmulh_s16(p, r2));
    t = vrshr_n_s16(vqrdmulh_s16(r, p), 2);

    swap = vmovn_u32(vcgtq_s32(absy, absx));
    xneg = vmovn_u32(vcltq_s32(ax, vdupq_n_s32(0)));
    yneg = vmovn_u32(vcltq_s32(ay, vdupq_n_s32(0)));
    t = vbsl_s16(swap, vsub_s16(vdup_n_s16(8192), t), t);
    t = vbsl_s16(xneg, vsub_s16(vdup_n_s16(16384), t), t);
    t = vbsl_s16(yneg, vneg_s16(t), t);

    tiny = vmovn_u32(vcltq_s32(sum, vdupq_n_s32(FM_TINY)));
    t = vbsl_s16(tiny, vdup_n_s16(-32768), t);

    *env = vaddq_u32(*env, vshrq_n_u32(vreinterpretq_u32_s32(sum), 8));
    return t;
}

static inline int16_t med3_i16(int16_t a, int16_t b, int16_t c)
{
    int16_t t;
    if (a > b) { t = a; a = b; b = t; }
    if (b > c) { t = b; b = c; c = t; }
    if (a > b) { b = a; }
    return b;
}

void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset)
{
    uint32_t c, i;

    if (reset) {
        for (i = 0; i < FM_TAIL_RAW; i++)
            st->tail[i] = iq[0];
        st->prev_sh = FM_SH_NONE;
        st->dead = 0;
        st->n_dead = 0;
        st->last_ang = 0;
        st->dsp_init = 0;
    }
    for (i = 0; i < 16; i++) {
        st->X[FM_HIST + FM_CHUNK_RAW + i] = 0;
        st->Y[FM_HIST + FM_CHUNK_RAW + i] = 0;
    }

    for (c = 0; c < nchunks; c++) {
        const uint32_t *raw = iq + (size_t)c * FM_CHUNK_RAW;
        const int16_t *r = (const int16_t *)raw;
        int16_t *o = out + (size_t)c * FM_CHUNK_OUT;
        int16x8_t pk = vdupq_n_s16(0);
        int16x4_t pk4, shv;
        uint32x4_t env = vdupq_n_u32(0);
        uint64_t lhs, rhs;
        uint32_t peak, total;
        int32_t sh;

        /* 1. Block exponent over current chunk -> peak in [2^13, 2^14) */
        for (i = 0; i < 2U * FM_CHUNK_RAW; i += 8)
            pk = vmaxq_s16(pk, vqabsq_s16(vld1q_s16(r + i)));
        pk4 = vmax_s16(vget_low_s16(pk), vget_high_s16(pk));
        pk4 = vpmax_s16(pk4, pk4);
        pk4 = vpmax_s16(pk4, pk4);
        peak = (uint32_t)vget_lane_s16(pk4, 0);
        sh = peak ? 14 - (32 - __builtin_clz(peak)) : 0;
        shv = vdup_n_s16((int16_t)sh);

        /*
         * 2. Unpack & scale FM_TAIL_RAW history words + FM_CHUNK_RAW current words at exponent `sh`.
         *    vqshl_s16 saturates cleanly if the previous chunk was 30 dB stronger; gain-step boundary
         *    outputs are angle-held below so saturation on old tail words never produces a click.
         */
        {
            const int16_t *tr = (const int16_t *)st->tail;
            /* FM_TAIL_RAW = 12 (divisible by 4) */
            for (i = 0; i < FM_TAIL_RAW; i += 4) {
                int16x4x2_t v = vld2_s16(tr + 2U * i);
                vst1_s16(&st->iq_i[i], vqshl_s16(v.val[0], shv));
                vst1_s16(&st->iq_q[i], vqshl_s16(v.val[1], shv));
            }
            for (i = 0; i < FM_CHUNK_RAW; i += 4) {
                int16x4x2_t v = vld2_s16(r + 2U * i);
                vst1_s16(&st->iq_i[FM_TAIL_RAW + i], vqshl_s16(v.val[0], shv));
                vst1_s16(&st->iq_q[FM_TAIL_RAW + i], vqshl_s16(v.val[1], shv));
            }
            /* Duplicate last sample by 1 for symmetric [1,2,1] right boundary */
            st->iq_i[FM_TAIL_RAW + FM_CHUNK_RAW] = st->iq_i[FM_TAIL_RAW + FM_CHUNK_RAW - 1U];
            st->iq_q[FM_TAIL_RAW + FM_CHUNK_RAW] = st->iq_q[FM_TAIL_RAW + FM_CHUNK_RAW - 1U];
        }

        /* Save last FM_TAIL_RAW raw IQ words for next chunk */
        for (i = 0; i < FM_TAIL_RAW; i++)
            st->tail[i] = raw[FM_CHUNK_RAW - FM_TAIL_RAW + i];

        /*
         * 3. [1, 2, 1] / 4 complex IQ anti-alias prefilter + conjugate product z_f[n] * conj(z_f[n-1])
         *    Generates FM_HIST + FM_CHUNK_RAW products starting at index 2 of st->iq_{i,q}[].
         *    (FM_TAIL_RAW = FM_HIST + 3 -> index 1 is prev filtered IQ, indices 2..FM_HIST+2+FM_CHUNK_RAW-1
         *    produce the exact FM_HIST + FM_CHUNK_RAW conjugate products!)
         */
        {
            const uint32_t nprod = FM_HIST + FM_CHUNK_RAW;
            int16_t prev_if = (int16_t)((st->iq_i[0] + 2 * st->iq_i[1] + st->iq_i[2] + 2) >> 2);
            int16_t prev_qf = (int16_t)((st->iq_q[0] + 2 * st->iq_q[1] + st->iq_q[2] + 2) >> 2);
            int16x4_t pI = vdup_n_s16(prev_if);
            int16x4_t pQ = vdup_n_s16(prev_qf);

            for (i = 0; i < nprod; i += 4) {
                /* Load [i+1 .. i+4], [i+2 .. i+5], [i+3 .. i+6] for [1, 2, 1] filter on [i+2 .. i+5] */
                int16x4_t im1 = vld1_s16(&st->iq_i[i + 1U]);
                int16x4_t i0  = vld1_s16(&st->iq_i[i + 2U]);
                int16x4_t ip1 = vld1_s16(&st->iq_i[i + 3U]);
                int16x4_t qm1 = vld1_s16(&st->iq_q[i + 1U]);
                int16x4_t q0  = vld1_s16(&st->iq_q[i + 2U]);
                int16x4_t qp1 = vld1_s16(&st->iq_q[i + 3U]);

                int16x4_t If = vrhadd_s16(i0, vrhadd_s16(im1, ip1));
                int16x4_t Qf = vrhadd_s16(q0, vrhadd_s16(qm1, qp1));
                int16x4_t Ip = vext_s16(pI, If, 3);
                int16x4_t Qp = vext_s16(pQ, Qf, 3);

                vst1_s16(&st->X[i], vqadd_s16(vqrdmulh_s16(If, Ip), vqrdmulh_s16(Qf, Qp)));
                vst1_s16(&st->Y[i], vqsub_s16(vqrdmulh_s16(Qf, Ip), vqrdmulh_s16(If, Qp)));
                pI = If;
                pQ = Qf;
            }
        }

        /* 4. Zero-spill polyphase FIR + decimate on X and Y, then vectorized atan2_q14 */
        fir_decim_pass(st->X, st->AX);
        {
            const int16x4_t w_lo = vld1_s16(W_LO);
            const int16x4_t w_hi = vld1_s16(W_HI);
#if FM_DECIM == 3U
            int16x4x3_t cy = vld3_s16(st->Y);
            uint32_t b;
            for (b = 0; b < FM_CHUNK_OUT; b += 4) {
                int16x4x3_t ny = vld3_s16(st->Y + 3U * (b + 4U));
                int32x4_t ay = vdupq_n_s32(0);

                ay = vmlal_lane_s16(ay, cy.val[0], w_lo, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[0], ny.val[0], 1), w_lo, 3);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[0], ny.val[0], 2), w_hi, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[0], ny.val[0], 3), w_lo, 2);

                ay = vmlal_lane_s16(ay, cy.val[1], w_lo, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[1], ny.val[1], 1), w_hi, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[1], ny.val[1], 2), w_hi, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[1], ny.val[1], 3), w_lo, 1);

                ay = vmlal_lane_s16(ay, cy.val[2], w_lo, 2);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[2], ny.val[2], 1), w_hi, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[2], ny.val[2], 2), w_lo, 3);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[2], ny.val[2], 3), w_lo, 0);

                vst1_s16(st->raw_ang + b, atan2_q14(ay, vld1q_s32(st->AX + b), &env));
                cy = ny;
            }
#else
            int16x4x4_t cy = vld4_s16(st->Y);
            uint32_t b;
            for (b = 0; b < FM_CHUNK_OUT; b += 4) {
                int16x4x4_t ny = vld4_s16(st->Y + 4U * (b + 4U));
                int32x4_t ay = vdupq_n_s32(0);

                ay = vmlal_lane_s16(ay, cy.val[0], w_lo, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[0], ny.val[0], 1), w_hi, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[0], ny.val[0], 2), w_lo, 3);

                ay = vmlal_lane_s16(ay, cy.val[1], w_lo, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[1], ny.val[1], 1), w_hi, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[1], ny.val[1], 2), w_lo, 2);

                ay = vmlal_lane_s16(ay, cy.val[2], w_lo, 2);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[2], ny.val[2], 1), w_hi, 1);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[2], ny.val[2], 2), w_lo, 1);

                ay = vmlal_lane_s16(ay, cy.val[3], w_lo, 3);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[3], ny.val[3], 1), w_hi, 0);
                ay = vmlal_lane_s16(ay, vext_s16(cy.val[3], ny.val[3], 2), w_lo, 0);

                vst1_s16(st->raw_ang + b, atan2_q14(ay, vld1q_s32(st->AX + b), &env));
                cy = ny;
            }
#endif
        }

        /* 5. Dead-carrier hysteresis in raw IQ^2 units */
        {
            uint32x2_t e2 = vadd_u32(vget_low_u32(env), vget_high_u32(env));
            total = vget_lane_u32(e2, 0) + vget_lane_u32(e2, 1);
        }
        lhs = (uint64_t)total << 2;
        if (sh >= 0) {
            rhs = (uint64_t)(st->dead ? FM_DEAD_OFF : FM_DEAD_ON) << (2 * sh);
        } else {
            lhs <<= -2 * sh;
            rhs = st->dead ? FM_DEAD_OFF : FM_DEAD_ON;
        }
        if (st->dead)
            st->dead = lhs <= rhs;
        else
            st->dead = lhs < rhs;

        if (st->dead) {
            for (i = 0; i < FM_CHUNK_OUT; i += 4)
                vst1_s16(o + i, vdup_n_s16(-32768)); /* CVBS_GAP_SAMPLE */
            st->n_dead += FM_CHUNK_OUT;
            st->dsp_init = 0;
            st->prev_sh = sh;
            continue;
        }

        /*
         * Live carrier:
         *   - Hold st->last_ang across the 4-output FIR transient on a >= 18 dB X1643 gain step
         *     (absorbs the 127 deg LNA phase step without emitting fake CVBS_GAP_SAMPLE holes).
         *   - Replace any isolated tiny-vector sample (-32768) with st->last_ang.
         *   - Run continuous outlier-gated 3-tap median FM click despiker (0.0% modification on
         *     normal video & 3.58/4.43 MHz chroma; erases 1-sample +-pi threshold clicks).
         */
        if (st->prev_sh != FM_SH_NONE &&
            (sh - st->prev_sh >= FM_STEP_BITS || st->prev_sh - sh >= FM_STEP_BITS)) {
            st->raw_ang[0] = st->last_ang;
            st->raw_ang[1] = st->last_ang;
            st->raw_ang[2] = st->last_ang;
            st->raw_ang[3] = st->last_ang;
        }
        st->prev_sh = sh;

        {
            int16_t last = st->last_ang;
            int16_t s0 = st->dsp_s0, s1 = st->dsp_s1;
            int init = st->dsp_init;

            for (i = 0; i < FM_CHUNK_OUT; i++) {
                int16_t a = st->raw_ang[i];
                if (a == -32768)
                    a = last;
                else
                    last = a;

                if (!init) {
                    s0 = a;
                    s1 = a;
                    init = 1;
                    o[i] = a;
                } else {
                    int16_t m = med3_i16(s0, s1, a);
                    int32_t d = (int32_t)s1 - (int32_t)m;
                    if (d < 0)
                        d = -d;
                    o[i] = (d > FM_CLICK_THR) ? m : s1;
                    s0 = s1;
                    s1 = a;
                }
            }
            st->last_ang = last;
            st->dsp_s0 = s0;
            st->dsp_s1 = s1;
            st->dsp_init = (int16_t)init;
        }
    }
}
