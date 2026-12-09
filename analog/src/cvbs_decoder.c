#include "cvbs_decoder.h"

#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define RING_SIZE (1 << CVBS_RING_BITS)
#define RING_MASK (RING_SIZE - 1)
#define LOCK_EDGES 5        /* consecutive well-spaced hsyncs needed to lock */
#define MAX_COAST 50        /* lines without an edge before declaring lock lost */
#define RELOCK_MIN_COAST 8  /* only allow out-of-window phase relock after >= 8 missed HSYNCs */
#define RELOCK_EDGES 6      /* consecutive 1H-spaced edges required for phase relock */
#define RELEARN_LINES 1200  /* ~77 ms without an accepted level measurement -> re-learn */
#define LEVEL_ALT_LINES 100 /* consistent out-of-range level measurements before adopting them */

/* Quarter-wave Q14 sine LUT: sin(pi/2 * i / 256) * 16384 for i = 0..256 (zero libm needed) */
static const int16_t k_qsin_q14[257] = {
        0,   101,   201,   302,   402,   503,   603,   704,   804,   904,  1005,  1105,  1205,  1306,  1406,  1506,
     1606,  1706,  1806,  1906,  2006,  2105,  2205,  2305,  2404,  2503,  2603,  2702,  2801,  2900,  2999,  3098,
     3196,  3295,  3393,  3492,  3590,  3688,  3786,  3883,  3981,  4078,  4176,  4273,  4370,  4467,  4563,  4660,
     4756,  4852,  4948,  5044,  5139,  5235,  5330,  5425,  5520,  5614,  5708,  5803,  5897,  5990,  6084,  6177,
     6270,  6363,  6455,  6547,  6639,  6731,  6823,  6914,  7005,  7096,  7186,  7276,  7366,  7456,  7545,  7635,
     7723,  7812,  7900,  7988,  8076,  8163,  8250,  8337,  8423,  8509,  8595,  8680,  8765,  8850,  8935,  9019,
     9102,  9186,  9269,  9352,  9434,  9516,  9598,  9679,  9760,  9841,  9921, 10001, 10080, 10159, 10238, 10316,
    10394, 10471, 10549, 10625, 10702, 10778, 10853, 10928, 11003, 11077, 11151, 11224, 11297, 11370, 11442, 11514,
    11585, 11656, 11727, 11797, 11866, 11935, 12004, 12072, 12140, 12207, 12274, 12340, 12406, 12472, 12537, 12601,
    12665, 12729, 12792, 12854, 12916, 12978, 13039, 13100, 13160, 13219, 13279, 13337, 13395, 13453, 13510, 13567,
    13623, 13678, 13733, 13788, 13842, 13896, 13949, 14001, 14053, 14104, 14155, 14206, 14256, 14305, 14354, 14402,
    14449, 14497, 14543, 14589, 14635, 14680, 14724, 14768, 14811, 14854, 14896, 14937, 14978, 15019, 15059, 15098,
    15137, 15175, 15213, 15250, 15286, 15322, 15357, 15392, 15426, 15460, 15493, 15525, 15557, 15588, 15619, 15649,
    15679, 15707, 15736, 15763, 15791, 15817, 15843, 15868, 15893, 15917, 15941, 15964, 15986, 16008, 16029, 16049,
    16069, 16088, 16107, 16125, 16143, 16160, 16176, 16192, 16207, 16221, 16235, 16248, 16261, 16273, 16284, 16295,
    16305, 16315, 16324, 16332, 16340, 16347, 16353, 16359, 16364, 16369, 16373, 16376, 16379, 16381, 16383, 16384,
    16384,
};

static inline int32_t lut_sin_q14(uint32_t ph_q32)
{
    uint32_t idx = (ph_q32 >> 22) & 1023U;
    uint32_t q = idx >> 8;
    uint32_t f = idx & 255U;
    int32_t v = (q & 1U) ? k_qsin_q14[256U - f] : k_qsin_q14[f];
    return (q & 2U) ? -v : v;
}

static inline int32_t lut_cos_q14(uint32_t ph_q32)
{
    return lut_sin_q14(ph_q32 + 0x40000000U);
}

/* Integer sqrt for 64-bit non-negative input */
static uint32_t isqrt64(uint64_t x)
{
    uint64_t op = x, res = 0, one = (uint64_t)1 << 62;
    while (one > op)
        one >>= 2;
    while (one != 0) {
        if (op >= res + one) {
            op -= res + one;
            res = (res >> 1) + one;
        } else {
            res >>= 1;
        }
        one >>= 2;
    }
    return (uint32_t)res;
}

/* Freestanding integer atan2 returning Q32 phase (-2^31..+2^31 == -pi..+pi, < 0.015 deg error) */
static int32_t atan2_q32(int32_t y, int32_t x)
{
    int32_t ax = x < 0 ? -x : x;
    int32_t ay = y < 0 ? -y : y;
    int32_t mx = ax > ay ? ax : ay;
    int32_t mn = ax < ay ? ax : ay;
    int32_t r_q15, r2, p, t_q14, ang_q14;

    if (mx == 0)
        return 0;
    r_q15 = (int32_t)(((int64_t)mn << 15) / mx);
    r2 = (int32_t)(((int64_t)r_q15 * r_q15 + 16384) >> 15);
    p = 3108 + (int32_t)(((int64_t)(-852) * r2 + 16384) >> 15);
    p = -6723 + (int32_t)(((int64_t)p * r2 + 16384) >> 15);
    p = 20846 + (int32_t)(((int64_t)p * r2 + 16384) >> 15);
    t_q14 = (int32_t)(((int64_t)r_q15 * p + 32768) >> 17); /* 0..4096 (0..pi/4) */

    ang_q14 = (ay > ax) ? (8192 - t_q14) : t_q14;
    if (x < 0)
        ang_q14 = 16384 - ang_q14;
    if (y < 0)
        ang_q14 = -ang_q14;
    return (int32_t)((uint32_t)ang_q14 << 17);
}

/* ns -> samples (integer); fs_khz * ns stays below 2^31 for ns < 139 us at 15.36 MHz. */
static int32_t ns_to_samples(int32_t fs_khz, int32_t ns)
{
    return (int32_t)(((int64_t)fs_khz * ns + 500000) / 1000000);
}

static int32_t ns_to_q8(int32_t fs_khz, int32_t ns)
{
    return (int32_t)(((int64_t)fs_khz * ns * 256 + 500000) / 1000000);
}

static int32_t iabs32(int32_t x) { return x < 0 ? -x : x; }

struct std_timing {
    int32_t line_ns, act_start_ns, act_len_ns;
    int32_t blank_from_ns, blank_to_ns;
    int first_active_k[2]; /* field 1, field 2 */
    int active_lines;
    int height;
    int lines_per_frame;
    int white_num, white_den; /* (white - blank) / (blank - sync tip) */
    uint32_t fsc_hz;
};

