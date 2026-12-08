/*
 * r7_fm_bridge.c: Standalone integer-only 30.72 Msps IQ -> 7.68 Msps int8 FM video bridge.
 *
 * Pipeline per 4 input complex samples:
 *   1. Integer NCO frequency shift (256-entry Q15 sin LUT)
 *   2. 7-tap half-band IQ LPF [-1, 0, 9, 16, 9, 0, -1] >> 5 with /2 decimation (15.36 Msps)
 *   3. Fast FM discriminator (fm_demod_process_fast)
 *   4. 2-tap averaging LPF with /2 decimation (7.68 Msps) -> Q7 int8 (7.68 MB/s)
 */
#include "r7_fm_bridge.h"
#include "video_ring.h"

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
    return (int8_t)(x > 127 ? 127 : (x < -128 ? -128 : x));
}

void r7_bridge_init(r7_fm_bridge_t *b, int32_t fs_in_hz, int32_t ddc_shift_hz, int invert)
{
    int i;
    b->nco_phase = 0;
    b->nco_step = (uint32_t)((int64_t)ddc_shift_hz * 4294967296LL / fs_in_hz);
    for (i = 0; i < 6; i++) {
        b->iq_hist_i[i] = 0;
        b->iq_hist_q[i] = 0;
    }
    b->iq_phase = 0;
    b->vid_prev = 0;
    b->vid_phase = 0;
    fm_demod_init(&b->fm, invert);
}

int r7_bridge_process(r7_fm_bridge_t *b, const int16_t *iq, int n, int8_t *out_i8)
{
    int k, n15 = 0, n7 = 0;
    const int do_ddc = (b->nco_step != 0);

    if (n > R7_BRIDGE_BLOCK_MAX)
        n = R7_BRIDGE_BLOCK_MAX;

    /* Stage 1: DDC + 7-tap half-band IQ LPF /2 (30.72 -> 15.36 Msps) */
    for (k = 0; k < n; k++) {
        int32_t iv = iq[2 * k];
        int32_t qv = iq[2 * k + 1];
        int32_t fi, fq;

        if (do_ddc) {
            uint8_t idx = (uint8_t)(b->nco_phase >> 24);
            int32_t s = br_sin_q15[idx];
            int32_t c = br_sin_q15[(uint8_t)(idx + 64u)];
            int32_t ri = (iv * c - qv * s) >> 15;
            int32_t rq = (iv * s + qv * c) >> 15;
            b->nco_phase += b->nco_step;
            iv = br_sat16(ri);
            qv = br_sat16(rq);
        }

        fi = (-b->iq_hist_i[0] + 9 * b->iq_hist_i[2] + 16 * b->iq_hist_i[3] +
              9 * b->iq_hist_i[4] - iv + 16) >> 5;
        fq = (-b->iq_hist_q[0] + 9 * b->iq_hist_q[2] + 16 * b->iq_hist_q[3] +
              9 * b->iq_hist_q[4] - qv + 16) >> 5;
        b->iq_hist_i[0] = b->iq_hist_i[1];
        b->iq_hist_i[1] = b->iq_hist_i[2];
        b->iq_hist_i[2] = b->iq_hist_i[3];
        b->iq_hist_i[3] = b->iq_hist_i[4];
        b->iq_hist_i[4] = b->iq_hist_i[5];
        b->iq_hist_i[5] = (int16_t)iv;
        b->iq_hist_q[0] = b->iq_hist_q[1];
        b->iq_hist_q[1] = b->iq_hist_q[2];
        b->iq_hist_q[2] = b->iq_hist_q[3];
        b->iq_hist_q[3] = b->iq_hist_q[4];
        b->iq_hist_q[4] = b->iq_hist_q[5];
        b->iq_hist_q[5] = (int16_t)qv;

        if (b->iq_phase == 0) {
            b->scratch_iq[2 * n15] = br_sat16(fi);
            b->scratch_iq[2 * n15 + 1] = br_sat16(fq);
            n15++;
        }
        b->iq_phase ^= 1;
    }

    /* Stage 2: Fast FM discriminator at 15.36 Msps */
    fm_demod_process_fast(&b->fm, b->scratch_iq, b->scratch_fm, n15);

    /* Stage 3: /2 averaging decimation to 7.68 Msps int8 (7.68 MB/s) */
    for (k = 0; k < n15; k++) {
        int32_t v = b->scratch_fm[k];
        if (b->vid_phase == 1) {
            int32_t avg = (v + b->vid_prev + 256) >> 9; /* avg of two Q15 -> Q7 int8 */
            out_i8[n7++] = br_sat8(avg);
        }
        b->vid_prev = (int16_t)v;
        b->vid_phase ^= 1;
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
