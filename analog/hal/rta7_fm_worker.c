/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rta7_fm_worker.c: Freestanding 3x1 ms radio IQ ring follower, Phase 1 video_ring_t producer,
 * and Phase 2 direct-to-LCDC NV12 CVBS pipeline for `rta7` (Cortex-A7 + NEON).
 *
 * Compiles with:
 *   arm-none-eabi-gcc -mcpu=cortex-a7 -marm -mfpu=neon -mfloat-abi=softfp -O3 -ffreestanding -fno-builtin
 * with zero libc/libgcc/libm dependencies.
 */
#include "rta7_fm_worker.h"
#include "video_ring.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static inline void rta7_fill_u8(uint8_t *dst, uint8_t val, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = val;
}

static inline void rta7_copy_u8(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
}

static inline const int16_t *rta7_slot_ptr(const int16_t *iq_ring, uint32_t slot_idx)
{
    return iq_ring + (slot_idx * RTA7_IQ_SLOT_SAMPLES * 2U);
}

static inline void rta7_head_snapshot(rta7_fm_worker_t *w, uint32_t slot_idx)
{
    const uint32_t *p = (const uint32_t *)(const void *)rta7_slot_ptr(w->iq_ring, slot_idx);
    uint32_t i;

    if (w->ops.dcache_inv)
        w->ops.dcache_inv(p, RTA7_HEAD_WORDS * 4U);
    for (i = 0; i < RTA7_HEAD_WORDS; i++)
        w->saved_heads[slot_idx][i] = ((const volatile uint32_t *)p)[i];
}

static inline int rta7_head_changed(rta7_fm_worker_t *w, uint32_t slot_idx)
{
    const uint32_t *p = (const uint32_t *)(const void *)rta7_slot_ptr(w->iq_ring, slot_idx);
    uint32_t i;
    int diff = 0;

    if (w->ops.dcache_inv)
        w->ops.dcache_inv(p, RTA7_HEAD_WORDS * 4U);
    for (i = 0; i < RTA7_HEAD_WORDS; i++) {
        uint32_t v = ((const volatile uint32_t *)p)[i];
        if (v != w->saved_heads[slot_idx][i]) {
            w->saved_heads[slot_idx][i] = v;
            diff = 1;
        }
    }
    return diff;
}

void rta7_worker_init(rta7_fm_worker_t *w, const int16_t *iq_ring, void *video_ring,
                      const rta7_worker_ops_t *ops, int invert)
{
    uint32_t s, i;
    w->iq_ring = iq_ring;
    w->video_ring = video_ring;
    if (ops) {
        w->ops = *ops;
    } else {
        w->ops.dcache_inv = (void (*)(const void *, uint32_t))0;
        w->ops.now_us = (uint32_t (*)(void *))0;
        w->ops.yield_us = (void (*)(uint32_t, void *))0;
        w->ops.ctx = (void *)0;
    }
    r7_bridge_init(&w->bridge, 30720000, 0, invert);
    w->last_slot_us = 0U;
    w->last_slot_idx = 0U;
    w->synced = 0;
    for (s = 0; s < RTA7_IQ_SLOTS; s++)
        for (i = 0; i < RTA7_HEAD_WORDS; i++)
            w->saved_heads[s][i] = 0U;
    w->grid_us = 0U;
    w->last_edge_us = 0U;
    w->active_slot = 0U;
    w->follower_locked = 0;
    w->follower_in_pause = 0;
    w->follower_prev_valid = 0;
    w->slots_pub = 0U;
    w->slots_gap = 0U;
    w->pauses = 0U;
    w->sync_resets = 0U;
}

/* Compute whole 1 ms gap slots to bridge a radio pause (same rule as kmod/fm_slot.h). */
static inline uint32_t rta7_pause_fill_slots(uint32_t dt_us)
{
    uint32_t n_ms = (dt_us + 100U) / 1000U;
    uint32_t fill = (n_ms > 1U) ? (n_ms - 1U) : 0U;
    return (fill <= RTA7_MAX_FILL_SLOTS) ? fill : 0U;
}

