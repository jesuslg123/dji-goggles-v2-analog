#include "cvbs_decoder.h"

#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define RING_SIZE (1 << CVBS_RING_BITS)
#define RING_MASK (RING_SIZE - 1)
#define LOCK_EDGES 5      /* consecutive well-spaced hsyncs needed to lock */
#define MAX_COAST 50
#define RELEARN_LINES 1200 /* ~77 ms without an accepted level measurement -> re-learn */
#define NOISE_JUMP 9000
#define NOISE_HOLD_LINES 2 /* lines treated as dropout after the last out-of-range sample */
#define LEVEL_ALT_LINES 100 /* consistent out-of-range level measurements before adopting them */      /* lines without an edge before declaring lock lost */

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
};

/*
 * k = 0 is the first line start strictly after the first broad pulse of a field.
 * PAL (BT.470): field 1 broad pulses start at line 1 -> k=0 is line 2, so
 *   line 23 (first active, top half-line) is k=21; field 2 broad starts mid-line 313
 *   -> k=0 is line 314, first active line 336 is k=22.
 * NTSC (SMPTE 170M): field 1 broad at line 4 -> k=0 line 5, line 21 is k=16;
 *   field 2 broad mid-line 266 -> k=0 line 267, line 284 is k=17. Field order for NTSC
 *   has not been checked against a real signal.
 */