/*
 * k = 0 is the first line start strictly after the first broad pulse of a field.
 * PAL (BT.470): field 1 broad pulses start at line 1 -> k=0 is line 2, so
 *   line 23 (first active, top half-line) is k=21; field 2 broad starts mid-line 313
 *   -> k=0 is line 314, first active line 336 is k=22.
 * NTSC (SMPTE 170M): field 1 broad at line 4 -> k=0 line 5, line 21 is k=16;
 *   field 2 broad mid-line 266 -> k=0 line 267, line 284 is k=17.
 */
static const struct std_timing std_tab[2] = {
    /* PAL */  {64000, 10500, 52000, 5600, 9800, {21, 22}, 288, 576, 625, 7, 3, 4433619U},
    /* NTSC */ {63556,  9400, 52660, 5400, 8900, {16, 17}, 240, 480, 525, 5, 2, 3579545U},
};

int cvbs_decoder_init(cvbs_decoder_t *d, int32_t fs_hz, cvbs_standard_t std,
                      cvbs_frame_cb cb, void *user)
{
    const struct std_timing *s;
    int32_t fs_khz = fs_hz / 1000;
    int32_t act_len_q8;
    int i;

    if ((int)std < 0 || (int)std > 1 || fs_khz < 3000 || fs_khz > 32000)
        return -1;
    s = &std_tab[std];

    memset(d, 0, sizeof(*d));
    memset(d->frame_uv, 128, sizeof(d->frame_uv));

    d->std_is_ntsc = (std == CVBS_NTSC) ? 1 : 0;
    d->line_nom_q8 = ns_to_q8(fs_khz, s->line_ns);
    if ((d->line_nom_q8 >> 8) * 2 >= RING_SIZE)
        return -1;
    d->win_q8 = d->line_nom_q8 / 12; /* ~ +/-5.3 us */
    d->act_start_q8 = ns_to_q8(fs_khz, s->act_start_ns);
    act_len_q8 = ns_to_q8(fs_khz, s->act_len_ns);
    d->step_q16 = (int32_t)(((int64_t)act_len_q8 << 8) / CVBS_OUT_WIDTH);
    d->tip_from = ns_to_samples(fs_khz, 1000);
    d->tip_to = ns_to_samples(fs_khz, 3700);
    d->blank_from = ns_to_samples(fs_khz, s->blank_from_ns);
    d->blank_to = ns_to_samples(fs_khz, s->blank_to_ns);
    d->burst_from = ns_to_samples(fs_khz, 5300);
    d->burst_to = ns_to_samples(fs_khz, 7800);
    d->hsync_min = ns_to_samples(fs_khz, 3500);
    d->hsync_max = ns_to_samples(fs_khz, 7000);
    d->broad_min = ns_to_samples(fs_khz, 15000);
    d->first_k[0] = s->first_active_k[0];
    d->first_k[1] = s->first_active_k[1];
    d->active_lines = s->active_lines;
    d->field_k_lo = s->lines_per_frame / 2 - 2;
    d->field_k_hi = s->lines_per_frame / 2 + 2;
    d->len_k[0] = s->lines_per_frame / 2 - 1;
    d->len_k[1] = s->lines_per_frame / 2;
    d->field_q8 = (int32_t)((int64_t)d->line_nom_q8 * s->lines_per_frame / 2);
    d->stale_t = (d->field_q8 >> 8) * 3 / 2;
    d->height = s->height;
    d->white_num = s->white_num;
    d->white_den = s->white_den;
    d->line_len_q8 = d->line_nom_q8;
    d->cur_k = -1;
    d->on_frame = cb;
    d->user = user;

    /* Dedicated ~550 kHz sync-separator LPF + exact step-response midpoint delay compensation */
    if (fs_khz >= 9000) {
        d->sync_lpf_shift = 3;
        d->sync_delay_q8 = 1203;
    } else if (fs_khz >= 4500) {
        d->sync_lpf_shift = 2;
        d->sync_delay_q8 = 498;
    } else {
        d->sync_lpf_shift = 1;
        d->sync_delay_q8 = 128;
    }
    d->reacquire_win = (uint32_t)(fs_hz / 40); /* ~25 ms unlock watchdog window */

    /* Subcarrier colour parameters: enabled whenever Nyquist (fs/2) exceeds f_sc + 0.25 MHz */
    if ((uint32_t)fs_hz > s->fsc_hz * 2U + 500000U) {
        int m, c_q14 = 16384;
        d->chroma_capable = 1;
        d->fsc_dphi_q32 = (uint32_t)((((uint64_t)s->fsc_hz << 32) + ((uint32_t)fs_hz / 2U)) / (uint32_t)fs_hz);
        d->notch_stride = 1;
        for (m = 1; m <= 4; m++) {
            c_q14 = lut_cos_q14((uint32_t)m * d->fsc_dphi_q32);
            if (c_q14 <= 0) {
                d->notch_stride = m;
                break;
            }
        }
        /* Exact zero at f_sc & unit DC gain: b = 0.5 / (1 - cos(m*w_sc)), a = 1 - 2*b (all >= 0) */
        d->notch_b_q15 = (16384 * 16384 + ((16384 - c_q14) >> 1)) / (16384 - c_q14);
        d->notch_a_q15 = 32768 - 2 * d->notch_b_q15;
    }
    d->pal_v_sign = 1;

    d->mn = 32767;
    d->mx = -32768;
    for (i = 0; i < CVBS_OUT_WIDTH; i++)
        d->up_xstep[i] = i * d->step_q16;
    d->up_src_n = ((0xffff + (CVBS_OUT_WIDTH - 1) * d->step_q16) >> 16) + 2;
    /* 16-byte vtbl2 window holds 8 int16 samples (indices 0..7 -> rel <= 6 for rel+1 <= 7). */
    d->up_ok = (((0xffff + 7 * d->step_q16) >> 16) <= 6) && (d->up_src_n + 8 <= CVBS_UP_SRC_MAX);
    d->freerun_next_q8 = (uint32_t)d->line_nom_q8;
    return 0;
}

void cvbs_decoder_set_low_latency(cvbs_decoder_t *d, int enable, cvbs_line_cb on_line)
{
    d->low_latency = enable ? 1 : 0;
    d->on_line = on_line;
}

static int32_t ring_avg(const cvbs_decoder_t *d, uint32_t base, int32_t from, int32_t to)
{
    int32_t sum = 0;
    int32_t j;
    for (j = from; j < to; j++)
        sum += d->ring[(base + (uint32_t)j) & RING_MASK];
    return sum / (to - from);
}