uint32_t rta7_worker_on_slot(rta7_fm_worker_t *w, uint32_t slot_idx, int pre_pause)
{
    uint32_t pushed = 0U;
    uint32_t now = w->ops.now_us ? w->ops.now_us(w->ops.ctx) : 0U;
    const int16_t *slot_ptr;
    int tail_blank;

    if (slot_idx >= RTA7_IQ_SLOTS)
        slot_idx %= RTA7_IQ_SLOTS;

    if (w->synced && w->ops.now_us) {
        uint32_t dt_us = now - w->last_slot_us;
        uint32_t expected_idx = (w->last_slot_idx + 1U) % RTA7_IQ_SLOTS;
        if (dt_us >= 1800U || slot_idx != expected_idx) {
            uint32_t fill = rta7_pause_fill_slots(dt_us);
            if (fill > 0U && w->video_ring) {
                uint32_t gap_samples = fill * RTA7_FM_SLOT_SAMPLES;
                r7_bridge_push_gap_to_ring(&w->bridge, gap_samples, w->video_ring);
                w->slots_gap += fill;
                w->pauses++;
                pushed += gap_samples;
            } else {
                w->bridge.fast_prev_valid = 0;
            }
        }
    }

    slot_ptr = rta7_slot_ptr(w->iq_ring, slot_idx);
    if (w->ops.dcache_inv)
        w->ops.dcache_inv(slot_ptr, RTA7_IQ_SLOT_BYTES);

    tail_blank = pre_pause ? (int)RTA7_PAUSE_TAIL_BLANK : 0;
    if (w->video_ring) {
        pushed += (uint32_t)r7_bridge_process_neon_to_ring(
            &w->bridge, slot_ptr, (int)RTA7_IQ_SLOT_SAMPLES, w->video_ring, tail_blank);
    }

    w->last_slot_us = now;
    w->last_slot_idx = slot_idx;
    w->synced = 1;
    w->slots_pub++;
    return pushed;
}

/*
 * Shared cooperative 3-slot DMA follower engine.
 * Calls `emit_slot(cb_ctx, slot_idx, prev_valid, tail_blank)` on each completed 1 ms slot and
 * `emit_gap(cb_ctx, fill_slots)` on resuming from a ~3 ms radio pause.
 */
typedef uint32_t (*rta7_emit_slot_fn)(void *cb_ctx, uint32_t slot_idx, int prev_valid,
                                      uint32_t tail_blank);
typedef uint32_t (*rta7_emit_gap_fn)(void *cb_ctx, uint32_t fill_slots);

