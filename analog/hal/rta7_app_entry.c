/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rta7_app_entry.c: Freestanding top-level RTOS task entrypoint for Phase 1 & Phase 2 on `rta7`.
 *
 * Zero libc/libgcc/libm dependencies: 32-bit integer arithmetic only (including 64->32 CNTPCT
 * delta division so `__aeabi_uldivmod` is never referenced).
 */
#include "rta7_app_entry.h"
#include "video_ring.h"

static inline void app_zero(void *dst, uint32_t bytes)
{
    uint8_t *p = (uint8_t *)dst;
    uint32_t i;
    for (i = 0; i < bytes; i++)
        p[i] = 0U;
}

void rta7_sys_api_init_v0107(rta7_sys_api_t *api)
{
    if (!api)
        return;
    app_zero(api, (uint32_t)sizeof(*api));
    api->mmu_set_region = (int (*)(const rta7_mmu_region_t *))(uintptr_t)RTA7_FN_MMU_SET_REGION;
    api->dcache_inv_range =
        (void (*)(uintptr_t, uintptr_t, uint32_t))(uintptr_t)RTA7_FN_DCACHE_INV_RANGE;
    api->timer_get_cntfrq = (uint32_t (*)(void))(uintptr_t)RTA7_FN_TIMER_GET_CNTFRQ;
    api->timer_get_cntpct = (uint64_t (*)(void))(uintptr_t)RTA7_FN_TIMER_GET_CNTPCT;
    api->ose_delay = (void (*)(uint32_t))(uintptr_t)RTA7_FN_OSE_DELAY;
    api->disp_open = (int32_t (*)(void **))(uintptr_t)RTA7_FN_DISP_OPEN;
    api->disp_close = (int32_t (*)(void *))(uintptr_t)RTA7_FN_DISP_CLOSE;
    api->disp_request_plane =
        (int32_t (*)(void *, uint8_t, void **))(uintptr_t)RTA7_FN_DISP_REQUEST_PLANE;
    api->disp_free_plane = (int32_t (*)(void *))(uintptr_t)RTA7_FN_DISP_FREE_PLANE;
    api->disp_set_plane_src =
        (int32_t (*)(void *, const uint32_t *))(uintptr_t)RTA7_FN_DISP_SET_PLANE_SRC;
    api->disp_set_plane_blend =
        (int32_t (*)(void *, const rta7_plane_blend_t *))(uintptr_t)RTA7_FN_DISP_SET_PLANE_BLEND;
    api->disp_push_nonblock =
        (int32_t (*)(void *, rta7_lcdc_frame_t *))(uintptr_t)RTA7_FN_DISP_PUSH_NONBLOCK;
    api->disp_reg_pop_cb =
        (int32_t (*)(void *, rta7_plane_pop_cb_t, void *))(uintptr_t)RTA7_FN_DISP_REG_POP_CB;
}

void rta7_app_default_config(rta7_app_config_t *cfg, rta7_app_mode_t mode)
{
    static const uint8_t def_planes[6] = {6U, 7U, 4U, 3U, 2U, 1U};
    uint32_t i;
    if (!cfg)
        return;
    app_zero(cfg, (uint32_t)sizeof(*cfg));
    cfg->mode = mode;
    cfg->invert = 0;
    cfg->initial_std = CVBS_NTSC;
    cfg->iq_ring = (const int16_t *)(uintptr_t)RTA7_IQ_RING_PHYS;
    cfg->iq_mmu_base = RTA7_IQ_MMU_PAGE_BASE;
    cfg->iq_mmu_bytes = RTA7_IQ_MMU_PAGE_BYTES;
    cfg->ddr_base = (void *)(uintptr_t)RTA7_VIDEO_RING_PHYS;
    cfg->ddr_phys_base = RTA7_VIDEO_RING_PHYS;
    cfg->ctrl = (rta7_ctrl_hdr_t *)(uintptr_t)RTA7_CTRL_DEFAULT_PHYS;
    for (i = 0; i < 6U; i++)
        cfg->plane_candidates[i] = def_planes[i];
    cfg->plane_order = 5U;
    cfg->hoffset = (1440 - (int32_t)RTA7_NV12_WIDTH) / 2;
    cfg->voffset = 575 + (810 - (int32_t)RTA7_NV12_MAX_HEIGHT) / 2;
}

