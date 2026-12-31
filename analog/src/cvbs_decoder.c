/* SPDX-License-Identifier: GPL-2.0-only */
#include "cvbs_decoder.h"

#include <stddef.h>

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <string.h>
#define cvbs_memset memset
#define cvbs_memcpy memcpy
#else
static inline void *cvbs_memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;
    for (i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}

static inline void *cvbs_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}
#endif

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define RING_SIZE (1 << CVBS_RING_BITS)
#define RING_MASK (RING_SIZE - 1)
#define LOCK_EDGES 5        /* consecutive well-spaced hsyncs needed to lock */
#define MAX_COAST 50        /* lines without an edge before declaring lock lost */
#define LIVE_MAX_COAST 120  /* ~7.6 ms of predicted lines before free-running */
#define RELOCK_MIN_COAST 8  /* only allow out-of-window phase relock after >= 8 missed HSYNCs */
#define RELOCK_EDGES 6      /* consecutive 1H-spaced edges required for phase relock */
#define RELEARN_LINES 1200  /* ~77 ms without an accepted level measurement -> re-learn */
#define LEVEL_ALT_LINES 100 /* consistent out-of-range level measurements before adopting them */

/* Quarter-wave Q14 sine LUT: sin(pi/2 * i / 256) * 16384 for i = 0..256 (zero libm needed) */
static const int16_t k_qsin_q14[] = {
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
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    /* Mirror the first quadrant through 5/4 cycles for direct sin/cos
     * lookup. test_uv_neon verifies every entry against the scalar LUT. */
    16384, 16383, 16381, 16379, 16376, 16373, 16369, 16364, 16359, 16353, 16347, 16340,
    16332, 16324, 16315, 16305, 16295, 16284, 16273, 16261, 16248, 16235, 16221, 16207,
    16192, 16176, 16160, 16143, 16125, 16107, 16088, 16069, 16049, 16029, 16008, 15986,
    15964, 15941, 15917, 15893, 15868, 15843, 15817, 15791, 15763, 15736, 15707, 15679,
    15649, 15619, 15588, 15557, 15525, 15493, 15460, 15426, 15392, 15357, 15322, 15286,
    15250, 15213, 15175, 15137, 15098, 15059, 15019, 14978, 14937, 14896, 14854, 14811,
    14768, 14724, 14680, 14635, 14589, 14543, 14497, 14449, 14402, 14354, 14305, 14256,
    14206, 14155, 14104, 14053, 14001, 13949, 13896, 13842, 13788, 13733, 13678, 13623,
    13567, 13510, 13453, 13395, 13337, 13279, 13219, 13160, 13100, 13039, 12978, 12916,
    12854, 12792, 12729, 12665, 12601, 12537, 12472, 12406, 12340, 12274, 12207, 12140,
    12072, 12004, 11935, 11866, 11797, 11727, 11656, 11585, 11514, 11442, 11370, 11297,
    11224, 11151, 11077, 11003, 10928, 10853, 10778, 10702, 10625, 10549, 10471, 10394,
    10316, 10238, 10159, 10080, 10001, 9921, 9841, 9760, 9679, 9598, 9516, 9434,
    9352, 9269, 9186, 9102, 9019, 8935, 8850, 8765, 8680, 8595, 8509, 8423,
    8337, 8250, 8163, 8076, 7988, 7900, 7812, 7723, 7635, 7545, 7456, 7366,
    7276, 7186, 7096, 7005, 6914, 6823, 6731, 6639, 6547, 6455, 6363, 6270,
    6177, 6084, 5990, 5897, 5803, 5708, 5614, 5520, 5425, 5330, 5235, 5139,
    5044, 4948, 4852, 4756, 4660, 4563, 4467, 4370, 4273, 4176, 4078, 3981,
    3883, 3786, 3688, 3590, 3492, 3393, 3295, 3196, 3098, 2999, 2900, 2801,
    2702, 2603, 2503, 2404, 2305, 2205, 2105, 2006, 1906, 1806, 1706, 1606,
    1506, 1406, 1306, 1205, 1105, 1005, 904, 804, 704, 603, 503, 402,
    302, 201, 101, 0, -101, -201, -302, -402, -503, -603, -704, -804,
    -904, -1005, -1105, -1205, -1306, -1406, -1506, -1606, -1706, -1806, -1906, -2006,
    -2105, -2205, -2305, -2404, -2503, -2603, -2702, -2801, -2900, -2999, -3098, -3196,
    -3295, -3393, -3492, -3590, -3688, -3786, -3883, -3981, -4078, -4176, -4273, -4370,
    -4467, -4563, -4660, -4756, -4852, -4948, -5044, -5139, -5235, -5330, -5425, -5520,
    -5614, -5708, -5803, -5897, -5990, -6084, -6177, -6270, -6363, -6455, -6547, -6639,
    -6731, -6823, -6914, -7005, -7096, -7186, -7276, -7366, -7456, -7545, -7635, -7723,
    -7812, -7900, -7988, -8076, -8163, -8250, -8337, -8423, -8509, -8595, -8680, -8765,
    -8850, -8935, -9019, -9102, -9186, -9269, -9352, -9434, -9516, -9598, -9679, -9760,
    -9841, -9921, -10001, -10080, -10159, -10238, -10316, -10394, -10471, -10549, -10625, -10702,
    -10778, -10853, -10928, -11003, -11077, -11151, -11224, -11297, -11370, -11442, -11514, -11585,
    -11656, -11727, -11797, -11866, -11935, -12004, -12072, -12140, -12207, -12274, -12340, -12406,
    -12472, -12537, -12601, -12665, -12729, -12792, -12854, -12916, -12978, -13039, -13100, -13160,
    -13219, -13279, -13337, -13395, -13453, -13510, -13567, -13623, -13678, -13733, -13788, -13842,
    -13896, -13949, -14001, -14053, -14104, -14155, -14206, -14256, -14305, -14354, -14402, -14449,
    -14497, -14543, -14589, -14635, -14680, -14724, -14768, -14811, -14854, -14896, -14937, -14978,
    -15019, -15059, -15098, -15137, -15175, -15213, -15250, -15286, -15322, -15357, -15392, -15426,
    -15460, -15493, -15525, -15557, -15588, -15619, -15649, -15679, -15707, -15736, -15763, -15791,
    -15817, -15843, -15868, -15893, -15917, -15941, -15964, -15986, -16008, -16029, -16049, -16069,
    -16088, -16107, -16125, -16143, -16160, -16176, -16192, -16207, -16221, -16235, -16248, -16261,
    -16273, -16284, -16295, -16305, -16315, -16324, -16332, -16340, -16347, -16353, -16359, -16364,
    -16369, -16373, -16376, -16379, -16381, -16383, -16384, -16384, -16384, -16383, -16381, -16379,
    -16376, -16373, -16369, -16364, -16359, -16353, -16347, -16340, -16332, -16324, -16315, -16305,
    -16295, -16284, -16273, -16261, -16248, -16235, -16221, -16207, -16192, -16176, -16160, -16143,
    -16125, -16107, -16088, -16069, -16049, -16029, -16008, -15986, -15964, -15941, -15917, -15893,
    -15868, -15843, -15817, -15791, -15763, -15736, -15707, -15679, -15649, -15619, -15588, -15557,
    -15525, -15493, -15460, -15426, -15392, -15357, -15322, -15286, -15250, -15213, -15175, -15137,
    -15098, -15059, -15019, -14978, -14937, -14896, -14854, -14811, -14768, -14724, -14680, -14635,
    -14589, -14543, -14497, -14449, -14402, -14354, -14305, -14256, -14206, -14155, -14104, -14053,
    -14001, -13949, -13896, -13842, -13788, -13733, -13678, -13623, -13567, -13510, -13453, -13395,
    -13337, -13279, -13219, -13160, -13100, -13039, -12978, -12916, -12854, -12792, -12729, -12665,
    -12601, -12537, -12472, -12406, -12340, -12274, -12207, -12140, -12072, -12004, -11935, -11866,
    -11797, -11727, -11656, -11585, -11514, -11442, -11370, -11297, -11224, -11151, -11077, -11003,
    -10928, -10853, -10778, -10702, -10625, -10549, -10471, -10394, -10316, -10238, -10159, -10080,
    -10001, -9921, -9841, -9760, -9679, -9598, -9516, -9434, -9352, -9269, -9186, -9102,
    -9019, -8935, -8850, -8765, -8680, -8595, -8509, -8423, -8337, -8250, -8163, -8076,
    -7988, -7900, -7812, -7723, -7635, -7545, -7456, -7366, -7276, -7186, -7096, -7005,
    -6914, -6823, -6731, -6639, -6547, -6455, -6363, -6270, -6177, -6084, -5990, -5897,
    -5803, -5708, -5614, -5520, -5425, -5330, -5235, -5139, -5044, -4948, -4852, -4756,
    -4660, -4563, -4467, -4370, -4273, -4176, -4078, -3981, -3883, -3786, -3688, -3590,
    -3492, -3393, -3295, -3196, -3098, -2999, -2900, -2801, -2702, -2603, -2503, -2404,
    -2305, -2205, -2105, -2006, -1906, -1806, -1706, -1606, -1506, -1406, -1306, -1205,
    -1105, -1005, -904, -804, -704, -603, -503, -402, -302, -201, -101, 0,
    101, 201, 302, 402, 503, 603, 704, 804, 904, 1005, 1105, 1205,
    1306, 1406, 1506, 1606, 1706, 1806, 1906, 2006, 2105, 2205, 2305, 2404,
    2503, 2603, 2702, 2801, 2900, 2999, 3098, 3196, 3295, 3393, 3492, 3590,
    3688, 3786, 3883, 3981, 4078, 4176, 4273, 4370, 4467, 4563, 4660, 4756,
    4852, 4948, 5044, 5139, 5235, 5330, 5425, 5520, 5614, 5708, 5803, 5897,
    5990, 6084, 6177, 6270, 6363, 6455, 6547, 6639, 6731, 6823, 6914, 7005,
    7096, 7186, 7276, 7366, 7456, 7545, 7635, 7723, 7812, 7900, 7988, 8076,
    8163, 8250, 8337, 8423, 8509, 8595, 8680, 8765, 8850, 8935, 9019, 9102,
    9186, 9269, 9352, 9434, 9516, 9598, 9679, 9760, 9841, 9921, 10001, 10080,
    10159, 10238, 10316, 10394, 10471, 10549, 10625, 10702, 10778, 10853, 10928, 11003,
    11077, 11151, 11224, 11297, 11370, 11442, 11514, 11585, 11656, 11727, 11797, 11866,
    11935, 12004, 12072, 12140, 12207, 12274, 12340, 12406, 12472, 12537, 12601, 12665,
    12729, 12792, 12854, 12916, 12978, 13039, 13100, 13160, 13219, 13279, 13337, 13395,
    13453, 13510, 13567, 13623, 13678, 13733, 13788, 13842, 13896, 13949, 14001, 14053,
    14104, 14155, 14206, 14256, 14305, 14354, 14402, 14449, 14497, 14543, 14589, 14635,
    14680, 14724, 14768, 14811, 14854, 14896, 14937, 14978, 15019, 15059, 15098, 15137,
    15175, 15213, 15250, 15286, 15322, 15357, 15392, 15426, 15460, 15493, 15525, 15557,
    15588, 15619, 15649, 15679, 15707, 15736, 15763, 15791, 15817, 15843, 15868, 15893,
    15917, 15941, 15964, 15986, 16008, 16029, 16049, 16069, 16088, 16107, 16125, 16143,
    16160, 16176, 16192, 16207, 16221, 16235, 16248, 16261, 16273, 16284, 16295, 16305,
    16315, 16324, 16332, 16340, 16347, 16353, 16359, 16364, 16369, 16373, 16376, 16379,
    16381, 16383, 16384,
#endif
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
    if (x >> 32 == 0) { /* a burst, unless it is a strong one: three times per line */
        uint32_t left = (uint32_t)x, root = 0, bit;
        for (bit = 1U << 30; bit != 0U; bit >>= 2) {
            uint32_t next = root + bit;
            root >>= 1;
            if (left >= next) {
                left -= next;
                root += bit;
            }
        }
        return root;
    }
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

/* Compute round(num * 2^32 / den) for 0 < num < den using 32-bit restoring division (no libgcc). */
static uint32_t ratio_q32(uint32_t num, uint32_t den)
{
    uint32_t rem = num;
    uint32_t q = 0;
    int bit;
    for (bit = 31; bit >= 0; bit--) {
        int carry = (rem >> 31) != 0;
        rem <<= 1;
        if (carry || rem >= den) {
            rem -= den;
            q |= (1U << bit);
        }
    }
    return q + ((rem >= (den - rem)) ? 1U : 0U);
}

/* Freestanding integer atan2 returning Q32 phase (-2^31..+2^31 == -pi..+pi, < 0.015 deg error) */
static int32_t atan2_q32(int32_t y, int32_t x)
{
    uint32_t ax = (uint32_t)(x < 0 ? -(int64_t)x : (int64_t)x);
    uint32_t ay = (uint32_t)(y < 0 ? -(int64_t)y : (int64_t)y);
    uint32_t mx = ax > ay ? ax : ay;
    uint32_t mn = ax < ay ? ax : ay;
    int32_t r_q15, r2, p, t_q14, ang_q14;

    if (mx == 0U)
        return 0;
    if (mn == mx) {
        r_q15 = 32768;
    } else {
        while (mx > 65535U) {
            mx >>= 1;
            mn >>= 1;
        }
        r_q15 = (int32_t)((mn << 15) / mx);
    }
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

/* ns -> samples (integer); fs_khz <= 32000, ns <= 64000 => product <= 2.048e9 < 2^31. */
static int32_t ns_to_samples(int32_t fs_khz, int32_t ns)
{
    uint32_t p = (uint32_t)fs_khz * (uint32_t)ns;
    return (int32_t)((p + 500000U) / 1000000U);
}

static int32_t ns_to_q8(int32_t fs_khz, int32_t ns)
{
    uint32_t p = (uint32_t)fs_khz * (uint32_t)ns;
    uint32_t q = p / 1000000U;
    uint32_t r = p - q * 1000000U;
    return (int32_t)((q << 8) + ((r << 8) + 500000U) / 1000000U);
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

    if ((unsigned)std > 1U || fs_khz < 3000 || fs_khz > 32000)
        return -1;
    s = &std_tab[std];

    cvbs_memset(d, 0, sizeof(*d));
    cvbs_memset(d->frame_uv, 128, sizeof(d->frame_uv));

    d->std_is_ntsc = (std == CVBS_NTSC) ? 1 : 0;
    d->line_nom_q8 = ns_to_q8(fs_khz, s->line_ns);
    if ((d->line_nom_q8 >> 8) * 2 >= RING_SIZE)
        return -1;
    d->win_q8 = d->line_nom_q8 / 12; /* ~ +/-5.3 us */
    d->act_start_q8 = ns_to_q8(fs_khz, s->act_start_ns);
    act_len_q8 = ns_to_q8(fs_khz, s->act_len_ns);
    d->step_q16 = (int32_t)(((uint32_t)act_len_q8 << 8) / CVBS_OUT_WIDTH);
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
    d->field_q8 = (int32_t)(((int64_t)d->line_nom_q8 * s->lines_per_frame) >> 1);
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
        d->fsc_dphi_q32 = ratio_q32(s->fsc_hz, (uint32_t)fs_hz);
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
        /*
         * Demodulation also makes a tone at 2*f_sc. Just above the lowest usable rate it folds
         * to a low frequency that the 8x4 boxcar passes (NTSC at 7.68 Msps: 0.52 MHz, half its
         * amplitude), and draws diagonal stripes. Below fs/10, take it out with a 3-tap notch
         * whose taps are half a period apart, and measure the burst over whole periods.
         */
        {
            int32_t image = iabs32((int32_t)(2U * d->fsc_dphi_q32));
            if (image > 0 && image < 429496729) {
                int32_t period_q8 = (int32_t)(0xffffffffU / ((uint32_t)image >> 8));
                int32_t len = d->burst_to - d->burst_from;
                int32_t whole = (len << 8) / period_q8 * period_q8;
                d->image_stride = (period_q8 + 256) >> 9;
                c_q14 = lut_cos_q14((uint32_t)(d->image_stride * (int64_t)image));
                d->image_b_q15 = (16384 * 16384 + ((16384 - c_q14) >> 1)) / (16384 - c_q14);
                d->image_a_q15 = 32768 - 2 * d->image_b_q15;
                if (whole > 0) {
                    d->burst_from += (len - ((whole + 128) >> 8)) / 2;
                    d->burst_to = d->burst_from + ((whole + 128) >> 8);
                }
            }
        }
    }
    d->pal_v_sign = 1;

    d->mn = 32767;
    d->mx = -32768;
    for (i = 0; i < CVBS_OUT_WIDTH; i++)
        d->up_xstep[i] = i * d->step_q16;
    d->up_src_n = ((0xffff + (CVBS_OUT_WIDTH - 1) * d->step_q16) >> 16) + 2;
    /* 16-byte vtbl2 window holds 8 int16 samples (indices 0..7 -> rel <= 6 for rel+1 <= 7). */
    d->up_ok = (((0xffff + 7 * d->step_q16) >> 16) <= 6) && (d->up_src_n + 8 <= CVBS_UP_SRC_MAX);
    /* A 16-byte window must hold the neighbours of 16 luma pixels, and so of 8 chroma pixels. */
    d->fast_ok = d->up_ok && ((0xffff + 15 * d->step_q16) >> 16) <= 14;
    d->freerun_next_q8 = (uint32_t)d->line_nom_q8;
    return 0;
}

const int16_t *cvbs_sine_q14(void) { return k_qsin_q14; }

void cvbs_decoder_set_jobs(cvbs_decoder_t *d, cvbs_job_cb on_job)
{
    d->on_job = on_job;
    d->pal_comb_valid = 0;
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

    {
        const uint32_t turn = d->fsc_dphi_q32;
        uint32_t t_abs = base + (uint32_t)d->burst_from, ph = t_abs * turn;
        for (i = n; i > 0; i--, t_abs++, ph += turn) {
            int32_t v = (int32_t)d->ring[t_abs & RING_MASK] - mean;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            const int16_t *sine = &k_qsin_q14[ph >> 22]; /* the longer table: no folding */
            acc_s += (int64_t)v * sine[0];
            acc_c += (int64_t)v * sine[256];
#else
            acc_s += (int64_t)v * lut_sin_q14(ph);
            acc_c += (int64_t)v * lut_cos_q14(ph);
#endif
        }
    }

    /* B = (-I_s, -I_c) in raw units * 16 (extra 4 fractional bits for weak-burst precision) */
    {
        int32_t s_scaled = (int32_t)((-acc_s) / 512);
        int32_t c_scaled = (int32_t)((-acc_c) / 512);
        int32_t b_re = s_scaled / n;
        int32_t b_im = c_scaled / n;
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

static int16_t job_q15(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/*
 * Demodulate isolated chroma c_pad[0 .. up_src_n + 10] (at timestamps base - 5 .. base + up_src_n + 5)
 * at the native input sample rate so 2*f_sc never aliases during 360-column UV resampling, filter
 * with a zero-phase 8x4 boxcar cascade (group delay = 0.000 samples, >> 5), apply 1H PAL delay comb,
 * and write 360 NV12 (Cb, Cr) pairs into d->frame_uv.
 */
#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(CVBS_SCALAR_UV)
/* Four adjacent chroma outputs. Weighted sums keep the full signed
 * difference even when adjacent samples span the entire int16 range. */
static inline int16x4_t chroma4(const int16_t *src, uint8x8_t ia, int16x4_t f,
                               int32_t scale, int16_t *prev, int comb)
{
    uint8x16_t bytes = vreinterpretq_u8_s16(vld1q_s16(src));
    uint8x8x2_t win = {{ vget_low_u8(bytes), vget_high_u8(bytes) }};
    int16x4_t a = vreinterpret_s16_u8(vtbl2_u8(win, ia));
    int16x4_t b = vreinterpret_s16_u8(vtbl2_u8(win, vadd_u8(ia, vdup_n_u8(2))));
    int32x4_t sum = vmull_s16(a, vsub_s16(vdup_n_s16(256), f));
    sum = vmlal_s16(sum, b, f);
    int32x4_t val = vshrq_n_s32(vmulq_n_s32(vshrq_n_s32(sum, 8), scale), 14);
    int32x4_t out = comb ? vhaddq_s32(val, vmovl_s16(vld1_s16(prev))) : val;
    vst1_s16(prev, vmovn_s32(val));
    return vqmovn_s32(out);
}

static void render_uv_neon(cvbs_decoder_t *d, const int16_t *u, const int16_t *v,
                           int sub, int cb, int cr, uint8_t *out)
{
    int step = 2 * d->step_q16;
    int32x4_t pos = {sub, sub + step, sub + 2 * step, sub + 3 * step};
    for (int x = 0; x < CVBS_OUT_WIDTH / 2; x += 4) {
        int base = (sub + x * step) >> 16;
        int16x4_t rel = vsub_s16(vshrn_n_s32(pos, 16), vdup_n_s16((int16_t)base));
        /* Each 16-bit index becomes a pair of byte offsets (2i, 2i+1). */
        uint8x8_t ia = vreinterpret_u8_s16(vmla_n_s16(vdup_n_s16(256), rel, 514));
        int16x4_t f = vreinterpret_s16_u16(vshr_n_u16(vreinterpret_u16_s16(vmovn_s32(pos)), 8));
        int16x4_t a = chroma4(u + base, ia, f, cb, d->pal_prev_u + x, d->pal_comb_valid == 1);
        int16x4_t b = chroma4(v + base, ia, f, cr, d->pal_prev_v + x, d->pal_comb_valid == 1);
        int16x4x2_t pair = vzip_s16(a, b);
        int16x8_t uv = vcombine_s16(pair.val[0], pair.val[1]);
        uv = vmaxq_s16(vdupq_n_s16(-112), vminq_s16(vdupq_n_s16(112), uv));
        vst1_u8(out + 2*x, vmovn_u16(vreinterpretq_u16_s16(vaddq_s16(uv, vdupq_n_s16(128)))));
        pos = vaddq_s32(pos, vdupq_n_s32(4 * step));
    }
}
#endif

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/* Four consecutive sliding sums of four samples. */
static inline int32x4_t sum4(int32x4_t a, int32x4_t b)
{
    int32x4_t even = vaddq_s32(a, vextq_s32(a, b, 2));
    int32x4_t odd = vaddq_s32(vextq_s32(a, b, 1), vextq_s32(a, b, 3));
    return vaddq_s32(even, odd);
}

/* An 8-tap box is two 4-tap boxes offset by four. Apply the other
 * 4-tap box first and keep adjacent 4x4 sums in registers. Round only
 * after combining them, exactly as in the scalar 8x4 cascade.
 * count outputs consume count + 10 initialized input samples. */
static void filter_chroma_neon(const int32_t *src, int16_t *dst, int count)
{
    int i = 0;
    if (count >= 6) {
        int32x4_t a = vld1q_s32(src + 4);
        int32x4_t b = vld1q_s32(src + 8);
        int32x4_t first = sum4(vld1q_s32(src), a);
        int32x4_t last = sum4(a, b);
        int32x4_t prev = sum4(first, last);
        for (; i + 16 <= count + 10; i += 4) {
            int32x4_t next = vld1q_s32(src + i + 12);
            int32x4_t box = sum4(b, next);
            int32x4_t cur = sum4(last, box);
            vst1_s16(dst + i, vrshrn_n_s32(vaddq_s32(prev, cur), 5));
            prev = cur;
            last = box;
            b = next;
        }
    }
    /* The final 2 to 5 outputs use the equivalent triangular weights. */
    for (; i < count; ++i) {
        const int32_t *p = src + i;
        int32_t sum = p[0] + p[10] + 2*(p[1] + p[9]) + 3*(p[2] + p[8])
                    + 4*(p[3] + p[4] + p[5] + p[6] + p[7]);
        dst[i] = (int16_t)((sum + 16) >> 5);
    }
}

/* Mix and filter one tile at a time. The 8x4 cascade needs ten samples
 * beyond the output. Carry them across tile boundaries without re-mixing. */
static void mix_filter_neon(const int16_t *src, int16_t *u, int16_t *v,
                            int count, uint32_t phase, uint32_t step)
{
    enum { TILE = 128, EXTRA = 10 };
    int32_t us[TILE + EXTRA], vs[TILE + EXTRA];
    int kept = 0;
    for (int x = 0; x < count; x += TILE) {
        int n = count - x < TILE ? count - x : TILE;
        for (int i = kept; i < n + EXTRA; ++i) {
            unsigned idx = phase >> 22;
            int32_t c = src[x + i];
            us[i] = (c * k_qsin_q14[idx]) >> 13;
            vs[i] = (c * k_qsin_q14[idx + 256]) >> 13;
            phase += step;
        }
        filter_chroma_neon(us, u + x, n);
        filter_chroma_neon(vs, v + x, n);
        if (x + n < count) {
            cvbs_memcpy(us, us + TILE, EXTRA * sizeof(*us));
            cvbs_memcpy(vs, vs + TILE, EXTRA * sizeof(*vs));
            kept = EXTRA;
        }
    }
}
#endif

/* out[i] = a*in[i] + b*(in[i-m] + in[i+m]). Near an edge the tap inside the line is used
 * twice: the taps are half a period of the tone apart, so it still cancels. */
static void image_notch(const int16_t *in, int16_t *out, int n, int m, int32_t a, int32_t b)
{
    int i = 0;
    for (; i < m && i < n; ++i)
        out[i] = (int16_t)((a * in[i] + 2 * b * in[i + m] + 16384) >> 15);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (; i + 8 + m <= n; i += 8) {
        int16x8_t center = vld1q_s16(in + i);
        int16x8_t left = vld1q_s16(in + i - m);
        int16x8_t right = vld1q_s16(in + i + m);
        int32x4_t lo = vmull_n_s16(vget_low_s16(center), (int16_t)a);
        int32x4_t hi = vmull_n_s16(vget_high_s16(center), (int16_t)a);
        lo = vmlal_n_s16(lo, vget_low_s16(left), (int16_t)b);
        hi = vmlal_n_s16(hi, vget_high_s16(left), (int16_t)b);
        lo = vmlal_n_s16(lo, vget_low_s16(right), (int16_t)b);
        hi = vmlal_n_s16(hi, vget_high_s16(right), (int16_t)b);
        vst1q_s16(out + i, vcombine_s16(vrshrn_n_s32(lo, 15), vrshrn_n_s32(hi, 15)));
    }
#endif
    for (; i < n; ++i) {
        int32_t right = i + m < n ? in[i + m] : in[i - m];
        out[i] = (int16_t)((a * in[i] + b * (in[i - m] + right) + 16384) >> 15);
    }
}

#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(CVBS_SCALAR_UV)
#define CVBS_FAST 1
#include "cvbs_fast_neon.h"
#endif

static void demod_line_chroma_nv12(cvbs_decoder_t *d, const int16_t *c_pad, uint32_t line_base,
                                   uint32_t base, int32_t sub, int row, int32_t span, int fast,
                                   cvbs_line_job_t *job)
{
    uint8_t *uv_out = &d->frame_uv[(size_t)(row >> 1) * CVBS_OUT_WIDTH];
    int16_t u_mix[CVBS_UP_SRC_MAX + 8], u_flat[CVBS_UP_SRC_MAX + 8];
    int16_t v_mix[CVBS_UP_SRC_MAX + 8], v_flat[CVBS_UP_SRC_MAX + 8];
    int16_t *u_bb = u_mix, *v_bb = v_mix;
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
    int use_1h_comb = d->pal_comb_valid == 1;
    int k, cx;

    (void)k;
    (void)fast;

    if (white_span < 256) {
        if (job)
            d->pal_comb_valid = 0; /* the job goes out without colour */
        return;
    }
    if (acc_q8 < 180)
        acc_q8 = 180;  /* 0.70x floor */
    else if (acc_q8 > 640)
        acc_q8 = 640;  /* 2.50x ceiling */

    /* P = |P|(cos(phi0) - j sin(phi0)) at t_burst => phi0(t_burst) = atan2(-P_im, P_re) */
    ph0 = (uint32_t)atan2_q32(-d->pll_s, d->pll_c);
    dphi_eff = d->fsc_dphi_q32 + (uint32_t)drift_per_samp;
    th = t0 * d->fsc_dphi_q32 - ph0 + (uint32_t)(dt0 * drift_per_samp);

    /* NV12 BT.601 scaling: Cb = 128 + 257 * (U / white_span) * ACC, Cr = 128 + 182 * (V / white_span) * ACC */
    scale_cb_q14 = (int32_t)(((uint32_t)(257 * acc_q8) << 6) / (uint32_t)white_span);
    scale_cr_q14 = (int32_t)(((uint32_t)(182 * acc_q8) << 6) / (uint32_t)white_span);
    if (!d->std_is_ntsc && d->pal_v_sign < 0)
        scale_cr_q14 = -scale_cr_q14;

    if (job) {
        job->flags |= CVBS_JOB_COLOR | (d->pal_comb_valid == 2 ? CVBS_JOB_COMB : 0);
        job->phase = th;
        job->turn = dphi_eff;
        job->notch_apart = (int16_t)d->notch_stride;
        job->notch_side = job_q15(2 * d->notch_b_q15);
        job->image_apart = (int16_t)d->image_stride;
        job->image_side = job_q15(2 * d->image_b_q15);
        job->scale_cb = job_q15(4 * scale_cb_q14);
        job->scale_cr = job_q15(4 * scale_cr_q14);
        d->pal_comb_valid = 2;
        d->color_lines++;
        return;
    }
#ifdef CVBS_FAST
    if (fast) {
        chroma_fast(d, c_pad, th, dphi_eff, sub, scale_cb_q14, scale_cr_q14, uv_out);
        d->pal_comb_valid = 2;
        d->color_lines++;
        return;
    }
#endif

    /* Chroma mixing and filtering */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    mix_filter_neon(c_pad, u_bb, v_bb, n_c - 10, th, dphi_eff);
#else
    int32_t u_s[CVBS_UP_SRC_MAX + 16];
    int32_t v_s[CVBS_UP_SRC_MAX + 16];
    for (k = 0; k < n_c; k++) {
        int32_t cv = (int32_t)c_pad[k];
        u_s[k] = (cv * lut_sin_q14(th)) >> 13; /* 2 * C(t) * sin(th) => U in raw units */
        v_s[k] = (cv * lut_cos_q14(th)) >> 13; /* 2 * C(t) * cos(th) => +-V in raw units */
        th += dphi_eff;
    }

    /* Zero-phase 8x4 running boxcar cascade (total gain 32 -> >> 5, 0.000 sample delay) */
    {
        int32_t u8[CVBS_UP_SRC_MAX + 8];
        int32_t v8[CVBS_UP_SRC_MAX + 8];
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
#endif

    if (d->image_stride) {
        image_notch(u_mix, u_flat, d->up_src_n + 1, d->image_stride, d->image_a_q15, d->image_b_q15);
        image_notch(v_mix, v_flat, d->up_src_n + 1, d->image_stride, d->image_a_q15, d->image_b_q15);
        u_bb = u_flat;
        v_bb = v_flat;
    }

#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(CVBS_SCALAR_UV)
    /* Four chroma pixels span six luma steps. up_ok guarantees that both
     * interpolation taps fit the 8-sample window, including at the right edge. */
    if (d->up_ok) {
        for (k = 1; k <= 7; ++k)
            u_bb[d->up_src_n+k] = v_bb[d->up_src_n+k] = 0;
        render_uv_neon(d, u_bb, v_bb, sub, scale_cb_q14, scale_cr_q14, uv_out);
    } else
#endif
    for (cx = 0; cx < CVBS_OUT_WIDTH / 2; cx++) {
        int32_t pos = sub + (2 * cx) * d->step_q16;
        int32_t idx = pos >> 16;
        int32_t f = (pos & 0xffff) >> 8;
        int32_t u_val = u_bb[idx] + (((u_bb[idx + 1] - u_bb[idx]) * f) >> 8);
        int32_t v_val = v_bb[idx] + (((v_bb[idx + 1] - v_bb[idx]) * f) >> 8);
        int32_t uf = (u_val * scale_cb_q14) >> 14;
        int32_t vf = (v_val * scale_cr_q14) >> 14;
        int32_t cb, cr;

        {
            int32_t uo = use_1h_comb ? ((uf + d->pal_prev_u[cx]) >> 1) : uf;
            int32_t vo = use_1h_comb ? ((vf + d->pal_prev_v[cx]) >> 1) : vf;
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
    d->pal_comb_valid = 1;
    d->color_lines++;
}

/* Line [start, start + 1 line) overlaps the most recent true stream gap (>= hsync_min). */
static int line_in_gap(const cvbs_decoder_t *d, uint32_t start_q8)
{
    return d->have_gap && (int32_t)((d->last_gap_t << 8) - start_q8) >= 0 &&
           (int32_t)(start_q8 + (uint32_t)d->line_nom_q8 - (d->gap_start_t << 8)) >= 0;
}

/* raw has a halo of at least 5 + stride on each side. Keeping the same
 * origin for both outputs avoids conditional stores in the notch filter. */
static void separate_yc(const int16_t *raw, int16_t *c, int16_t *y,
                        int n, int m, int32_t na, int32_t nb)
{
    int16_t tmp[CVBS_UP_SRC_MAX + 16];
    int i = 0;
    raw -= 5;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    /* The Q15 coefficients from decoder_init fit signed 16 bits.
     * Accumulate the two side taps separately to avoid a 16-bit sum. */
    for (; i + 8 <= n + 11; i += 8) {
        int16x8_t center = vld1q_s16(raw + i);
        int16x8_t left = vld1q_s16(raw + i - m);
        int16x8_t right = vld1q_s16(raw + i + m);
        int32x4_t lo = vmull_n_s16(vget_low_s16(center), (int16_t)na);
        int32x4_t hi = vmull_n_s16(vget_high_s16(center), (int16_t)na);
        lo = vmlal_n_s16(lo, vget_low_s16(left), (int16_t)nb);
        hi = vmlal_n_s16(hi, vget_high_s16(left), (int16_t)nb);
        lo = vmlal_n_s16(lo, vget_low_s16(right), (int16_t)nb);
        hi = vmlal_n_s16(hi, vget_high_s16(right), (int16_t)nb);
        int16x8_t lum = vcombine_s16(vrshrn_n_s32(lo, 15), vrshrn_n_s32(hi, 15));
        vst1q_s16(tmp + i, lum);
        vst1q_s16(c + i, vsubq_s16(center, lum));
    }
#endif
    for (; i < n + 11; ++i) {
        int32_t sides = (int32_t)raw[i - m] + raw[i + m];
        int32_t lum = (na * raw[i] + nb * sides + 16384) >> 15;
        tmp[i] = (int16_t)lum;
        c[i] = (int16_t)(raw[i] - lum);
    }
    for (i = 0; i < n + 2; ++i) {
        int32_t lum = tmp[i + 5];
        int32_t detail = lum - ((tmp[i + 4] + tmp[i + 6]) >> 1);
        y[i] = (int16_t)(lum + ((detail * 3) >> 4));
    }
}

static void render_line(cvbs_decoder_t *d, uint32_t start_q8, int k, int is_hsync)
{
    int first, row;
    uint32_t base;
    int32_t frac0, sub, gain_q16, blank, span;
    uint8_t *out;
    int in_gap = line_in_gap(d, start_q8) ||
                 (d->low_latency && d->locked && !is_hsync && d->coast_cnt >= 3);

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
                if (d->on_job) {
                    cvbs_line_job_t job = {0};
                    job.flags = CVBS_JOB_COPY;
                    job.row = (uint16_t)row;
                    d->on_job(&job, d->ring, d->user);
                } else
                    cvbs_memcpy(&d->frame[row * CVBS_OUT_WIDTH], &d->frame[pair * CVBS_OUT_WIDTH], CVBS_OUT_WIDTH);
                d->row_t[row] = d->row_t[pair];
                if (d->low_latency && d->on_line && !d->on_job)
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
        int16_t raw_pad[CVBS_UP_SRC_MAX + 48] __attribute__((aligned(16)));
        int16_t y_src[CVBS_UP_SRC_MAX + 16] __attribute__((aligned(16)));
        int16_t c_pad[CVBS_UP_SRC_MAX + 32] __attribute__((aligned(16)));
        int fast = 0;
        const int16_t *luma_in;
        const int16_t *raw;
        const int pad = 10;
        int total = d->up_src_n + 40; /* 24 in use; the fast renderer reads whole vectors */
        uint32_t b_pad = (base - (uint32_t)pad) & RING_MASK;
        int i;
#ifdef CVBS_FAST
        uint8_t lv_room[16 + CVBS_UP_SRC_MAX + 40];
        uint8_t *lv = lv_room + 16;
#endif

        if (b_pad + (uint32_t)total <= RING_SIZE) {
            raw = &d->ring[b_pad + (uint32_t)pad];
        } else {
            for (i = 0; i < total; i++)
                raw_pad[i] = d->ring[(b_pad + (uint32_t)i) & RING_MASK];
            raw = raw_pad + pad;
        }

        if (d->on_job && d->fast_ok && gain_q16 < 32768) {
            int pair = row ^ 1;
            cvbs_line_job_t job = {0};
            job.t = base;
            job.row = (uint16_t)row;
            job.sub = sub;
            job.step = d->step_q16;
            job.count = (int16_t)d->up_src_n;
            job.blank = job_q15(blank);
            job.gain = (int16_t)gain_q16;
            if (d->color_locked && d->levels_valid && d->coast_cnt <= 2)
                demod_line_chroma_nv12(d, NULL, start_q8 >> 8, base, sub, row, span, 1, &job);
            else
                d->pal_comb_valid = 0;
            if (pair < d->height &&
                ((d->low_latency && (d->progressive || d->fields == 0)) ||
                 (int32_t)((start_q8 >> 8) - d->row_t[pair]) > d->stale_t)) {
                job.flags |= CVBS_JOB_PAIR;
                d->row_t[pair] = (start_q8 >> 8) - (uint32_t)(d->field_q8 >> 8);
            }
            d->on_job(&job, raw, d->user);
            d->row_t[row] = start_q8 >> 8;
            d->rows_written++;
            d->lines_rendered++;
            return;
        }
        if (d->on_job)
            d->lines_not_jobs++;

        if (d->color_locked && d->levels_valid && d->coast_cnt <= 2) {
#ifdef CVBS_FAST
            /* Only with the subcarrier removed: left in, it swings past the 8-bit levels. */
            fast = d->fast_ok && gain_q16 < 32768;
#endif
            /*
             * Exact 3-tap trigonometric zero-at-f_sc Y/C separator:
             *   y_notch[i] = a * raw[i] + b * (raw[i - m] + raw[i + m]),  a + 2*b*cos(m*w_sc) == 0
             *   c[i]       = raw[i] - y_notch[i]                          (exact 1.0 * C(t) at f_sc)
             */
#ifdef CVBS_FAST
            if (fast)
                separate_yc_fast(raw, c_pad, lv, d->up_src_n, d->notch_stride, d->notch_b_q15, blank, gain_q16);
            else
#endif
                separate_yc(raw, c_pad, y_src, d->up_src_n, d->notch_stride,
                            d->notch_a_q15, d->notch_b_q15);
            luma_in = y_src;
            demod_line_chroma_nv12(d, c_pad, start_q8 >> 8, base, sub, row, span, fast, NULL);
        } else {
            luma_in = raw;
            d->pal_comb_valid = 0;
            if (d->chroma_capable)
                cvbs_memset(&d->frame_uv[(size_t)(row >> 1) * CVBS_OUT_WIDTH], 128, CVBS_OUT_WIDTH);
        }

#ifdef CVBS_FAST
        if (fast)
            luma_fast(lv, sub, d->step_q16, out);
        else
#endif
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
            cvbs_memcpy(dst, out, CVBS_OUT_WIDTH);
            d->row_t[pair] = d->row_t[row] - (uint32_t)(d->field_q8 >> 8);
            if (d->low_latency && d->on_line)
                d->on_line(pair, dst, CVBS_OUT_WIDTH, d->user);
        }
    }
    d->rows_written++;
    d->lines_rendered++;
}

static void unlock(cvbs_decoder_t *d);
static void on_vsync(cvbs_decoder_t *d, uint32_t fall_q8);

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

/*
 * Noise cuts the long pulses of the vertical sync into short ones, and then none is long enough for on_rise(). Then look at the
 * mean of each half line: only in the vertical sync is it near the sync tip. Called at the end of each line, and only does
 * something from a few lines before the next vertical sync is due, until one is found.
 */
static void find_weak_vsync(cvbs_decoder_t *d)
{
    /* on_rise() has seen this one, even if on_vsync() did not take it: twice would spoil the period that tells PAL from NTSC. */
    const int seen = d->have_broad && iabs32((int32_t)(d->line_q8 - d->last_broad_q8)) <= 4 * d->line_nom_q8;
    const int32_t line = d->line_nom_q8 >> 8;
    const uint32_t start = d->line_q8 >> 8;
    int halves = 0, before = d->low_halves;

    if (d->no_vsync < d->field_k_lo - 3) {
        d->no_vsync++;
        d->low_halves = 0;
        return;
    }
    if (d->levels_valid && !line_in_gap(d, d->line_q8)) {
        halves = (ring_avg(d, start, line / 10, line * 4 / 10) < d->thr ? 1 : 0) |
                 (ring_avg(d, start, line * 6 / 10, line * 9 / 10) < d->thr ? 2 : 0);
        if (halves == 3 && before != 3 && !seen) {
            /* It began with this line, or in the middle of the last one. */
            on_vsync(d, before == 2 ? d->line_q8 - (uint32_t)(d->line_nom_q8 / 2) : d->line_q8);
            d->have_broad = 1;
            d->last_broad_q8 = d->line_q8;
            if (before == 2 && d->pending_k0) {
                d->pending_k0 = 0;
                d->cur_k = 0;
            }
        }
    }
    d->low_halves = halves;
    if (d->field == 0 && ++d->no_vsync > 2 * d->field_k_hi) { /* locked for two fields without one: better a picture at the wrong height than none */
        d->field = 1;
        d->prev_field = 0;
        d->cur_k = 0;
        d->field_guessed = 1;
    }
}

static void line_start(cvbs_decoder_t *d, uint32_t s_q8, int measured)
{
    render_line(d, d->line_q8, d->cur_k, d->cur_is_hsync);
    if (d->low_latency) {
        level_watchdog(d);
        find_weak_vsync(d);
    }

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

    if (d->coast_cnt > (d->low_latency ? LIVE_MAX_COAST : MAX_COAST))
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
        if (d->field != 0 && d->cur_k >= 0 && !valid_len && d->cur_k > 6 && !d->field_guessed) {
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
        d->field_guessed = 0;
        d->no_vsync = 0;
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
            d->no_vsync = 0;
            d->field_guessed = 0;
        }
    } else if (width >= d->broad_min && d->locked) {
        if (!d->have_broad || (int32_t)(fall_q8 - d->last_broad_q8) > 4 * d->line_nom_q8)
            on_vsync(d, fall_q8);
        d->have_broad = 1;
        d->last_broad_q8 = fall_q8;
    }
}

/* The time at which the filter crossed the threshold */
static uint32_t fall_time(const cvbs_decoder_t *d, uint32_t t, int32_t from, int32_t to, int32_t thr)
{
    int32_t frac = (from > to) ? ((from - thr) << 8) / (from - to) : 0;
    if (frac < 0)
        frac = 0;
    if (frac > 255)
        frac = 255;
    return ((t - 1U) << 8) + (uint32_t)frac - (uint32_t)d->sync_delay_q8;
}

/*
 * Most samples are far from any edge. The functions below take a run of them at once, up to the sample at which something
 * happens; cvbs_decoder_process() takes that one, by the plain rules. Afterwards the whole decoder is as if every sample had gone
 * through those rules: test_sync_runs compares it. CVBS_PLAIN_SYNC leaves only the plain rules.
 */
#ifndef CVBS_PLAIN_SYNC

/* Inlined into one function, these loops run out of registers: twice the instructions on ARM. */
#if defined(__GNUC__)
#define KEEP_APART __attribute__((noinline))
#else
#define KEEP_APART
#endif

/* How many samples can go by with none below thr. The rest is less than 16, or has one in the next 16. */
static KEEP_APART int count_above(const int16_t *v, int n, int32_t thr)
{
    int k = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (; k + 16 <= n; k += 16) {
        int16x8_t m = vminq_s16(vld1q_s16(v + k), vld1q_s16(v + k + 8));
        int16x4_t l;
        const int many = k + 64 <= n;
        if (many) {
            int16x8_t a = vminq_s16(vld1q_s16(v + k + 16), vld1q_s16(v + k + 24));
            int16x8_t b = vminq_s16(vld1q_s16(v + k + 32), vld1q_s16(v + k + 40));
            int16x8_t c = vminq_s16(vld1q_s16(v + k + 48), vld1q_s16(v + k + 56));
            a = vminq_s16(vminq_s16(m, a), vminq_s16(b, c));
            l = vmin_s16(vget_low_s16(a), vget_high_s16(a));
            l = vpmin_s16(l, l);
            l = vpmin_s16(l, l);
            if (vget_lane_s16(l, 0) >= thr) {
                k += 48;
                continue;
            }
        }
        l = vmin_s16(vget_low_s16(m), vget_high_s16(m));
        l = vpmin_s16(l, l);
        l = vpmin_s16(l, l);
        if (vget_lane_s16(l, 0) < thr)
            break;
    }
#else
    for (; k + 16 <= n; k += 16) {
        int32_t least = 32767;
        int i;
        for (i = 0; i < 16; i++)
            least = v[k + i] < least ? v[k + i] : least;
        if (least < thr)
            break;
    }
#endif
    return k;
}

static void copy_run(int16_t *to, const int16_t *v, int n)
{
    int k = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (; k + 16 <= n; k += 16) {
        int16x8_t a = vld1q_s16(v + k), b = vld1q_s16(v + k + 8);
        vst1q_s16(to + k, a);
        vst1q_s16(to + k + 8, b);
    }
#endif
    for (; k < n; k++)
        to[k] = v[k];
}

/* The filter, its value one sample earlier, and the next one, which has not been taken */
typedef struct { int32_t s, before, next; } lpf_t;

/* Take samples while the filter stays at limit or above, or, when low, at limit or below. */
static KEEP_APART int step_while(lpf_t *f, const int16_t *v, int n, int sh, int32_t limit, int low)
{
    int32_t s = f->s, before = f->before, next = 0;
    int k;
    if (low) {
        for (k = 0; k < n; k++) {
            int32_t x = v[k];
            next = s + ((x - s) >> sh);
            if (next > limit || x == CVBS_GAP_SAMPLE)
                break;
            before = s;
            s = next;
        }
    } else {
        for (k = 0; k < n; k++) {
            int32_t x = v[k];
            next = s + ((x - s) >> sh);
            if (next < limit || x == CVBS_GAP_SAMPLE)
                break;
            before = s;
            s = next;
        }
    }
    f->s = s;
    f->before = before;
    f->next = next;
    return k;
}

static void step_over(lpf_t *f)
{
    f->before = f->s;
    f->s = f->next;
}

/*
 * The filter after n samples, none of them below thr. It was not below thr before, so it never was.
 *
 * The filter forgets. Start it somewhere in the run with the least and with the greatest value it may have there. A step never
 * swaps two values: once both are equal, the true one, between them, is that too. If they do not meet, start earlier,
 * in the end from the true value.
 */
static KEEP_APART void lpf_after(lpf_t *f, const int16_t *v, int n, int sh, int32_t thr)
{
    int32_t s = f->s, high;
    int back, k = 0;

    for (back = 64; back < n; back *= 2) {
        s = thr;
        high = 32767;
        for (k = n - back; k < n - 1 && s != high; k++) {
            s += (v[k] - s) >> sh;
            high += (v[k] - high) >> sh;
        }
        if (s == high)
            break;
        s = f->s;
        k = 0;
    }
    for (; k < n - 1; k++)
        s += (v[k] - s) >> sh;
    f->before = s;
    f->s = s + ((v[n - 1] - s) >> sh);
}

/*
 * Edges that change nothing: a fall outside the window in which a line may start, and a rise too soon after it to be a pulse
 * of the sync. Noise is full of them. They stay inside a run; only the last fall is kept.
 */
typedef struct {
    int32_t since;      /* where the pulse began, in samples from the start of the run */
    int seen;           /* a fall in this run: its time is not in the decoder yet */
    int32_t at, from, to, thr;
} pulse_t;

static void pulse_open(const cvbs_decoder_t *d, pulse_t *p)
{
    p->since = (int32_t)(d->fall_q8 + (uint32_t)d->sync_delay_q8 - (d->t << 8)) >> 8;
    p->seen = 0;
}

static void pulse_fall(pulse_t *p, int k, int32_t from, int32_t to, int32_t thr)
{
    p->since = k - 1;
    p->seen = 1;
    p->at = k;
    p->from = from;
    p->to = to;
    p->thr = thr;
}

static void pulse_close(cvbs_decoder_t *d, const pulse_t *p)
{
    if (p->seen)
        d->fall_q8 = fall_time(d, d->t + (uint32_t)p->at, p->from, p->to, p->thr);
}

/* The level is known. Take samples up to the next edge that counts. No fall counts before `calm`. */
static KEEP_APART int run_to_edge(cvbs_decoder_t *d, const int16_t *v, int n, int calm)
{
    const int sh = d->sync_lpf_shift;
    const int32_t thr = d->thr, up = thr + d->hyst;
    lpf_t f = {d->sync_lpf, d->prev_s, 0};
    int k = 0;
    pulse_t p;

    pulse_open(d, &p);
    while (k < n) {
        int most = n - k;
        if (!d->low) {
            int run = f.s >= thr ? count_above(v + k, most, thr) : 0;
            if (run) {
                lpf_after(&f, v + k, run, sh, thr);
                k += run;
                most -= run;
            }
            if (most > 32)
                most = 32; /* then try whole blocks again */
            run = step_while(&f, v + k, most, sh, thr, 0);
            k += run;
            if (run == most)
                continue;
            if (v[k] == CVBS_GAP_SAMPLE || k >= calm)
                break;
            pulse_fall(&p, k, f.s, f.next, thr);
            d->low = 1;
        } else {
            k += step_while(&f, v + k, most, sh, up, 1);
            if (k == n || v[k] == CVBS_GAP_SAMPLE || k - p.since >= d->hsync_min)
                break;
            d->low = 0;
        }
        step_over(&f);
        k++;
    }
    pulse_close(d, &p);
    copy_run(&d->ring[d->t & RING_MASK], v, k);
    d->sync_lpf = f.s;
    d->prev_s = f.before;
    return k;
}

/* No level yet: the threshold follows the extremes. */
static KEEP_APART int run_searching(cvbs_decoder_t *d, const int16_t *v, int n, int calm)
{
    const int sh = d->sync_lpf_shift;
    int32_t s = d->sync_lpf, before = d->prev_s, mn = d->mn, mx = d->mx;
    int k = 0;
    pulse_t p;

    pulse_open(d, &p);
    while (k < n && v[k] != CVBS_GAP_SAMPLE) {
        const int low = d->low;
        int32_t next, mn2, mx2, thr;
        for (;;) {
            next = s + ((v[k] - s) >> sh);
            mn2 = mn + ((next - mn) >> (next < mn ? 4 : 11));
            mx2 = mx + ((next - mx) >> (next > mx ? 4 : 11));
            thr = mn2 + (((mx2 - mn2) * 44) >> 8);
            if (low ? next > thr + ((mx2 - mn2) >> 5) : next < thr)
                break;
            before = s;
            s = next;
            mn = mn2;
            mx = mx2;
            if (++k == n || v[k] == CVBS_GAP_SAMPLE)
                goto end;
        }
        if (low) {
            if (k - p.since >= d->hsync_min)
                break;
        } else {
            if (k >= calm)
                break;
            pulse_fall(&p, k, s, next, thr);
        }
        d->low = !low;
        before = s;
        s = next;
        mn = mn2;
        mx = mx2;
        k++;
    }
end:
    pulse_close(d, &p);
    copy_run(&d->ring[d->t & RING_MASK], v, k);
    d->sync_lpf = s;
    d->prev_s = before;
    d->mn = mn;
    d->mx = mx;
    return k;
}

/* In a pause of the radio that is long enough to count. */
static KEEP_APART int run_in_gap(cvbs_decoder_t *d, const int16_t *v, int n)
{
    int16_t *to = &d->ring[d->t & RING_MASK];
    const int16_t held = d->prev_v;
    int k;

    for (k = 0; k < n && v[k] == CVBS_GAP_SAMPLE; k++)
        to[k] = held;
    if (k == 0)
        return 0;
    d->cur_gap_len += (uint32_t)k;
    d->last_gap_t = d->t + (uint32_t)k - 1U;
    if (d->pll_init != 0)
        d->pll_rephase = 1;
    return k;
}

/* Take samples at which nothing happens. Returns how many, 0 if the next one needs the plain rules. */
static int take_run(cvbs_decoder_t *d, const int16_t *v, int n)
{
    const int known = d->levels_valid;
    int32_t left = RING_SIZE - (int32_t)(d->t & RING_MASK);
    int k, calm;

    /* Without low_latency the extremes are followed all the time. */
    if (!d->low_latency || !d->sync_lpf_init)
        return 0;
    if (n > left)
        n = left;
    /* Before the time at which a line starts without an edge */
    if (d->locked)
        left = ((int32_t)(d->pred_q8 + (uint32_t)d->win_q8 - (d->t << 8)) >> 8) + 1;
    else
        left = (int32_t)(d->freerun_next_q8 - (d->t << 8) + 255U) >> 8;
    if (n > left)
        n = left;
    if (n <= 0)
        return 0;
    if (d->in_gap) {
        if (d->cur_gap_len < (uint32_t)d->hsync_min)
            return 0;
        k = run_in_gap(d, v, n);
    } else {
        if (!d->locked && d->reacquire_win > 0U) {
            if (d->unlock_samps >= d->reacquire_win)
                return 0;
            if ((uint32_t)n > d->reacquire_win - d->unlock_samps)
                n = (int)(d->reacquire_win - d->unlock_samps);
        }
        /* A fall takes its time from before its sample, so up to here it is too early for the window. */
        calm = d->locked ? ((int32_t)(d->pred_q8 - (uint32_t)d->win_q8 - (d->t << 8)) >> 8) + 1 : n;
        k = known ? run_to_edge(d, v, n, calm) : run_searching(d, v, n, calm);
        if (k == 0)
            return 0;
        if (!d->locked && d->reacquire_win > 0U)
            d->unlock_samps += (uint32_t)k;
        d->prev_v = v[k - 1];
    }
    if (k)
        d->prev_raw = v[k - 1];
    d->t += (uint32_t)k;
    return k;
}
#endif

void cvbs_decoder_process(cvbs_decoder_t *d, const int16_t *v, int n)
{
    int k = 0;
    const int sh = d->sync_lpf_shift;

    while (k < n) {
#ifndef CVBS_PLAIN_SYNC
        int run = take_run(d, v + k, n - k);
        if (run > 0) {
            k += run;
            continue;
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
                        d->fall_q8 = fall_time(d, t, d->prev_s, s, thr);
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