static uint32_t rta7_follower_step(rta7_fm_worker_t *w, rta7_emit_slot_fn emit_slot,
                                   rta7_emit_gap_fn emit_gap, void *cb_ctx)
{
    uint32_t now = w->ops.now_us ? w->ops.now_us(w->ops.ctx) : 0U;
    uint32_t s;

    if (!w->iq_ring || !w->ops.now_us)
        return 0U;

    /* State 0: Acquire initial DMA edge on any of the 3 slots */
    if (w->follower_locked == 0) {
        for (s = 0; s < RTA7_IQ_SLOTS; s++)
            rta7_head_snapshot(w, s);
        w->last_edge_us = now;
        w->follower_locked = 1; /* armed, waiting for first changed head */
        if (w->ops.yield_us)
            w->ops.yield_us(50U, w->ops.ctx);
        return 0U;
    }
    if (w->follower_locked == 1) {
        for (s = 0; s < RTA7_IQ_SLOTS; s++) {
            if (rta7_head_changed(w, s)) {
                w->active_slot = s;
                w->grid_us = now;
                w->last_edge_us = now;
                w->follower_in_pause = 0;
                w->follower_prev_valid = 0;
                w->follower_locked = 2;
                return 0U;
            }
        }
        if ((now - w->last_edge_us) > RTA7_GAP_RESYNC_US) {
            w->follower_locked = 0;
            w->sync_resets++;
        } else if (w->ops.yield_us) {
            w->ops.yield_us(50U, w->ops.ctx);
        }
        return 0U;
    }

    /* State 2a: Waiting for DMA to resume after a ~3 ms radio capture pause */
    if (w->follower_in_pause) {
        uint32_t dt = now - w->grid_us;
        if (dt > RTA7_GAP_RESYNC_US) {
            w->follower_locked = 0;
            w->follower_in_pause = 0;
            w->sync_resets++;
            return 0U;
        }
        if (dt < RTA7_PAUSE_WAKE_US) {
            if (w->ops.yield_us)
                w->ops.yield_us(RTA7_PAUSE_WAKE_US - dt, w->ops.ctx);
            return 0U;
        }
        for (s = 0; s < RTA7_IQ_SLOTS; s++) {
            if (rta7_head_changed(w, s)) {
                uint32_t fill = rta7_pause_fill_slots(dt);
                uint32_t out = 0U;
                w->active_slot = s;
                w->grid_us = now;
                w->last_edge_us = now;
                w->follower_in_pause = 0;
                w->follower_prev_valid = 0;
                if (fill > 0U) {
                    w->pauses++;
                    out = emit_gap(cb_ctx, fill);
                }
                return out;
            }
        }
        if (w->ops.yield_us)
            w->ops.yield_us(30U, w->ops.ctx);
        return 0U;
    }

    /* State 2b: Phase-locked normal 1 ms slot tracking */
    {
        uint32_t since = now - w->grid_us;
        uint32_t next1 = (w->active_slot + 1U) % RTA7_IQ_SLOTS;
        uint32_t next2 = (w->active_slot + 2U) % RTA7_IQ_SLOTS;
        int ch1, ch2;

        if ((now - w->last_edge_us) > RTA7_GAP_RESYNC_US) {
            w->follower_locked = 0;
            w->sync_resets++;
            return 0U;
        }
        if (since < RTA7_EDGE_LEAD_US) {
            if (w->ops.yield_us)
                w->ops.yield_us(RTA7_EDGE_LEAD_US - since, w->ops.ctx);
            return 0U;
        }

        ch1 = rta7_head_changed(w, next1);
        ch2 = rta7_head_changed(w, next2);
        if (!ch1 && !ch2) {
            if (since >= RTA7_PAUSE_DETECT_US) {
                /* Radio stopped writing at end of active_slot: publish it now before wrap */
                uint32_t out = emit_slot(cb_ctx, w->active_slot, w->follower_prev_valid,
                                         RTA7_PAUSE_TAIL_BLANK);
                w->follower_prev_valid = 0;
                for (s = 0; s < RTA7_IQ_SLOTS; s++)
                    rta7_head_snapshot(w, s);
                w->follower_in_pause = 1;
                return out;
            }
            if (w->ops.yield_us)
                w->ops.yield_us(25U, w->ops.ctx);
            return 0U;
        }

        /* DMA advanced by k = 1 or 2 slots */
        {
            uint32_t k = ch2 ? 2U : 1U;
            uint32_t out = 0U;
            uint32_t pred = w->grid_us + k * 1000U;

            w->last_edge_us = now;
            if ((int32_t)(now - pred) < 0)
                w->grid_us = now;
            else if ((now - pred) > 400U)
                w->grid_us = now - 400U;
            else
                w->grid_us = pred;

            out += emit_slot(cb_ctx, w->active_slot, w->follower_prev_valid, 0U);
            if (k == 2U)
                out += emit_slot(cb_ctx, next1, 1, 0U);
            w->active_slot = (w->active_slot + k) % RTA7_IQ_SLOTS;
            w->follower_prev_valid = 1;
            return out;
        }
    }
}

static uint32_t phase1_emit_slot(void *cb_ctx, uint32_t slot_idx, int prev_valid,
                                 uint32_t tail_blank)
{
    rta7_fm_worker_t *w = (rta7_fm_worker_t *)cb_ctx;
    const int16_t *slot_ptr = rta7_slot_ptr(w->iq_ring, slot_idx);
    uint32_t n;

    if (!prev_valid)
        w->bridge.fast_prev_valid = 0;
    if (w->ops.dcache_inv)
        w->ops.dcache_inv(slot_ptr, RTA7_IQ_SLOT_BYTES);
    n = (uint32_t)r7_bridge_process_neon_to_ring(&w->bridge, slot_ptr, (int)RTA7_IQ_SLOT_SAMPLES,
                                                 w->video_ring, (int)tail_blank);
    w->slots_pub++;
    return n;
}

static uint32_t phase1_emit_gap(void *cb_ctx, uint32_t fill_slots)
{
    rta7_fm_worker_t *w = (rta7_fm_worker_t *)cb_ctx;
    uint32_t gap_samples = fill_slots * RTA7_FM_SLOT_SAMPLES;
    r7_bridge_push_gap_to_ring(&w->bridge, gap_samples, w->video_ring);
    w->slots_gap += fill_slots;
    return gap_samples;
}

uint32_t rta7_worker_poll_step(rta7_fm_worker_t *w)
{
    if (!w || !w->video_ring)
        return 0U;
    return rta7_follower_step(w, phase1_emit_slot, phase1_emit_gap, w);
}