static void update_levels(cvbs_decoder_t *d, uint32_t start)
{
    int32_t tip = ring_avg(d, start, d->tip_from, d->tip_to);
    int32_t blank = ring_avg(d, start, d->blank_from, d->blank_to);

    if (blank - tip < 256)
        return;
    if (d->levels_valid) {
        int32_t q = (d->blank - d->tip) >> 2;
        if (iabs32(tip - d->tip) > q || iabs32(blank - d->blank) > q) {
            if (d->alt_cnt > 0 && iabs32(tip - d->alt_tip) <= q && iabs32(blank - d->alt_blank) <= q) {
                d->alt_tip += (tip - d->alt_tip) >> 3;
                d->alt_blank += (blank - d->alt_blank) >> 3;
                d->alt_cnt++;
            } else {
                d->alt_tip = tip;
                d->alt_blank = blank;
                d->alt_cnt = 1;
            }
            if (d->alt_cnt < LEVEL_ALT_LINES)
                return;
            tip = d->alt_tip;
            blank = d->alt_blank;
            d->levels_valid = 0;
        }
    }
    d->alt_cnt = 0;
    d->unlocked_lines = 0;
    if (!d->levels_valid) {
        d->tip = tip;
        d->blank = blank;
        d->levels_valid = 1;
    } else {
        d->tip += (tip - d->tip) >> 3;
        d->blank += (blank - d->blank) >> 3;
    }
    d->thr = (d->tip + d->blank) >> 1;
    d->hyst = (d->blank - d->tip) / 10;
}

/*
 * Back-porch colourburst PLL (5.3..7.8 us after HSYNC falling edge).
 * Tracks carrier phase + crystal frequency drift (ppm) + PAL +-135 deg swinging-burst V-switch,
 * and gates d->color_locked by both burst amplitude and inter-line phase coherence.
 */