/*
 * Convert 64-bit ARMv7 CNTPCT ticks since `boot_pct` into wrapping 32-bit microseconds using
 * only 32-bit hardware UDIV (zero `__aeabi_uldivmod` dependency).
 *
 * At 52 MHz (`ticks_per_us = 52`), 2^32 ticks = 82.59 s; splitting `(hi, lo)` into chunks of
 * 2^32 ticks (`q32 = 2^32 / tpu`, `r32 = 2^32 % tpu`) preserves exact 32-bit wrap-around us.
 */
static uint32_t app_now_us(void *ctx)
{
    rta7_app_ctx_t *app = (rta7_app_ctx_t *)ctx;
    uint32_t tpu = app->ticks_per_us ? app->ticks_per_us : 26U;
    uint64_t dt = app->api.timer_get_cntpct ? (app->api.timer_get_cntpct() - app->boot_pct) : 0ULL;
    uint32_t lo = (uint32_t)dt;
    uint32_t hi = (uint32_t)(dt >> 32);

    if (hi == 0U)
        return lo / tpu;

    {
        uint32_t q_max = 0xFFFFFFFFU / tpu;
        uint32_t r_max = 0xFFFFFFFFU - q_max * tpu + 1U; /* 2^32 mod tpu (1..tpu) */
        uint32_t q32 = q_max + ((r_max == tpu) ? 1U : 0U);
        uint32_t r32 = (r_max == tpu) ? 0U : r_max;
        /* Reduce hi mod tpu so (hi_rem * r32) < 52 * 52 = 2,704 (never overflows 32 bits) */
        uint32_t hi_rem = hi % tpu;
        uint32_t extra_ticks = hi_rem * r32;
        uint32_t sum_lo = lo + extra_ticks;
        uint32_t carry = (sum_lo < lo) ? 1U : 0U;
        uint32_t us = hi * q32 + (hi / tpu) * r32 + (sum_lo / tpu);
        if (carry)
            us += q32 + (((sum_lo % tpu) + r32) / tpu);
        return us;
    }
}

static void app_dcache_inv(const void *addr, uint32_t len)
{
    /* Implemented via closure through g_active_api below? No globals: pass app via wrapper! */
    (void)addr;
    (void)len;
}

/*
 * Notice `dcache_inv` in `rta7_worker_ops_t` takes `(const void *addr, uint32_t len)`.
 * On real rta7 (`cp_RTOSa.bin` V01.07), `0x10155d18` is fixed in ROM; for host simulation we
 * store the active `rta7_app_ctx_t *` in a file-scope pointer (4 bytes in `.bss`, or even better:
 * call `api->dcache_inv_range` through a single pointer). Let's keep `.bss == 0` if possible, or
 * check: 4 bytes of `.bss` is completely fine in RWX RAM, OR we can add `void *ctx` / keep
 * `dcache_inv` clean. Let's check if `.bss` is allowed: yes, RWX heap has 5.5 MB, or we can keep
 * `g_rta7_active_app` initialized to non-zero or just `.bss`! Even cleaner: if `g_dcache_fn` is
 * set in `rta7_app_run`, `app_dcache_inv` calls it directly!
 */
static void (*g_rta7_dcache_inv_range)(uintptr_t start, uintptr_t end, uint32_t line_bytes);

static void app_dcache_inv_thunk(const void *addr, uint32_t len)
{
    if (g_rta7_dcache_inv_range && len > 0U) {
        uintptr_t s = (uintptr_t)addr & ~(uintptr_t)(RTA7_CACHE_LINE_BYTES - 1U);
        uintptr_t e = ((uintptr_t)addr + (uintptr_t)len + (RTA7_CACHE_LINE_BYTES - 1U)) &
                      ~(uintptr_t)(RTA7_CACHE_LINE_BYTES - 1U);
        g_rta7_dcache_inv_range(s, e, RTA7_CACHE_LINE_BYTES);
    }
}