/* ---- Phase 2: Full freestanding rta7 pipeline (FM NEON + CVBS NEON + direct NV12 -> LCDC) ---- */

static inline void rta7_unpack_i8_to_i16(const int8_t *src, int16_t *dst, uint32_t n)
{
    uint32_t i = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (; i + 16U <= n; i += 16U) {
        int8x16_t v8 = vld1q_s8(src + i);
        int16x8_t lo = vshll_n_s8(vget_low_s8(v8), 8);
        int16x8_t hi = vshll_n_s8(vget_high_s8(v8), 8);
        vst1q_s16(dst + i, lo);
        vst1q_s16(dst + i + 8U, hi);
    }
#endif
    for (; i < n; i++)
        dst[i] = (int16_t)((int16_t)src[i] << 8);
}

static int rta7_choose_free_buf(const rta7_full_pipeline_t *p)
{
    uint32_t k;
    for (k = 1U; k <= RTA7_DISP_NBUF; k++) {
        uint32_t idx = (p->front_idx + k) % RTA7_DISP_NBUF;
        if (!p->buf_in_flight[idx])
            return (int)idx;
    }
    return -1;
}

void rta7_full_on_plane_pop(rta7_lcdc_frame_t *frame, void *ctx)
{
    rta7_full_pipeline_t *p = (rta7_full_pipeline_t *)ctx;
    uint32_t i;
    if (!p || !frame)
        return;
    for (i = 0; i < RTA7_DISP_NBUF; i++) {
        if (frame == &p->desc[i] || frame->phys_addr == p->desc[i].phys_addr) {
            p->buf_in_flight[i] = 0U;
            p->frames_returned++;
            break;
        }
    }
}

static void rta7_on_cvbs_field(const uint8_t *luma, int w, int h, void *user)
{
    rta7_full_pipeline_t *p = (rta7_full_pipeline_t *)user;
    uint32_t new_lines = p->cvbs.lines_rendered - p->lines_at_field;
    int back;
    uint8_t *dst_y, *dst_uv;
    uint32_t copy_w, copy_h, y_off, uv_off, uv_h, y;
    uint32_t buf_phys;

    p->lines_at_field = p->cvbs.lines_rendered;

    /* Pre-gate raw VSYNC period votes for PAL (20.00 ms) vs NTSC (16.68 ms) auto-switch */
    if (p->cvbs.locked && p->cvbs.raw_vs_period != 0U) {
        uint32_t period = p->cvbs.raw_vs_period;
        uint32_t pal = 7680000U / 50U;                    /* 153,600 samples */
        uint32_t ntsc = (7680U * 16683U) / 1000U;         /* 128,125 samples */
        if (period > pal - pal / 25U && period < pal + pal / 25U)
            p->votes_pal++;
        else if (period > ntsc - ntsc / 25U && period < ntsc + ntsc / 25U)
            p->votes_ntsc++;
        p->cvbs.raw_vs_period = 0U;
    }

    if (new_lines < (uint32_t)p->cvbs.active_lines / 2U)
        return;
    if (w <= 0 || h <= 0)
        return;

    back = rta7_choose_free_buf(p);
    if (back < 0) {
        p->busy_drops++;
        return;
    }

    copy_w = ((uint32_t)w < RTA7_NV12_WIDTH) ? (uint32_t)w : RTA7_NV12_WIDTH;
    copy_h = (((uint32_t)h < RTA7_NV12_MAX_HEIGHT) ? (uint32_t)h : RTA7_NV12_MAX_HEIGHT) & ~1U;
    y_off = ((RTA7_NV12_MAX_HEIGHT - copy_h) >> 1) & ~1U;
    uv_off = y_off >> 1;
    uv_h = copy_h >> 1;

    dst_y = p->nv12_base + (uint32_t)back * RTA7_NV12_BUF_BYTES;
    dst_uv = dst_y + RTA7_NV12_Y_BYTES;
    buf_phys = p->nv12_phys_base + (uint32_t)back * RTA7_NV12_BUF_BYTES;

    if (y_off > 0U) {
        rta7_fill_u8(dst_y, 0U, y_off * RTA7_NV12_STRIDE);
        rta7_fill_u8(dst_y + (y_off + copy_h) * RTA7_NV12_STRIDE, 0U,
                     (RTA7_NV12_MAX_HEIGHT - y_off - copy_h) * RTA7_NV12_STRIDE);
    }
    for (y = 0; y < copy_h; y++) {
        rta7_copy_u8(dst_y + (y + y_off) * RTA7_NV12_STRIDE,
                     luma + y * (uint32_t)w, copy_w);
    }

    if (p->cvbs.color_locked) {
        if (uv_off > 0U) {
            rta7_fill_u8(dst_uv, 128U, uv_off * RTA7_NV12_STRIDE);
            rta7_fill_u8(dst_uv + (uv_off + uv_h) * RTA7_NV12_STRIDE, 128U,
                         ((RTA7_NV12_MAX_HEIGHT >> 1) - uv_off - uv_h) * RTA7_NV12_STRIDE);
        }
        for (y = 0; y < uv_h; y++) {
            rta7_copy_u8(dst_uv + (y + uv_off) * RTA7_NV12_STRIDE,
                         p->cvbs.frame_uv + y * (uint32_t)w, copy_w & ~1U);
        }
        p->uv_neutral[back] = 0U;
    } else if (!p->uv_neutral[back]) {
        rta7_fill_u8(dst_uv, 128U, RTA7_NV12_UV_BYTES);
        p->uv_neutral[back] = 1U;
    }

    rta7_lcdc_frame_init_nv12(&p->desc[back], buf_phys, RTA7_NV12_WIDTH, RTA7_NV12_MAX_HEIGHT,
                              RTA7_NV12_STRIDE, RTA7_NV12_Y_BYTES, p->frames_pushed,
                              (uint32_t)back);
    __sync_synchronize();

    if (p->disp.push_nonblock) {
        int32_t rc;
        p->buf_in_flight[back] = 1U;
        rc = p->disp.push_nonblock(p->disp.plane_handle, &p->desc[back], p->disp.ctx);
        if (rc == 0) {
            p->frames_pushed++;
            p->front_idx = (uint32_t)back;
        } else {
            p->buf_in_flight[back] = 0U;
            p->push_errors++;
        }
    } else {
        p->frames_pushed++;
        p->front_idx = (uint32_t)back;
    }
}