static void update_color_burst(cvbs_decoder_t *d, uint32_t start_q8)
{
    uint32_t base = start_q8 >> 8;
    int32_t n = d->burst_to - d->burst_from;
    int64_t acc_s = 0, acc_c = 0;
    int32_t mean = 0, i;
    int32_t sync_depth = d->blank - d->tip;

    if (!d->chroma_capable || n < 10 || sync_depth < 256)
        return;

    for (i = d->burst_from; i < d->burst_to; i++)
        mean += d->ring[(base + (uint32_t)i) & RING_MASK];
    mean /= n;

    for (i = d->burst_from; i < d->burst_to; i++) {
        uint32_t t_abs = base + (uint32_t)i;
        uint32_t ph = t_abs * d->fsc_dphi_q32;
        int32_t v = (int32_t)d->ring[t_abs & RING_MASK] - mean;
        acc_s += (int64_t)v * lut_sin_q14(ph);
        acc_c += (int64_t)v * lut_cos_q14(ph);
    }

    /* B = (-I_s, -I_c) in raw units * 16 (extra 4 fractional bits for weak-burst precision) */
    {
        int32_t b_re = (int32_t)((-2 * acc_s) / ((int64_t)n * 1024));
        int32_t b_im = (int32_t)((-2 * acc_c) / ((int64_t)n * 1024));
        int32_t amp16 = (int32_t)isqrt64((uint64_t)((int64_t)b_re * b_re + (int64_t)b_im * b_im));
        int32_t white16 = ((sync_depth * d->white_num) / d->white_den) << 4;
        /* Plausible burst: 2.5% .. 65% of 100-IRE white span (nominal 20% = 40 IRE p-p) */
        int32_t min_amp16 = white16 / 40;
        int32_t max_amp16 = (white16 * 13) / 20;

        if (amp16 >= min_amp16 && amp16 <= max_amp16) {
            if (d->pll_init == 0) {
                d->pll_c = b_re;
                d->pll_s = b_im;
                d->pll_inst_amp = amp16;
                d->pll_dphi_line = 0;
                d->pal_prev_bc = b_re;
                d->pal_prev_bs = b_im;
                d->pal_v_sign = 1;
                d->pll_rephase = 0;
                d->pll_init = d->std_is_ntsc ? 2 : 1;
            } else if (d->pll_rephase) {
                /* Instant 0-line phase snap after a 3.2 ms radio pause (preserves crystal drift & lock) */
                d->pll_rephase = 0;
                d->pll_inst_amp = (d->pll_inst_amp + amp16) >> 1;
                if (d->std_is_ntsc) {
                    d->pll_c = b_re;
                    d->pll_s = b_im;
                } else {
                    d->pal_prev_bc = b_re;
                    d->pal_prev_bs = b_im;
                    d->pll_init = 1;
                }
            } else if (!d->std_is_ntsc && d->pll_init == 1) {
                /* Instant 2-line PAL swinging-burst acquire */
                int64_t cross = (int64_t)b_im * d->pal_prev_bc - (int64_t)b_re * d->pal_prev_bs;
                int64_t dot   = (int64_t)b_re * d->pal_prev_bc + (int64_t)b_im * d->pal_prev_bs;
                int32_t dth = atan2_q32((int32_t)(cross >> 8), (int32_t)(dot >> 8));
                /* From -V (+45 deg in B) to +V (-45 deg in B), dth ~ -90 deg (-0x40000000) */
                int v_sign = (dth <= 0) ? 1 : -1;
                int32_t u_re, u_im;
                d->pal_v_sign = v_sign;
                if (v_sign > 0) {
                    u_re = (int32_t)(((int64_t)(b_re - b_im) * 11585) >> 14);
                    u_im = (int32_t)(((int64_t)(b_re + b_im) * 11585) >> 14);
                } else {
                    u_re = (int32_t)(((int64_t)(b_re + b_im) * 11585) >> 14);
                    u_im = (int32_t)(((int64_t)(b_im - b_re) * 11585) >> 14);
                }
                d->pll_c = u_re;
                d->pll_s = u_im;
                d->pll_inst_amp = (d->pll_inst_amp + amp16) >> 1;
                d->pal_prev_bc = b_re;
                d->pal_prev_bs = b_im;
                d->pll_init = 2;
            } else {
                uint32_t dp = (uint32_t)d->pll_dphi_line;
                int32_t cd = lut_cos_q14(dp), sd = lut_sin_q14(dp);
                int32_t rot_c = (int32_t)(((int64_t)d->pll_c * cd - (int64_t)d->pll_s * sd) >> 14);
                int32_t rot_s = (int32_t)(((int64_t)d->pll_c * sd + (int64_t)d->pll_s * cd) >> 14);
                int32_t u_re = b_re, u_im = b_im;

                d->pll_inst_amp += (amp16 - d->pll_inst_amp) >> 2;
                if (!d->std_is_ntsc) {
                    /* Im(B * conj(P)): < 0 => +V line, > 0 => -V line */
                    int64_t cross = (int64_t)b_im * rot_c - (int64_t)b_re * rot_s;
                    int v_sign = (cross <= 0) ? 1 : -1;
                    d->pal_v_sign = v_sign;
                    if (v_sign > 0) {
                        u_re = (int32_t)(((int64_t)(b_re - b_im) * 11585) >> 14);
                        u_im = (int32_t)(((int64_t)(b_re + b_im) * 11585) >> 14);
                    } else {
                        u_re = (int32_t)(((int64_t)(b_re + b_im) * 11585) >> 14);
                        u_im = (int32_t)(((int64_t)(b_im - b_re) * 11585) >> 14);
                    }
                    d->pal_prev_bc = b_re;
                    d->pal_prev_bs = b_im;
                }
                {
                    int64_t ec = (int64_t)u_im * rot_c - (int64_t)u_re * rot_s;
                    int64_t ed = (int64_t)u_re * rot_c + (int64_t)u_im * rot_s;
                    int32_t err = atan2_q32((int32_t)(ec >> 8), (int32_t)(ed >> 8));
                    int32_t lim = 0x0A000000; /* +-0.24 rad/line crystal drift clamp */
                    d->pll_dphi_line += err >> 4;
                    if (d->pll_dphi_line > lim)
                        d->pll_dphi_line = lim;
                    else if (d->pll_dphi_line < -lim)
                        d->pll_dphi_line = -lim;
                }
                d->pll_c = rot_c + ((u_re - rot_c) >> 2);
                d->pll_s = rot_s + ((u_im - rot_s) >> 2);
            }
        } else if (d->pll_init) {
            /* Coast burst PLL across noisy lines while decaying amplitude */
            uint32_t dp = (uint32_t)d->pll_dphi_line;
            int32_t cd = lut_cos_q14(dp), sd = lut_sin_q14(dp);
            int32_t rot_c = (int32_t)(((int64_t)d->pll_c * cd - (int64_t)d->pll_s * sd) >> 14);
            int32_t rot_s = (int32_t)(((int64_t)d->pll_c * sd + (int64_t)d->pll_s * cd) >> 14);
            d->pll_c = (rot_c * 15) >> 4;
            d->pll_s = (rot_s * 15) >> 4;
            if (!d->std_is_ntsc)
                d->pal_v_sign = -d->pal_v_sign;
        }

        if (d->pll_init == 2) {
            int32_t pll_amp = (int32_t)isqrt64((uint64_t)((int64_t)d->pll_c * d->pll_c +
                                                          (int64_t)d->pll_s * d->pll_s));
            int32_t inst = d->pll_inst_amp > 16 ? d->pll_inst_amp : 16;
            int32_t coh_q8 = (pll_amp << 8) / inst; /* |E[B]| / E[|B|] in Q8 (256 = 1.0) */

            if (!d->color_locked) {
                if (pll_amp > white16 / 28 && coh_q8 > 120) /* >3.5% span & >0.47 coherence */
                    d->color_locked = 1;
            } else {
                if (pll_amp < white16 / 50 || coh_q8 < 84)  /* <2.0% span or <0.33 coherence */
                    d->color_locked = 0;
            }
        }
    }
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
static void render_line_fast_buf(const cvbs_decoder_t *d, const int16_t *src, int32_t sub,
                                 uint8_t *out, int32_t blank, int32_t gain_q16)
{
    int16_t lv[CVBS_UP_SRC_MAX + 16] __attribute__((aligned(16)));
    int n = d->up_src_n, i, g;
    int32x4_t v_blank = vdupq_n_s32(blank), v_sub = vdupq_n_s32(sub);
    int32x4_t v_ffff = vdupq_n_s32(0xffff);
    int16x8_t lo_lim = vdupq_n_s16(-8192), hi_lim = vdupq_n_s16(8192);
    uint16x8_t k514 = vdupq_n_u16(514), k256 = vdupq_n_u16(256);

    for (i = 0; i < n; i += 8) {
        int16x8_t a = vld1q_s16(src + i);
        int32x4_t y_lo = vshrq_n_s32(
            vmulq_n_s32(vsubq_s32(vmovl_s16(vget_low_s16(a)), v_blank), gain_q16), 16);
        int32x4_t y_hi = vshrq_n_s32(
            vmulq_n_s32(vsubq_s32(vmovl_s16(vget_high_s16(a)), v_blank), gain_q16), 16);
        int16x8_t y = vcombine_s16(vqmovn_s32(y_lo), vqmovn_s32(y_hi));
        vst1q_s16(lv + i, vminq_s16(vmaxq_s16(y, lo_lim), hi_lim));
    }
    for (i = n; i < n + 8; i++)
        lv[i] = lv[n - 1];

    for (g = 0; g < CVBS_OUT_WIDTH / 8; g++) {
        int32x4_t p_lo = vaddq_s32(vld1q_s32(d->up_xstep + 8 * g), v_sub);
        int32x4_t p_hi = vaddq_s32(vld1q_s32(d->up_xstep + 8 * g + 4), v_sub);
        int32_t gb = (sub + d->up_xstep[8 * g]) >> 16;
        int32x4_t v_gb = vdupq_n_s32(gb);
        uint16x8_t rel = vreinterpretq_u16_s16(vcombine_s16(
            vmovn_s32(vsubq_s32(vshrq_n_s32(p_lo, 16), v_gb)),
            vmovn_s32(vsubq_s32(vshrq_n_s32(p_hi, 16), v_gb))));
        int16x8_t w = vcombine_s16(vmovn_s32(vshrq_n_s32(vandq_s32(p_lo, v_ffff), 1)),
                                   vmovn_s32(vshrq_n_s32(vandq_s32(p_hi, v_ffff), 1)));
        uint8x16_t ia = vreinterpretq_u8_u16(vmlaq_u16(k256, rel, k514));
        uint8x16_t ib = vaddq_u8(ia, vdupq_n_u8(2));
        uint8x16_t wb = vreinterpretq_u8_s16(vld1q_s16(lv + gb));
        uint8x8x2_t win = { { vget_low_u8(wb), vget_high_u8(wb) } };
        int16x8_t A = vreinterpretq_s16_u8(
            vcombine_u8(vtbl2_u8(win, vget_low_u8(ia)), vtbl2_u8(win, vget_high_u8(ia))));
        int16x8_t Bv = vreinterpretq_s16_u8(
            vcombine_u8(vtbl2_u8(win, vget_low_u8(ib)), vtbl2_u8(win, vget_high_u8(ib))));
        int16x8_t r = vaddq_s16(A, vqdmulhq_s16(vsubq_s16(Bv, A), w));
        vst1_u8(out + 8 * g, vqmovun_s16(r));
    }
}
#endif

static void resample_scalar_buf(const cvbs_decoder_t *d, const int16_t *src, int32_t sub,
                                uint8_t *out, int32_t blank, int32_t gain_q16)
{
    int x;
    for (x = 0; x < CVBS_OUT_WIDTH; x++) {
        int32_t pos = sub + x * d->step_q16;
        int32_t idx = pos >> 16;
        int32_t f = (pos & 0xffff) >> 1;
        int32_t a = src[idx];
        int32_t b = src[idx + 1];
        int32_t v = a + (((b - a) * f) >> 15);
        int32_t y = ((v - blank) * gain_q16) >> 16;
        out[x] = (uint8_t)(y < 0 ? 0 : (y > 255 ? 255 : y));
    }
}

/*
 * Demodulate isolated chroma c_pad[0 .. up_src_n + 10] (at timestamps base - 5 .. base + up_src_n + 5)
 * at the native input sample rate so 2*f_sc never aliases during 360-column UV resampling, filter
 * with a zero-phase 8x4 boxcar cascade (group delay = 0.000 samples, >> 5), apply 1H PAL delay comb,
 * and write 360 NV12 (Cb, Cr) pairs into d->frame_uv.
 */
static void demod_line_chroma_nv12(cvbs_decoder_t *d, const int16_t *c_pad, uint32_t line_base,
                                   uint32_t base, int32_t sub, int row, int32_t span)
{
    uint8_t *uv_out = &d->frame_uv[(size_t)(row >> 1) * CVBS_OUT_WIDTH];
    int32_t u_s[CVBS_UP_SRC_MAX + 16];
    int32_t v_s[CVBS_UP_SRC_MAX + 16];
    int32_t u8[CVBS_UP_SRC_MAX + 8];
    int32_t v8[CVBS_UP_SRC_MAX + 8];
    int16_t u_bb[CVBS_UP_SRC_MAX + 4];
    int16_t v_bb[CVBS_UP_SRC_MAX + 4];
    int32_t white_span = (span * d->white_num) / d->white_den;
    int32_t pll_amp16 = (int32_t)isqrt64((uint64_t)((int64_t)d->pll_c * d->pll_c +
                                                    (int64_t)d->pll_s * d->pll_s));
    /* Nominal 40 IRE p-p burst = 0.20 * white_span = (white_span << 4) / 5 in amp16 units */
    int32_t nom_amp16 = (white_span << 4) / 5;
    int32_t acc_q8 = (pll_amp16 > 16) ? ((nom_amp16 << 8) / pll_amp16) : 256;
    int32_t line_samps = (d->line_nom_q8 >> 8) > 0 ? (d->line_nom_q8 >> 8) : 512;
    int32_t drift_per_samp = d->pll_dphi_line / line_samps;
    uint32_t t_burst = line_base + (uint32_t)((d->burst_from + d->burst_to) >> 1);
    uint32_t t0 = base - 5U;
    int32_t dt0 = (int32_t)(t0 - t_burst);
    uint32_t ph0, dphi_eff, th;
    int32_t scale_cb_q14, scale_cr_q14;
    int n_c = d->up_src_n + 11;
    int use_pal_comb = (!d->std_is_ntsc && d->pal_comb_valid);
    int k, cx;

    if (white_span < 256)
        return;
    if (acc_q8 < 180)
        acc_q8 = 180;  /* 0.70x floor */
    else if (acc_q8 > 640)
        acc_q8 = 640;  /* 2.50x ceiling */

    /* P = |P|(cos(phi0) - j sin(phi0)) at t_burst => phi0(t_burst) = atan2(-P_im, P_re) */
    ph0 = (uint32_t)atan2_q32(-d->pll_s, d->pll_c);
    dphi_eff = d->fsc_dphi_q32 + (uint32_t)drift_per_samp;
    th = t0 * d->fsc_dphi_q32 - ph0 + (uint32_t)(dt0 * drift_per_samp);

    for (k = 0; k < n_c; k++) {
        int32_t cv = (int32_t)c_pad[k];
        u_s[k] = (cv * lut_sin_q14(th)) >> 13; /* 2 * C(t) * sin(th) => U in raw units */
        v_s[k] = (cv * lut_cos_q14(th)) >> 13; /* 2 * C(t) * cos(th) => +-V in raw units */
        th += dphi_eff;
    }

    /* Zero-phase 8x4 running boxcar cascade (total gain 32 -> >> 5, 0.000 sample delay) */
    {
        int32_t su = 0, sv = 0;
        for (k = 0; k < 8; k++) {
            su += u_s[k];
            sv += v_s[k];
        }
        u8[0] = su;
        v8[0] = sv;
        for (k = 1; k <= d->up_src_n + 3; k++) {
            su += u_s[k + 7] - u_s[k - 1];
            sv += v_s[k + 7] - v_s[k - 1];
            u8[k] = su;
            v8[k] = sv;
        }
        for (k = 0; k <= d->up_src_n; k++) {
            u_bb[k] = (int16_t)((u8[k] + u8[k + 1] + u8[k + 2] + u8[k + 3] + 16) >> 5);
            v_bb[k] = (int16_t)((v8[k] + v8[k + 1] + v8[k + 2] + v8[k + 3] + 16) >> 5);
        }
    }

    /* NV12 BT.601 scaling: Cb = 128 + 257 * (U / white_span) * ACC, Cr = 128 + 182 * (V / white_span) * ACC */
    scale_cb_q14 = (int32_t)((((int64_t)257 * acc_q8) << 14) / ((int64_t)256 * white_span));
    scale_cr_q14 = (int32_t)((((int64_t)182 * acc_q8) << 14) / ((int64_t)256 * white_span));
    if (!d->std_is_ntsc && d->pal_v_sign < 0)
        scale_cr_q14 = -scale_cr_q14;

    for (cx = 0; cx < CVBS_OUT_WIDTH / 2; cx++) {
        int32_t pos = sub + (2 * cx) * d->step_q16;
        int32_t idx = pos >> 16;
        int32_t f = (pos & 0xffff) >> 8;
        int32_t u_val = u_bb[idx] + (((u_bb[idx + 1] - u_bb[idx]) * f) >> 8);
        int32_t v_val = v_bb[idx] + (((v_bb[idx + 1] - v_bb[idx]) * f) >> 8);
        int32_t uf = (u_val * scale_cb_q14) >> 14;
        int32_t vf = (v_val * scale_cr_q14) >> 14;
        int32_t cb, cr;

        if (!d->std_is_ntsc) {
            int32_t uo = use_pal_comb ? ((uf + d->pal_prev_u[cx]) >> 1) : uf;
            int32_t vo = use_pal_comb ? ((vf + d->pal_prev_v[cx]) >> 1) : vf;
            d->pal_prev_u[cx] = (int16_t)uf;
            d->pal_prev_v[cx] = (int16_t)vf;
            uf = uo;
            vf = vo;
        }
        cb = 128 + uf;
        cr = 128 + vf;
        if (cb < 16) cb = 16; else if (cb > 240) cb = 240;
        if (cr < 16) cr = 16; else if (cr > 240) cr = 240;
        uv_out[2 * cx]     = (uint8_t)cb;
        uv_out[2 * cx + 1] = (uint8_t)cr;
    }
    if (!d->std_is_ntsc)
        d->pal_comb_valid = 1;
    d->color_lines++;
}

/* Line [start, start + 1 line) overlaps the most recent true stream gap (>= hsync_min). */
static int line_in_gap(const cvbs_decoder_t *d, uint32_t start_q8)
{
    return d->have_gap && (int32_t)((d->last_gap_t << 8) - start_q8) >= 0 &&
           (int32_t)(start_q8 + (uint32_t)d->line_nom_q8 - (d->gap_start_t << 8)) >= 0;
}

static void render_line(cvbs_decoder_t *d, uint32_t start_q8, int k, int is_hsync)
{
    int first, row;
    uint32_t base;
    int32_t frac0, sub, gain_q16, blank, span;
    uint8_t *out;
    int in_gap = line_in_gap(d, start_q8);

    if (is_hsync && !in_gap) {
        update_levels(d, start_q8 >> 8);
        if (d->levels_valid && d->coast_cnt == 0)
            update_color_burst(d, start_q8);
    }
    if (d->field == 0 || k < 0)
        return;

    first = d->first_k[d->field - 1];
    if (k < first || k >= first + d->active_lines)
        return;
    row = 2 * (k - first) + (d->field - 1);
    if (row < 0 || row >= d->height)
        return;
    if (d->skip_render || in_gap) {
        if (!d->skip_render) {
            int pair = row ^ 1;
            uint32_t now = start_q8 >> 8;
            if (pair < d->height && (int32_t)(now - d->row_t[row]) > d->stale_t &&
                (int32_t)(now - d->row_t[pair]) <= d->stale_t) {
                memcpy(&d->frame[row * CVBS_OUT_WIDTH], &d->frame[pair * CVBS_OUT_WIDTH], CVBS_OUT_WIDTH);
                d->row_t[row] = d->row_t[pair];
                if (d->low_latency && d->on_line)
                    d->on_line(row, &d->frame[row * CVBS_OUT_WIDTH], CVBS_OUT_WIDTH, d->user);
            }
        }
        d->pal_comb_valid = 0;
        d->rows_written++;
        d->lines_rendered++;
        return;
    }

    if (d->levels_valid) {
        blank = d->blank;
        span = d->blank - d->tip;
        gain_q16 = (255 * 65536 * d->white_den) / (d->white_num * span);
    } else if (d->low_latency) {
        blank = (d->mn + d->mx) >> 1;
        span = d->mx - d->mn;
        if (span < 256)
            span = 256;
        gain_q16 = (255 * 65536) / span;
    } else {
        return;
    }

    frac0 = (int32_t)((start_q8 & 0xffU) << 8) + (d->act_start_q8 << 8);
    base = (start_q8 >> 8) + (uint32_t)(frac0 >> 16);
    sub = frac0 & 0xffff;
    out = &d->frame[row * CVBS_OUT_WIDTH];

    {
        int16_t raw_pad[CVBS_UP_SRC_MAX + 32] __attribute__((aligned(16)));
        int16_t y_src[CVBS_UP_SRC_MAX + 16] __attribute__((aligned(16)));
        int16_t c_pad[CVBS_UP_SRC_MAX + 16] __attribute__((aligned(16)));
        const int16_t *luma_in;
        const int pad = 10;
        int total = d->up_src_n + 24;
        uint32_t b_pad = (base - (uint32_t)pad) & RING_MASK;
        int i;

        if (b_pad + (uint32_t)total <= RING_SIZE) {
            memcpy(raw_pad, &d->ring[b_pad], (size_t)total * sizeof(int16_t));
        } else {
            for (i = 0; i < total; i++)
                raw_pad[i] = d->ring[(b_pad + (uint32_t)i) & RING_MASK];
        }

        if (d->color_locked && d->levels_valid && d->coast_cnt <= 2) {
            /*
             * Exact 3-tap trigonometric zero-at-f_sc Y/C separator:
             *   y_notch[i] = a * raw[i] + b * (raw[i - m] + raw[i + m]),  a + 2*b*cos(m*w_sc) == 0
             *   c[i]       = raw[i] - y_notch[i]                          (exact 1.0 * C(t) at f_sc)
             */
            const int16_t *raw = raw_pad + pad;
            const int m = d->notch_stride;
            const int32_t na = d->notch_a_q15, nb = d->notch_b_q15;
            int n_luma = d->up_src_n + 2;
            int16_t y_tmp[CVBS_UP_SRC_MAX + 16];

            for (i = -5; i <= d->up_src_n + 5; i++) {
                int32_t r0 = raw[i];
                int32_t yn = (na * r0 + nb * ((int32_t)raw[i - m] + (int32_t)raw[i + m]) + 16384) >> 15;
                c_pad[i + 5] = (int16_t)(r0 - yn);
                if (i >= -1 && i <= n_luma)
                    y_tmp[i + 1] = (int16_t)yn;
            }
            for (i = 0; i < n_luma; i++) {
                int32_t yc = y_tmp[i + 1];
                int32_t det = yc - ((y_tmp[i] + y_tmp[i + 2]) >> 1);
                y_src[i] = (int16_t)(yc + ((det * 3) >> 4));
            }
            luma_in = y_src;
            demod_line_chroma_nv12(d, c_pad, start_q8 >> 8, base, sub, row, span);
        } else {
            luma_in = raw_pad + pad;
            d->pal_comb_valid = 0;
            memset(&d->frame_uv[(size_t)(row >> 1) * CVBS_OUT_WIDTH], 128, CVBS_OUT_WIDTH);
        }

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        if (d->up_ok)
            render_line_fast_buf(d, luma_in, sub, out, blank, gain_q16);
        else
            resample_scalar_buf(d, luma_in, sub, out, blank, gain_q16);
#else
        resample_scalar_buf(d, luma_in, sub, out, blank, gain_q16);
#endif
    }

    d->row_t[row] = start_q8 >> 8;
    if (d->low_latency && d->on_line)
        d->on_line(row, out, CVBS_OUT_WIDTH, d->user);
    {
        int pair = row ^ 1;
        if (pair < d->height &&
            ((d->low_latency && (d->progressive || d->fields == 0)) ||
             (int32_t)(d->row_t[row] - d->row_t[pair]) > d->stale_t)) {
            uint8_t *dst = &d->frame[pair * CVBS_OUT_WIDTH];
            memcpy(dst, out, CVBS_OUT_WIDTH);
            d->row_t[pair] = d->row_t[row] - (uint32_t)(d->field_q8 >> 8);
            if (d->low_latency && d->on_line)
                d->on_line(pair, dst, CVBS_OUT_WIDTH, d->user);
        }
    }
    d->rows_written++;
    d->lines_rendered++;
}

static void unlock(cvbs_decoder_t *d);

static void level_watchdog(cvbs_decoder_t *d)
{
    if (d->levels_valid && ++d->unlocked_lines > RELEARN_LINES) {
        d->levels_valid = 0;
        d->alt_cnt = 0;
        d->unlocked_lines = 0;
        d->mn = 32767;
        d->mx = -32768;
        d->relearns++;
        if (d->locked)
            unlock(d);
    }
}

static void unlock(cvbs_decoder_t *d)
{
    d->locked = 0;
    d->cand_cnt = 0;
    d->color_locked = 0;
    d->pll_init = 0;
    d->pal_comb_valid = 0;
    if (!d->low_latency) {
        d->field = 0;
        d->cur_k = -1;
        d->levels_valid = 0;
    } else {
        d->freerun_next_q8 = d->line_q8 + (uint32_t)d->line_nom_q8;
    }
    d->pending_k0 = 0;
    d->have_broad = 0;
    d->lock_losses++;
}

static void line_start(cvbs_decoder_t *d, uint32_t s_q8, int measured)
{
    render_line(d, d->line_q8, d->cur_k, d->cur_is_hsync);
    if (d->low_latency)
        level_watchdog(d);

    if (measured) {
        int32_t period = (int32_t)(s_q8 - d->line_q8);
        if (iabs32(period - d->line_nom_q8) < d->win_q8)
            d->line_len_q8 += (period - d->line_len_q8) >> 4;
        d->coast_cnt = 0;
    } else {
        if (!d->in_gap) {
            d->coast_cnt++;
            d->coasted_lines++;
        }
    }

    d->line_q8 = s_q8;
    d->pred_q8 = s_q8 + (uint32_t)d->line_len_q8;
    d->cur_is_hsync = 0;

    if (d->pending_k0 && (int32_t)(s_q8 - d->vsync_q8) > d->line_nom_q8 / 4) {
        d->cur_k = 0;
        d->pending_k0 = 0;
    } else if (d->cur_k >= 0) {
        d->cur_k++;
        if (d->low_latency && d->field != 0 && d->cur_k > d->len_k[d->field - 1]) {
            if (d->on_frame && d->rows_written > 0)
                d->on_frame(d->frame, CVBS_OUT_WIDTH, d->height, d->user);
            d->frames++;
            d->fields++;
            d->rows_written = 0;
            d->cur_k = 0;
            if (!d->progressive)
                d->field = 3 - d->field;
            d->prev_field = d->field;
        }
    }

    if (d->coast_cnt > MAX_COAST)
        unlock(d);
}

static void on_vsync(cvbs_decoder_t *d, uint32_t fall_q8)
{
    int32_t L = d->line_len_q8;
    int32_t ph = (int32_t)(fall_q8 - d->line_q8);
    int field;

    if (d->raw_vs_q8 != 0)
        d->raw_vs_period = (uint32_t)(fall_q8 - d->raw_vs_q8) >> 8;
    d->raw_vs_q8 = fall_q8;

    while (ph >= L - L / 4)
        ph -= L;
    while (ph < -L / 4)
        ph += L;
    field = (iabs32(ph) < L / 4) ? 1 : 2;

    if (d->low_latency) {
        int valid_len = (d->cur_k >= d->field_k_lo - 4 && d->cur_k <= d->field_k_hi + 4);
        if (d->field != 0 && d->cur_k >= 0 && !valid_len && d->cur_k > 6) {
            int32_t dt = (int32_t)(fall_q8 - d->vs_cand_q8) - d->field_q8;
            int cand_match = d->vs_cand_ok &&
                             (iabs32(dt) <= 3 * d->line_nom_q8 ||
                              iabs32(dt - d->field_q8) <= 4 * d->line_nom_q8);
            if (!cand_match) {
                d->vs_cand_q8 = fall_q8;
                d->vs_cand_ok = 1;
                d->false_vsyncs++;
                return;
            }
        }
        d->vs_cand_ok = 0;
        if (d->field != 0 && valid_len && d->cur_k >= d->field_k_lo + 1 && d->cur_k <= d->field_k_hi - 1)
            d->len_k[d->field - 1] = d->cur_k;
        if (d->prev_field != 0)
            d->progressive = (d->prev_field == field) ? 1 : 0;
        if (d->field != 0 && d->rows_written > 0) {
            if (d->on_frame)
                d->on_frame(d->frame, CVBS_OUT_WIDTH, d->height, d->user);
            d->frames++;
            d->fields++;
        } else if (!valid_len && d->field != 0) {
            d->bad_fields++;
        }
        d->rows_written = 0;
        d->prev_field = field;
        d->field = field;
        d->vsync_q8 = fall_q8;
        d->pending_k0 = 1;
        d->cur_k = -1;
        return;
    }

    if (d->field != 0 && d->field != field && d->cur_k >= d->field_k_lo &&
        d->cur_k <= d->field_k_hi) {
        d->good_fields |= 1 << (d->field - 1);
    } else {
        d->good_fields = 0;
        d->bad_fields++;
    }

    if (field == 1) {
        if (d->good_fields == 3 && d->rows_written > 0) {
            if (d->on_frame)
                d->on_frame(d->frame, CVBS_OUT_WIDTH, d->height, d->user);
            d->frames++;
        }
        d->rows_written = 0;
        d->good_fields = 0;
    }
    d->field = field;
    d->vsync_q8 = fall_q8;
    d->pending_k0 = 1;
    d->cur_k = -1;
}

static void on_fall(cvbs_decoder_t *d, uint32_t fall_q8)
{
    if (d->locked && iabs32((int32_t)(fall_q8 - d->pred_q8)) <= d->win_q8)
        line_start(d, fall_q8, 1);
}

static void on_rise(cvbs_decoder_t *d, uint32_t fall_q8, int32_t width)
{
    if (width >= d->hsync_min && width <= d->hsync_max) {
        if (d->locked) {
            if (fall_q8 == d->line_q8) {
                d->cur_is_hsync = 1;
                d->cand_cnt = 0;
                return;
            }
            /*
             * Out-of-window sync candidate: ONLY consider phase relock when real HSYNCs at pred_q8
             * have actually been absent for >= RELOCK_MIN_COAST lines, and require RELOCK_EDGES
             * consecutive 1H-spaced sync pulses. Prevents dark scene features or OSD boxes from
             * ever hijacking horizontal lock mid-field.
             */
            if (d->coast_cnt >= RELOCK_MIN_COAST &&
                iabs32((int32_t)(fall_q8 - d->pred_q8)) > d->win_q8) {
                if (d->cand_cnt > 0 &&
                    iabs32((int32_t)(fall_q8 - d->cand_q8) - d->line_nom_q8) <= d->win_q8)
                    d->cand_cnt++;
                else
                    d->cand_cnt = 1;
                d->cand_q8 = fall_q8;
                if (d->cand_cnt >= RELOCK_EDGES) {
                    line_start(d, fall_q8, 0);
                    d->coast_cnt = 0;
                    d->cur_is_hsync = 1;
                    d->cand_cnt = 0;
                    if (d->pll_init != 0)
                        d->pll_rephase = 1;
                    d->relocks++;
                }
            } else {
                d->cand_cnt = 0;
            }
            return;
        }
        /* Acquisition: look for LOCK_EDGES hsyncs spaced one line apart. */
        if (d->cand_cnt > 0 &&
            iabs32((int32_t)(fall_q8 - d->cand_q8) - d->line_nom_q8) <= d->win_q8)
            d->cand_cnt++;
        else
            d->cand_cnt = 1;
        d->cand_q8 = fall_q8;
        if (d->cand_cnt >= LOCK_EDGES) {
            d->locked = 1;
            d->unlock_samps = 0;
            d->coast_cnt = 0;
            d->line_q8 = fall_q8;
            d->line_len_q8 = d->line_nom_q8;
            d->pred_q8 = fall_q8 + (uint32_t)d->line_len_q8;
            d->cur_is_hsync = 1;
            d->cur_k = -1;
            d->field = 0;
        }
    } else if (width >= d->broad_min && d->locked) {
        if (!d->have_broad || (int32_t)(fall_q8 - d->last_broad_q8) > 4 * d->line_nom_q8)
            on_vsync(d, fall_q8);
        d->have_broad = 1;
        d->last_broad_q8 = fall_q8;
    }
}

void cvbs_decoder_process(cvbs_decoder_t *d, const int16_t *v, int n)
{
    int k = 0;
    const int sh = d->sync_lpf_shift;

    while (k < n) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        /*
         * Exact NEON 8-sample active-video fast path:
         * When locked with valid levels, outside sync (!d->low, !d->in_gap), s_lpf >= thr, and at
         * least 8 samples before the flywheel deadline and ring wrap, if min(v[k..k+7]) >= thr
         * (which also proves no sample is CVBS_GAP_SAMPLE == -32768 < thr), convex s_lpf updates
         * mathematically cannot cross below thr on any of the 8 samples.
         */
        if (k + 8 <= n && d->locked && d->levels_valid && !d->low && !d->in_gap &&
            d->sync_lpf >= d->thr && ((d->t & RING_MASK) <= (uint32_t)(RING_SIZE - 8)) &&
            (int32_t)(((d->t + 8U) << 8) - (d->pred_q8 + (uint32_t)d->win_q8)) <= 0) {
            int16x8_t v8 = vld1q_s16(v + k);
            int16x4_t m4 = vmin_s16(vget_low_s16(v8), vget_high_s16(v8));
            m4 = vpmin_s16(m4, m4);
            m4 = vpmin_s16(m4, m4);
            if ((int32_t)vget_lane_s16(m4, 0) >= d->thr) {
                int32_t s = d->sync_lpf;
                vst1q_s16(&d->ring[d->t & RING_MASK], v8);
                s += ((int32_t)v[k + 0] - s) >> sh;
                s += ((int32_t)v[k + 1] - s) >> sh;
                s += ((int32_t)v[k + 2] - s) >> sh;
                s += ((int32_t)v[k + 3] - s) >> sh;
                s += ((int32_t)v[k + 4] - s) >> sh;
                s += ((int32_t)v[k + 5] - s) >> sh;
                s += ((int32_t)v[k + 6] - s) >> sh;
                d->prev_s = s;
                s += ((int32_t)v[k + 7] - s) >> sh;
                d->sync_lpf = s;
                d->prev_raw = v[k + 7];
                d->prev_v = v[k + 7];
                d->t += 8U;
                k += 8;
                continue;
            }
        }
#endif
        {
            int32_t x = v[k];
            uint32_t t = d->t;
            int32_t thr, hyst, s;

            d->prev_raw = (int16_t)x;
            if (x == CVBS_GAP_SAMPLE) {
                if (!d->in_gap) {
                    d->cur_gap_start_t = t;
                    d->cur_gap_len = 0;
                    d->in_gap = 1;
                }
                d->cur_gap_len++;
                /* Only true radio pauses / dead-carrier runs (>= hsync_min) blank the scanline;
                 * 1..3 sample micro-glitches simply hold prev_v without discarding the line. */
                if (d->cur_gap_len >= (uint32_t)d->hsync_min) {
                    d->have_gap = 1;
                    d->gap_start_t = d->cur_gap_start_t;
                    d->last_gap_t = t;
                    d->low = 0;
                    if (d->pll_init != 0)
                        d->pll_rephase = 1;
                } else if (d->have_gap && d->gap_start_t == d->cur_gap_start_t) {
                    d->last_gap_t = t;
                }
                x = d->prev_v;
                d->ring[t & RING_MASK] = (int16_t)x;
            } else {
                d->ring[t & RING_MASK] = (int16_t)x;
                d->in_gap = 0;
                d->cur_gap_len = 0;

                if (!d->sync_lpf_init) {
                    d->sync_lpf = x;
                    d->prev_s = x;
                    d->sync_lpf_init = 1;
                }
                d->prev_s = d->sync_lpf;
                s = d->sync_lpf + ((x - d->sync_lpf) >> sh);
                d->sync_lpf = s;

                /* Unlock trap recovery: if unlocked for >25 ms, re-seed coarse mn/mx on clean s_lpf */
                if (!d->locked && d->reacquire_win > 0U && ++d->unlock_samps > d->reacquire_win) {
                    d->unlock_samps = 0;
                    d->levels_valid = 0;
                    d->mn = s - 128;
                    d->mx = s + 128;
                }

                if (!(d->low_latency && d->levels_valid)) {
                    if (s < d->mn)
                        d->mn += (s - d->mn) >> 4;
                    else
                        d->mn += (s - d->mn) >> 11;
                    if (s > d->mx)
                        d->mx += (s - d->mx) >> 4;
                    else
                        d->mx += (s - d->mx) >> 11;
                }

                if (d->levels_valid) {
                    thr = d->thr;
                    hyst = d->hyst;
                } else {
                    thr = d->mn + (((d->mx - d->mn) * 44) >> 8);
                    hyst = (d->mx - d->mn) >> 5;
                }

                if (!d->low) {
                    if (s < thr) {
                        int32_t pv = d->prev_s;
                        int32_t frac = (pv > s) ? ((pv - thr) << 8) / (pv - s) : 0;
                        uint32_t raw_fall;
                        if (frac < 0)
                            frac = 0;
                        if (frac > 255)
                            frac = 255;
                        raw_fall = ((t - 1U) << 8) + (uint32_t)frac;
                        d->fall_q8 = raw_fall - (uint32_t)d->sync_delay_q8;
                        d->low = 1;
                        on_fall(d, d->fall_q8);
                    }
                } else if (s > thr + hyst) {
                    uint32_t rise_q8 = (t << 8) - (uint32_t)d->sync_delay_q8;
                    int32_t width = (int32_t)(rise_q8 - d->fall_q8) >> 8;
                    d->low = 0;
                    on_rise(d, d->fall_q8, width);
                }
            }

            if (d->locked && (int32_t)((t << 8) - (d->pred_q8 + (uint32_t)d->win_q8)) > 0) {
                line_start(d, d->pred_q8, 0);
            } else if (!d->locked && d->low_latency &&
                       (int32_t)((t << 8) - d->freerun_next_q8) >= 0) {
                level_watchdog(d);
                if (d->field == 0)
                    d->field = 1;
                if (d->cur_k < 0)
                    d->cur_k = 0;
                render_line(d, d->freerun_next_q8 - (uint32_t)d->line_nom_q8, d->cur_k, 0);
                d->cur_k++;
                if (d->cur_k > d->field_k_hi) {
                    if (d->on_frame && d->rows_written > 0)
                        d->on_frame(d->frame, CVBS_OUT_WIDTH, d->height, d->user);
                    d->frames++;
                    d->fields++;
                    d->rows_written = 0;
                    d->cur_k = 0;
                }
                d->freerun_next_q8 = (t << 8) + (uint32_t)d->line_nom_q8;
            }

            d->prev_v = (int16_t)x;
            d->t = t + 1U;
            k++;
        }
    }
}