static void app_yield_us(uint32_t us, void *ctx)
{
    rta7_app_ctx_t *app = (rta7_app_ctx_t *)ctx;
    /*
     * Cooperative RTOS coexistence:
     *   - OSE tick is 1,000 us (`0x10156520`). Whenever slack >= 1,150 us (e.g. during the
     *     ~3.85 ms radio pause, where 2..3 ms of slack exist), yield whole OSE ticks via
     *     `ose_delay(ticks)` (`0x10178260`), giving lower/equal-priority RTOS tasks CPU time
     *     while hardware IRQs (`ThreadLcdcIsr` prio 67, `Timer0_Int` prio 67) preempt freely
     *     at all times.
     *   - For sub-millisecond waits (< 1.15 ms), notify `on_idle_poll` (simulation hook) without
     *     oversleeping past the 1 ms IQ slot boundary.
     */
    if (us >= (RTA7_OSE_TICK_US + 150U) && app->api.ose_delay) {
        uint32_t ticks = (us - 150U) / RTA7_OSE_TICK_US;
        if (ticks > 0U) {
            app->api.ose_delay(ticks);
            app->ose_yields += ticks;
            if (app->api.on_idle_poll)
                app->api.on_idle_poll(ticks * RTA7_OSE_TICK_US, app->api.user);
            return;
        }
    }
    if (app->api.on_idle_poll)
        app->api.on_idle_poll(us, app->api.user);
}

static int32_t app_push_nonblock_thunk(void *plane_handle, rta7_lcdc_frame_t *frame, void *ctx)
{
    rta7_app_ctx_t *app = (rta7_app_ctx_t *)ctx;
    if (!app || !app->api.disp_push_nonblock)
        return RTA7_DISP_ERR_GENERIC;
    return app->api.disp_push_nonblock(plane_handle, frame);
}

static void app_ctrl_init(rta7_ctrl_hdr_t *c, rta7_app_mode_t mode)
{
    if (!c)
        return;
    c->magic = 0U;
    __sync_synchronize();
    app_zero((void *)c, (uint32_t)sizeof(*c));
    c->version = RTA7_CTRL_VERSION;
    c->mode = (uint32_t)mode;
    c->state = (uint32_t)RTA7_STATE_INIT;
    c->plane_id = 0xFFU;
    __sync_synchronize();
    c->magic = RTA7_CTRL_MAGIC;
    __sync_synchronize();
}

static int32_t app_phase2_open_display(rta7_app_ctx_t *app)
{
    uint32_t src_cfg[5] = {0U, 0U, 0U, 0U, 0U}; /* local DDR memory source, non-VDEC [C] */
    rta7_plane_blend_t blend;
    uint32_t i;
    int32_t rc;

    if (!app->api.disp_open || !app->api.disp_request_plane ||
        !app->api.disp_set_plane_blend || !app->api.disp_reg_pop_cb)
        return -10;

    app->disp_handle = (void *)0;
    rc = app->api.disp_open(&app->disp_handle);
    if (rc != 0 || !app->disp_handle)
        return (rc != 0) ? rc : -11;

    app->plane_handle = (void *)0;
    app->acquired_plane_id = 0xFFU;
    for (i = 0; i < 6U; i++) {
        uint8_t pid = app->cfg.plane_candidates[i];
        void *ph = (void *)0;
        if (pid == 0U)
            continue;
        if (app->api.disp_request_plane(app->disp_handle, pid, &ph) == 0 && ph) {
            app->plane_handle = ph;
            app->acquired_plane_id = pid;
            break;
        }
    }
    if (!app->plane_handle) {
        if (app->api.disp_close)
            app->api.disp_close(app->disp_handle);
        app->disp_handle = (void *)0;
        return -12;
    }

    if (app->api.disp_set_plane_src)
        (void)app->api.disp_set_plane_src(app->plane_handle, src_cfg);

    rc = app->api.disp_reg_pop_cb(app->plane_handle, rta7_full_on_plane_pop, &app->p2);
    if (rc != 0) {
        if (app->api.disp_free_plane)
            app->api.disp_free_plane(app->plane_handle);
        if (app->api.disp_close)
            app->api.disp_close(app->disp_handle);
        app->plane_handle = (void *)0;
        app->disp_handle = (void *)0;
        return rc;
    }

    app_zero(&blend, (uint32_t)sizeof(blend));
    blend.is_enable = 1U;
    blend.glb_alpha_val = 255U;
    blend.blending_alg = 1U;
    blend.order = app->cfg.plane_order ? app->cfg.plane_order : 5U;
    blend.glb_alpha_en = 0U;
    blend.hoffset = app->cfg.hoffset;
    blend.voffset = app->cfg.voffset;
    rc = app->api.disp_set_plane_blend(app->plane_handle, &blend);
    if (rc != 0) {
        if (app->api.disp_free_plane)
            app->api.disp_free_plane(app->plane_handle);
        if (app->api.disp_close)
            app->api.disp_close(app->disp_handle);
        app->plane_handle = (void *)0;
        app->disp_handle = (void *)0;
        return rc;
    }
    return 0;
}