static void rta7_full_restart_cvbs(rta7_full_pipeline_t *p, cvbs_standard_t std)
{
    int had_lv = p->cvbs.levels_valid;
    int32_t tip = p->cvbs.tip, blank = p->cvbs.blank;
    int32_t thr = p->cvbs.thr, hyst = p->cvbs.hyst;

    p->std = std;
    cvbs_decoder_init(&p->cvbs, 7680000, std, rta7_on_cvbs_field, p);
    cvbs_decoder_set_low_latency(&p->cvbs, 1, (cvbs_line_cb)0);
    if (had_lv) {
        p->cvbs.tip = tip;
        p->cvbs.blank = blank;
        p->cvbs.thr = thr;
        p->cvbs.hyst = hyst;
        p->cvbs.levels_valid = 1;
    }
    p->lines_at_field = 0U;
}

int rta7_full_init(rta7_full_pipeline_t *p, const int16_t *iq_ring,
                   uint8_t *nv12_base, uint32_t nv12_phys_base,
                   cvbs_standard_t initial_std, int invert,
                   const rta7_worker_ops_t *worker_ops,
                   const rta7_disp_ops_t *disp_ops)
{
    uint32_t i;
    if (!p || !nv12_base)
        return -1;

    rta7_fill_u8((uint8_t *)p, 0U, (uint32_t)sizeof(*p));
    rta7_worker_init(&p->fm, iq_ring, (void *)0, worker_ops, invert);
    p->nv12_base = nv12_base;
    p->nv12_phys_base = nv12_phys_base;
    if (disp_ops)
        p->disp = *disp_ops;

    for (i = 0; i < RTA7_DISP_NBUF; i++) {
        uint8_t *buf = nv12_base + i * RTA7_NV12_BUF_BYTES;
        rta7_fill_u8(buf, 0U, RTA7_NV12_Y_BYTES);
        rta7_fill_u8(buf + RTA7_NV12_Y_BYTES, 128U, RTA7_NV12_UV_BYTES);
        p->uv_neutral[i] = 1U;
        p->buf_in_flight[i] = 0U;
    }
    p->std = initial_std;
    if (cvbs_decoder_init(&p->cvbs, 7680000, initial_std, rta7_on_cvbs_field, p) != 0)
        return -1;
    cvbs_decoder_set_low_latency(&p->cvbs, 1, (cvbs_line_cb)0);
    return 0;
}