static const struct std_timing std_tab[2] = {
    /* PAL */ {64000, 10500, 52000, 5600, 9800, {21, 22}, 288, 576, 625, 7, 3},
    /* NTSC */ {63556, 9400, 52660, 5400, 8900, {16, 17}, 240, 480, 525, 5, 2},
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

    {
        uint8_t *p = (uint8_t *)d;
        for (i = 0; i < (int)sizeof(*d); i++)
            p[i] = 0;
    }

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
    d->hsync_min = ns_to_samples(fs_khz, 3500);
    d->hsync_max = ns_to_samples(fs_khz, 7000);
    d->broad_min = ns_to_samples(fs_khz, 15000);
    d->first_k[0] = s->first_active_k[0];
    d->first_k[1] = s->first_active_k[1];
    d->active_lines = s->active_lines;
    /* From one vsync to the next the line index reaches lines/2 - 1 or lines/2. */
    d->field_k_lo = s->lines_per_frame / 2 - 2;
    d->field_k_hi = s->lines_per_frame / 2 + 2;
    /* Exact interlaced flywheel lengths: PAL 312+313=625 (cur_k 0..311, 0..312), NTSC 262+263=525. */
    d->len_k[0] = s->lines_per_frame / 2 - 1;
    d->len_k[1] = s->lines_per_frame / 2;
    d->field_q8 = (int32_t)((int64_t)d->line_nom_q8 * s->lines_per_frame / 2);
    d->height = s->height;
    d->white_num = s->white_num;
    d->white_den = s->white_den;
    d->line_len_q8 = d->line_nom_q8;
    d->cur_k = -1;
    d->on_frame = cb;
    d->user = user;

    d->mn = 32767;
    d->mx = -32768;
    {
        /* Fast renderer: every 8-pixel group must fit in an 8-sample window (index + 1 <= 7),
         * for any sub-sample phase: 7 * step + 1 sample < 7 samples. */
        int x;
        for (x = 0; x < CVBS_OUT_WIDTH; x++)
            d->up_xstep[x] = x * d->step_q16;
        d->up_src_n = ((0xffff + (CVBS_OUT_WIDTH - 1) * d->step_q16) >> 16) + 2;
        d->up_ok = 7 * d->step_q16 < 5 * 65536 && d->up_src_n + 8 <= CVBS_UP_SRC_MAX;
    }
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

    if (blank - tip < 256) /* not a plausible sync pulse (also bounds the gain below) */
        return;
    if (d->levels_valid) {
        /*
         * Plausibility gate: a line of noise (RF dropout) still produces "levels", and accepting
         * them drags blank/threshold far off (bright picture, then lost lock that never recovers
         * because levels only update while locked). Reject measurements more than a quarter of
         * the sync depth away. Rejected measurements that agree with each other (a real change of
         * the signal, or levels first learnt on noise) are tracked as an alternative, adopted
         * after LEVEL_ALT_LINES consistent lines; noise never agrees with itself that long.
         */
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
            d->levels_valid = 0; /* adopt outright */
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

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/*
 * Fast path (see cvbs_decoder_t.up_*): ~1.7x faster decode at 3.84 Msps. Same single linear
 * interpolation as the generic path; levels/gain are linear so applying them per input sample
 * first only changes rounding. Values stay unclipped int16 (+-8192) until the final pixel.
 */
static void render_line_fast(const cvbs_decoder_t *d, uint32_t start_q8, uint8_t *out,
                             int32_t blank, int32_t gain_q16)
{
    int16_t src[CVBS_UP_SRC_MAX + 8] __attribute__((aligned(16)));
    int16_t lv[CVBS_UP_SRC_MAX + 16] __attribute__((aligned(16)));
    int32_t frac0 = (int32_t)((start_q8 & 0xff) << 8) + (d->act_start_q8 << 8);
    uint32_t base = (start_q8 >> 8) + (uint32_t)(frac0 >> 16);
    int32_t sub = frac0 & 0xffff; /* Q16 sub-sample phase of pixel 0 */
    int n = d->up_src_n, i, g;
    uint32_t b0 = base & RING_MASK;
    int32x4_t v_blank = vdupq_n_s32(blank), v_sub = vdupq_n_s32(sub);
    int32x4_t v_ffff = vdupq_n_s32(0xffff);
    int16x8_t lo_lim = vdupq_n_s16(-8192), hi_lim = vdupq_n_s16(8192);
    uint16x8_t k514 = vdupq_n_u16(514), k256 = vdupq_n_u16(256);

    /* 1. contiguous copy of the line's input samples (ring may wrap) */
    if (b0 + (uint32_t)n + 8 <= RING_SIZE) {
        memcpy(src, &d->ring[b0], (size_t)(n + 8) * sizeof(int16_t));
    } else {
        for (i = 0; i < n + 8; i++)
            src[i] = d->ring[(b0 + (uint32_t)i) & RING_MASK];
    }

    /* 2. level/gain per input sample (unclipped, bounded to +-8192) */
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

    /* 3. per 8 pixels: positions -> window-relative indices + Q15 weights, vtbl2, blend */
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
        /* byte pair (2r, 2r+1) of int16 sample r, little-endian: r * 514 + 256 */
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

/* Line [start, start + 1 line) overlaps the most recent stream gap. Line timestamps are q8 (wrap
 * every 2^24 samples), so compare in the q8 domain. */
static int line_in_gap(const cvbs_decoder_t *d, uint32_t start_q8)
{
    return d->have_gap && (int32_t)((d->last_gap_t << 8) - start_q8) >= 0 &&
           (int32_t)(start_q8 + (uint32_t)d->line_nom_q8 - (d->gap_start_t << 8)) >= 0;
}

static void render_line(cvbs_decoder_t *d, uint32_t start_q8, int k, int is_hsync)
{
    int first, row, x;
    uint32_t base;
    int32_t frac0, gain_q16, blank, span;
    uint8_t *out;
    int in_gap = line_in_gap(d, start_q8);

    /* Never measure sync/blank levels on a line that contains gap filler: one such average drags
     * blank and the slicer threshold thousands of codes off (bright picture, then lost lock). */
    if (is_hsync && !in_gap)
        update_levels(d, start_q8 >> 8);
    if (d->field == 0 || k < 0)
        return;

    first = d->first_k[d->field - 1];
    if (k < first || k >= first + d->active_lines)
        return;
    row = 2 * (k - first) + (d->field - 1);
    if (row < 0 || row >= d->height)
        return;
    if (d->skip_render || in_gap) {
        /* Load shedding, or the line overlaps a stream gap: keep the previous pixels for this row. */
        d->rows_written++;
        d->lines_rendered++;
        return;
    }

    if (d->levels_valid) {
        blank = d->blank;
        span = d->blank - d->tip; /* sync depth; white sits white_num/white_den of it above blank */
        gain_q16 = (255 * 65536 * d->white_den) / (d->white_num * span);
    } else if (d->low_latency) {
        /* Free-run snow fallback when unlocked / no valid sync levels yet */
        blank = (d->mn + d->mx) >> 1;
        span = d->mx - d->mn;
        if (span < 256)
            span = 256;
        gain_q16 = (255 * 65536) / span;
    } else {
        return;
    }

    base = start_q8 >> 8;
    frac0 = (int32_t)((start_q8 & 0xff) << 8) + (d->act_start_q8 << 8);
    out = &d->frame[row * CVBS_OUT_WIDTH];

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if (d->up_ok) {
        render_line_fast(d, start_q8, out, blank, gain_q16);
    } else {
        int32x4_t v_blank = vdupq_n_s32(blank);
        int32_t pos = frac0;
        int32_t step = d->step_q16;
        for (x = 0; x + 8 <= CVBS_OUT_WIDTH; x += 8) {
            int32_t tmp[8];
            int j;
            for (j = 0; j < 8; j++) {
                uint32_t idx = base + (uint32_t)(pos >> 16);
                int32_t f = (pos & 0xffff) >> 1;
                int32_t a = d->ring[idx & RING_MASK];
                int32_t b = d->ring[(idx + 1) & RING_MASK];
                tmp[j] = a + (((b - a) * f) >> 15);
                pos += step;
            }
            {
                int32x4_t v0 = vshrq_n_s32(vmulq_n_s32(vsubq_s32(vld1q_s32(tmp), v_blank), gain_q16), 16);
                int32x4_t v1 = vshrq_n_s32(vmulq_n_s32(vsubq_s32(vld1q_s32(tmp + 4), v_blank), gain_q16), 16);
                int16x8_t v16 = vcombine_s16(vqmovn_s32(v0), vqmovn_s32(v1));
                vst1_u8(out + x, vqmovun_s16(v16));
            }
        }
        for (; x < CVBS_OUT_WIDTH; x++) {
            uint32_t idx = base + (uint32_t)(pos >> 16);
            int32_t f = (pos & 0xffff) >> 1;
            int32_t a = d->ring[idx & RING_MASK];
            int32_t b = d->ring[(idx + 1) & RING_MASK];
            int32_t v = a + (((b - a) * f) >> 15);
            int32_t y = ((v - blank) * gain_q16) >> 16;
            out[x] = (uint8_t)(y < 0 ? 0 : (y > 255 ? 255 : y));
            pos += step;
        }
    }
#else
    for (x = 0; x < CVBS_OUT_WIDTH; x++) {
        int32_t pos = frac0 + x * d->step_q16; /* Q16 offset from base */
        uint32_t idx = base + (uint32_t)(pos >> 16);
        int32_t f = (pos & 0xffff) >> 1;        /* Q15 */
        int32_t a = d->ring[idx & RING_MASK];
        int32_t b = d->ring[(idx + 1) & RING_MASK];
        int32_t v = a + (((b - a) * f) >> 15);
        int32_t y = ((v - blank) * gain_q16) >> 16; /* |v-blank| < 2^16 -> no overflow */
        out[x] = (uint8_t)(y < 0 ? 0 : (y > 255 ? 255 : y));
    }
#endif
    if (d->low_latency && d->on_line)
        d->on_line(row, out, CVBS_OUT_WIDTH, d->user);
    if (d->low_latency && (d->progressive || d->fields == 0)) {
        int pair = row ^ 1;
        if (pair >= 0 && pair < d->height) {
            uint8_t *dst = &d->frame[pair * CVBS_OUT_WIDTH];
            memcpy(dst, out, CVBS_OUT_WIDTH);
            if (d->on_line)
                d->on_line(pair, dst, CVBS_OUT_WIDTH, d->user);
        }
    }
    d->rows_written++;
    d->lines_rendered++;
}

/*
 * Sync/blank levels are only measured on locked lines and only accepted when plausible. If the
 * signal's levels moved (retune with another LO offset, different VTX), the old threshold can
 * leave the decoder unlocked or falsely locked on picture content, and no measurement is accepted
 * again. After RELEARN_LINES lines (longer than any RF dropout) with no accepted measurement, drop
 * the levels and re-acquire on the coarse min/max trackers, restarted wide open so their fast
 * attack spans the signal within a line.
 */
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
        if (!d->in_gap) { /* coasting through a known stream gap does not count toward unlock */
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
            /*
             * Missed VSYNC (radio pause or RF dropout): close the field where its VSYNC was due,
             * i.e. after the length last measured for this parity, so the next field starts on
             * the right line (closing late shifted the whole next field down several lines).
             * Publish it so the image never freezes; interlaced fields alternate parity.
             */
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

    while (ph >= L - L / 4)
        ph -= L;
    while (ph < -L / 4)
        ph += L;
    /* Broad pulses starting on the line grid -> field 1; mid-line -> field 2. */
    field = (iabs32(ph) < L / 4) ? 1 : 2;

    if (d->low_latency) {
        int valid_len = (d->cur_k >= d->field_k_lo - 4 && d->cur_k <= d->field_k_hi + 4);
        /*
         * VSYNC gate: in RF noise bursts broad "pulses" appear anywhere; restarting the field on
         * one shifts the picture vertically and splits fields (OSD jumps, flashes). Once a field
         * is running, accept a VSYNC only where it is due (or just after the flywheel closed a
         * field that missed it). An out-of-place one is only followed if the next one comes one
         * field period later, i.e. the real vertical phase moved.
         */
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
        /* Keep nominal interlaced flywheel length (312+313=625 PAL, 262+263=525 NTSC) so missed
         * VSYNCs never drift vertically even across several consecutive dropouts. */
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

    /* The field that just ended is valid if it had the right length and parity. */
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
             * A line sync outside the flywheel window. A real capture has phase jumps (about 12.9 us
             * of the stream missing at a few places), after which every sync falls outside the window
             * and the flywheel would only coast. Two such syncs one line apart re-lock to the new phase.
             */
            if (iabs32((int32_t)(fall_q8 - d->pred_q8)) > d->win_q8) {
                if (d->cand_cnt > 0 &&
                    iabs32((int32_t)(fall_q8 - d->cand_q8) - d->line_nom_q8) <= d->win_q8)
                    d->cand_cnt++;
                else
                    d->cand_cnt = 1;
                d->cand_q8 = fall_q8;
                if (d->cand_cnt >= 2) {
                    line_start(d, fall_q8, 0);
                    d->coast_cnt = 0;
                    d->cur_is_hsync = 1;
                    d->cand_cnt = 0;
                    d->relocks++;
                }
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
    int k;

    for (k = 0; k < n; k++) {
        int32_t x = v[k];
        uint32_t t = d->t;
        int32_t thr, hyst;

        /*
         * RF dropout detector: the goggles' radio periodically loses the signal for 30-50 ms (IQ
         * amplitude near zero), and the FM output then swings far beyond the sync tip, which real
         * video never does (detected as sample-to-sample jumps). Treat that stretch (plus NOISE_HOLD_LINES after the last outlier)
         * exactly like a capture gap, so noise never moves the line/field phase or the picture.
         */
        if (x != CVBS_GAP_SAMPLE && d->prev_raw != CVBS_GAP_SAMPLE) {
            int32_t jump_thr = NOISE_JUMP;
            if (d->levels_valid) {
                int32_t scaled = ((d->blank - d->tip) * 5) >> 1;
                if (scaled > jump_thr)
                    jump_thr = scaled;
            }
            if (iabs32(x - d->prev_raw) > jump_thr) {
                /* Two jumps no video can make within 32 samples: FM noise. */
                if ((uint32_t)(t - d->last_jump_t) < 32U) {
                    d->noise_until = t + (uint32_t)(NOISE_HOLD_LINES * (d->line_nom_q8 >> 8));
                    d->noise_samples++;
                }
                d->last_jump_t = t;
            }
        }
        d->prev_raw = (int16_t)x;
        if (x == CVBS_GAP_SAMPLE || (int32_t)(d->noise_until - t) > 0) {
            /* Stream gap filler (radio capture pause) or RF dropout: no slicing, no level tracking;
             * abandon any pulse in progress so the gap is never measured as a broad (VSYNC) pulse.
             * The flywheel below keeps counting lines so the picture geometry survives the gap. */
            if (!d->in_gap)
                d->gap_start_t = t;
            d->in_gap = 1;
            d->have_gap = 1;
            d->last_gap_t = t;
            d->low = 0;
            x = d->prev_v;
            d->ring[t & RING_MASK] = (int16_t)x; /* hold, never the filler value itself */
        } else {
            d->ring[t & RING_MASK] = (int16_t)x;
            d->in_gap = 0;
            /* Coarse level trackers: fast attack, slow release (~1 ms). In low-latency mode they are
             * only read while levels_valid == 0 (which never resets there), so skip them after. */
            if (!(d->low_latency && d->levels_valid)) {
                if (x < d->mn)
                    d->mn += (x - d->mn) >> 3;
                else
                    d->mn += (x - d->mn) >> 14;
                if (x > d->mx)
                    d->mx += (x - d->mx) >> 3;
                else
                    d->mx += (x - d->mx) >> 14;
            }

            if (d->levels_valid) {
                thr = d->thr;
                hyst = d->hyst;
            } else {
                /* Sync tip -> white spans 1.0 V; mid-sync is ~15 % above the tip. */
                thr = d->mn + (((d->mx - d->mn) * 38) >> 8);
                hyst = (d->mx - d->mn) >> 5;
            }

            if (!d->low) {
                if (x < thr) {
                    int32_t pv = d->prev_v;
                    int32_t frac = (pv > x) ? ((pv - thr) << 8) / (pv - x) : 0;
                    if (frac < 0)
                        frac = 0;
                    if (frac > 255)
                        frac = 255;
                    d->fall_q8 = ((t - 1) << 8) + (uint32_t)frac;
                    d->low = 1;
                    on_fall(d, d->fall_q8);
                }
            } else if (x > thr + hyst) {
                int32_t width = (int32_t)((t << 8) - d->fall_q8) >> 8;
                d->low = 0;
                on_rise(d, d->fall_q8, width);
            }
        }

        /* Flywheel: no edge inside the window -> coast on the prediction. */
        if (d->locked && (int32_t)((t << 8) - (d->pred_q8 + (uint32_t)d->win_q8)) > 0) {
            line_start(d, d->pred_q8, 0);
        } else if (!d->locked && d->low_latency &&
                   (int32_t)((t << 8) - d->freerun_next_q8) >= 0) {
            /* Free-run snow when unlocked so the pilot sees live static instead of a frozen frame */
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
        d->t = t + 1;
    }
}