static void app_phase2_close_display(rta7_app_ctx_t *app)
{
    if (app->plane_handle) {
        rta7_plane_blend_t off;
        app_zero(&off, (uint32_t)sizeof(off));
        off.is_enable = 0U;
        if (app->api.disp_set_plane_blend)
            (void)app->api.disp_set_plane_blend(app->plane_handle, &off);
        if (app->api.disp_free_plane)
            (void)app->api.disp_free_plane(app->plane_handle);
        app->plane_handle = (void *)0;
    }
    if (app->disp_handle) {
        if (app->api.disp_close)
            (void)app->api.disp_close(app->disp_handle);
        app->disp_handle = (void *)0;
    }
}

int32_t rta7_app_run(rta7_app_ctx_t *app, const rta7_app_config_t *cfg, const rta7_sys_api_t *api)
{
    rta7_ctrl_hdr_t *ctrl;
    rta7_worker_ops_t wops;
    uint32_t cntfrq;
    (void)app_dcache_inv;

    if (!app || !cfg || !api || !cfg->iq_ring || !cfg->ddr_base)
        return -1;

    app_zero(app, (uint32_t)sizeof(*app));
    app->cfg = *cfg;
    app->api = *api;
    ctrl = cfg->ctrl;
    app_ctrl_init(ctrl, cfg->mode);

    /* 1. Remap radio IQ SRAM (0xFAD76000..+368 KB) from Strongly-Ordered to Write-Back Cacheable */
    if (cfg->iq_mmu_base != 0U && cfg->iq_mmu_bytes != 0U && app->api.mmu_set_region) {
        rta7_mmu_region_t reg;
        int mrc;
        reg.type = RTA7_MMU_TYPE_PAGE_4K;
        reg.va = cfg->iq_mmu_base;
        reg.pa = cfg->iq_mmu_base;
        reg.size = cfg->iq_mmu_bytes;
        reg.executable = 0U; /* XN = 1 */
        reg.cacheable = 1U;  /* Normal Write-Back Cacheable (~390 MB/s reads) */
        reg.writable = 1U;
        mrc = app->api.mmu_set_region(&reg);
        if (mrc != 0) {
            if (ctrl) {
                ctrl->err_code = mrc;
                ctrl->state = (uint32_t)RTA7_STATE_ERROR;
            }
            return (int32_t)mrc;
        }
    }

    /* 2. Calibrate ARMv7 Generic Timer (CP15 c14 CNTFRQ = 52 MHz / div) */
    cntfrq = app->api.timer_get_cntfrq ? app->api.timer_get_cntfrq() : 26000000U;
    app->ticks_per_us = (cntfrq >= 1000000U) ? (cntfrq / 1000000U) : 26U;
    app->boot_pct = app->api.timer_get_cntpct ? app->api.timer_get_cntpct() : 0ULL;
    if (ctrl) {
        ctrl->cntfrq_hz = cntfrq;
        ctrl->ticks_per_us = app->ticks_per_us;
    }

    g_rta7_dcache_inv_range = app->api.dcache_inv_range;
    wops.dcache_inv = app->api.dcache_inv_range ? app_dcache_inv_thunk : (void (*)(const void *, uint32_t))0;
    wops.now_us = app_now_us;
    wops.yield_us = app_yield_us;
    wops.ctx = app;

    /* 3. Initialize selected pipeline mode */
    if (cfg->mode == RTA7_MODE_PHASE1_VRING) {
        vring_producer_init(cfg->ddr_base, 7680000U, 0, cfg->invert);
        rta7_worker_init(&app->p2.fm, cfg->iq_ring, cfg->ddr_base, &wops, cfg->invert);
    } else if (cfg->mode == RTA7_MODE_PHASE2_LCDC) {
        rta7_disp_ops_t dops;
        int32_t rc = app_phase2_open_display(app);
        if (rc != 0) {
            if (ctrl) {
                ctrl->err_code = rc;
                ctrl->state = (uint32_t)RTA7_STATE_ERROR;
            }
            return rc;
        }
        if (ctrl)
            ctrl->plane_id = app->acquired_plane_id;
        dops.push_nonblock = app_push_nonblock_thunk;
        dops.plane_handle = app->plane_handle;
        dops.ctx = app;
        if (rta7_full_init(&app->p2, cfg->iq_ring, (uint8_t *)cfg->ddr_base, cfg->ddr_phys_base,
                           cfg->initial_std, cfg->invert, &wops, &dops) != 0) {
            app_phase2_close_display(app);
            if (ctrl) {
                ctrl->err_code = -13;
                ctrl->state = (uint32_t)RTA7_STATE_ERROR;
            }
            return -13;
        }
    } else {
        if (ctrl) {
            ctrl->err_code = -2;
            ctrl->state = (uint32_t)RTA7_STATE_ERROR;
        }
        return -2;
    }

    if (ctrl) {
        ctrl->state = (uint32_t)RTA7_STATE_RUNNING;
        __sync_synchronize();
    }

    /* 4. Cooperative real-time polling loop */
    for (;;) {
        uint32_t t0, produced;
        if (ctrl && ctrl->stop_req != 0U)
            break;
        if (cfg->mode == RTA7_MODE_PHASE1_VRING) {
            video_ring_hdr_t *vh = (video_ring_hdr_t *)cfg->ddr_base;
            if (vh->stop_req != 0U)
                break;
        }

        t0 = app_now_us(app);
        if (cfg->mode == RTA7_MODE_PHASE1_VRING)
            produced = rta7_worker_poll_step(&app->p2.fm);
        else
            produced = rta7_full_poll_step(&app->p2);

        if (ctrl) {
            ctrl->heartbeat++;
            ctrl->ose_yields = app->ose_yields;
            if (produced > 0U) {
                uint32_t dt = app_now_us(app) - t0;
                ctrl->work_us_last = dt;
                if (dt > ctrl->work_us_max)
                    ctrl->work_us_max = dt;
                ctrl->slots_pub = app->p2.fm.slots_pub;
                ctrl->slots_gap = app->p2.fm.slots_gap;
                ctrl->pauses = app->p2.fm.pauses;
                if (cfg->mode == RTA7_MODE_PHASE2_LCDC) {
                    ctrl->frames_pushed = app->p2.frames_pushed;
                    ctrl->frames_returned = app->p2.frames_returned;
                    ctrl->busy_drops = app->p2.busy_drops;
                    ctrl->push_errors = app->p2.push_errors;
                    ctrl->cvbs_locked = (uint32_t)app->p2.cvbs.locked;
                    ctrl->color_locked = (uint32_t)app->p2.cvbs.color_locked;
                    ctrl->active_std = (uint32_t)app->p2.std;
                }
            }
        }
    }

    /* 5. Clean teardown: release plane / mark ring stopped */
    if (ctrl) {
        ctrl->state = (uint32_t)RTA7_STATE_STOPPING;
        __sync_synchronize();
    }
    if (cfg->mode == RTA7_MODE_PHASE1_VRING) {
        video_ring_hdr_t *vh = (video_ring_hdr_t *)cfg->ddr_base;
        vh->state = 2U;
        __sync_synchronize();
    } else {
        app_phase2_close_display(app);
    }
    if (ctrl) {
        ctrl->state = (uint32_t)RTA7_STATE_STOPPED;
        __sync_synchronize();
    }
    return 0;
}