static void rta7_full_check_std_votes(rta7_full_pipeline_t *p)
{
    if (++p->vote_slots < 1000U)
        return;
    if ((p->std == CVBS_PAL && p->votes_ntsc > 10U && 2U * p->votes_ntsc > 3U * p->votes_pal) ||
        (p->std == CVBS_NTSC && p->votes_pal > 10U && 2U * p->votes_pal > 3U * p->votes_ntsc)) {
        rta7_full_restart_cvbs(p, (p->std == CVBS_PAL) ? CVBS_NTSC : CVBS_PAL);
        p->std_switches++;
    }
    p->votes_pal = 0U;
    p->votes_ntsc = 0U;
    p->vote_slots = 0U;
}

static uint32_t phase2_feed_gap(rta7_full_pipeline_t *p, uint32_t fill_slots)
{
    uint32_t i, s;
    for (i = 0; i < RTA7_FM_SLOT_SAMPLES; i++)
        p->fm_i16[i] = (int16_t)CVBS_GAP_SAMPLE;
    p->fm.bridge.fast_prev_valid = 0;
    for (s = 0; s < fill_slots; s++)
        cvbs_decoder_process(&p->cvbs, p->fm_i16, (int)RTA7_FM_SLOT_SAMPLES);
    p->fm.slots_gap += fill_slots;
    return fill_slots * RTA7_FM_SLOT_SAMPLES;
}

static uint32_t phase2_feed_slot(rta7_full_pipeline_t *p, uint32_t slot_idx, int prev_valid,
                                 uint32_t tail_blank)
{
    const int16_t *slot_ptr = rta7_slot_ptr(p->fm.iq_ring, slot_idx);
    uint32_t n_fm;

    if (!prev_valid)
        p->fm.bridge.fast_prev_valid = 0;
    if (p->fm.ops.dcache_inv)
        p->fm.ops.dcache_inv(slot_ptr, RTA7_IQ_SLOT_BYTES);

    n_fm = (uint32_t)r7_bridge_process_neon(&p->fm.bridge, slot_ptr, (int)RTA7_IQ_SLOT_SAMPLES,
                                            p->fm_i8, (int)tail_blank);
    rta7_unpack_i8_to_i16(p->fm_i8, p->fm_i16, n_fm);
    cvbs_decoder_process(&p->cvbs, p->fm_i16, (int)n_fm);
    p->fm.slots_pub++;
    rta7_full_check_std_votes(p);
    return n_fm;
}

static uint32_t phase2_emit_slot_cb(void *cb_ctx, uint32_t slot_idx, int prev_valid,
                                    uint32_t tail_blank)
{
    return phase2_feed_slot((rta7_full_pipeline_t *)cb_ctx, slot_idx, prev_valid, tail_blank);
}

static uint32_t phase2_emit_gap_cb(void *cb_ctx, uint32_t fill_slots)
{
    return phase2_feed_gap((rta7_full_pipeline_t *)cb_ctx, fill_slots);
}

uint32_t rta7_full_on_slot(rta7_full_pipeline_t *p, uint32_t slot_idx, int pre_pause)
{
    uint32_t fed = 0U;
    uint32_t now = p->fm.ops.now_us ? p->fm.ops.now_us(p->fm.ops.ctx) : 0U;
    uint32_t tail_blank = pre_pause ? RTA7_PAUSE_TAIL_BLANK : 0U;

    if (slot_idx >= RTA7_IQ_SLOTS)
        slot_idx %= RTA7_IQ_SLOTS;

    if (p->fm.synced && p->fm.ops.now_us) {
        uint32_t dt_us = now - p->fm.last_slot_us;
        uint32_t expected_idx = (p->fm.last_slot_idx + 1U) % RTA7_IQ_SLOTS;
        if (dt_us >= 1800U || slot_idx != expected_idx) {
            uint32_t fill = rta7_pause_fill_slots(dt_us);
            if (fill > 0U) {
                p->fm.pauses++;
                fed += phase2_feed_gap(p, fill);
            } else {
                p->fm.bridge.fast_prev_valid = 0;
            }
        }
    }

    fed += phase2_feed_slot(p, slot_idx, 1, tail_blank);
    p->fm.last_slot_us = now;
    p->fm.last_slot_idx = slot_idx;
    p->fm.synced = 1;
    return fed;
}

uint32_t rta7_full_poll_step(rta7_full_pipeline_t *p)
{
    if (!p)
        return 0U;
    return rta7_follower_step(&p->fm, phase2_emit_slot_cb, phase2_emit_gap_cb, p);
}
