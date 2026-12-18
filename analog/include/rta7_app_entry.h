/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rta7_app_entry.h: Freestanding top-level RTOS task entrypoint (`rta7_app_run`) and shared
 * control/telemetry header (`rta7_ctrl_hdr_t`) for running Phase 1 or Phase 2 on `rta7`.
 *
 * All bare-metal `cp_RTOSa.bin` (V01.07) calls (MMU remap of IQ SRAM, D-cache invalidation,
 * ARMv7 Generic Timer CNTPCT/CNTFRQ, cooperative `ose_delay`, and DUSS/LCDC plane lifecycle)
 * go through `rta7_sys_api_t`:
 *   - On real `rta7`, `rta7_sys_api_init_v0107()` populates the exact V01.07 function pointers.
 *   - On the host test bench, mock callbacks exercise the entire boot, remap, plane acquisition,
 *     streaming, telemetry, and clean shutdown path without touching hardware.
 *
 * Non-Secure DDR static window layout (`0x0B6E0000..0x0BBDA000`, 5,096 KB static;
 * `0x0B6DA000..0x0B6DD000` is live in runtime [C, hardware]):
 *   - Phase 1 (`RTA7_MODE_PHASE1_VRING`):
 *       0x0B6E0000 .. +0x400FFF (4,100 KB): `video_ring_t` (header + 4 MB int8 FM ring)
 *       0x0BAE2000 .. +0x000FFF (    4 KB): `rta7_ctrl_hdr_t`
 *   - Phase 2 (`RTA7_MODE_PHASE2_LCDC`):
 *       0x0B6E0000 .. +0x1E5FFF (1,944 KB): 3 x 663,552 B 768x576 NV12 LCDC frame buffers
 *       0x0BAE2000 .. +0x000FFF (    4 KB): `rta7_ctrl_hdr_t`
 */
#ifndef RTA7_APP_ENTRY_H
#define RTA7_APP_ENTRY_H

#include <stdint.h>

#include "rta7_disp_abi.h"
#include "rta7_fm_worker.h"

#define RTA7_CTRL_MAGIC        0x52544137U /* "RTA7" */
#define RTA7_CTRL_VERSION      1U
#define RTA7_CTRL_DEFAULT_PHYS 0x0BAE2000U /* 4 KB-aligned above video_ring_t (0x0B6E0000..0x0BAE0FFF) */

/* IQ ring L2 page-aligned remap window covering 0xFAD76780 + 368,640 B (0xFAD76000..0xFADD2000). */
#define RTA7_IQ_MMU_PAGE_BASE  0xFAD76000U
#define RTA7_IQ_MMU_PAGE_BYTES (92U * 4096U) /* 376,832 B (92 x 4 KB L2 pages) */

/* OSE scheduler tick duration confirmed [C] at 0x101564e8..0x10156534 (`movw r3, #1000` us). */
#define RTA7_OSE_TICK_US       1000U

typedef enum {
    RTA7_MODE_PHASE1_VRING = 1, /* IQ -> NEON FM -> video_ring_t -> Linux CVBS + OSD */
    RTA7_MODE_PHASE2_LCDC  = 2  /* IQ -> NEON FM -> NEON CVBS -> NV12 -> LCDC direct */
} rta7_app_mode_t;

typedef enum {
    RTA7_STATE_IDLE     = 0,
    RTA7_STATE_INIT     = 1,
    RTA7_STATE_RUNNING  = 2,
    RTA7_STATE_STOPPING = 3,
    RTA7_STATE_STOPPED  = 4,
    RTA7_STATE_ERROR    = 5
} rta7_app_state_t;

/* Shared control & telemetry page in Non-Cacheable Non-Secure DDR (`0x0BAE2000`). */
typedef struct {
    volatile uint32_t magic;           /* RTA7_CTRL_MAGIC once initialized */
    volatile uint32_t version;         /* RTA7_CTRL_VERSION */
    volatile uint32_t mode;            /* rta7_app_mode_t */
    volatile uint32_t state;           /* rta7_app_state_t */
    volatile int32_t  err_code;        /* 0 = OK, negative on MMU/display/init error */
    volatile uint32_t stop_req;        /* set to 1 by Linux to request clean exit & plane release */
    volatile uint32_t cntfrq_hz;       /* measured ARMv7 CNTFRQ (e.g. 52,000,000 or 26,000,000) */
    volatile uint32_t ticks_per_us;    /* CNTFRQ / 1,000,000 */
    volatile uint32_t plane_id;        /* acquired LCDC plane ID in Phase 2 (0xFF in Phase 1) */
    volatile uint32_t heartbeat;       /* incremented every poll step */
    volatile uint32_t slots_pub;       /* 1 ms IQ slots demodulated */
    volatile uint32_t slots_gap;       /* 1 ms gap slots inserted across 3 ms radio pauses */
    volatile uint32_t pauses;          /* radio pauses bridged */
    volatile uint32_t frames_pushed;   /* NV12 fields accepted by LCDC (Phase 2) */
    volatile uint32_t frames_returned; /* NV12 buffers returned by LCDC pop_cb (Phase 2) */
    volatile uint32_t busy_drops;      /* fields skipped when all 3 NV12 buffers were in flight */
    volatile uint32_t push_errors;     /* non-zero push_frame_nonblock returns */
    volatile uint32_t cvbs_locked;     /* 1 when HSYNC flywheel is locked (Phase 2) */
    volatile uint32_t color_locked;    /* 1 when colourburst PLL is locked (Phase 2) */
    volatile uint32_t active_std;      /* 0 = PAL, 1 = NTSC (Phase 2) */
    volatile uint32_t ose_yields;      /* cooperative ose_delay(>=1 tick) calls */
    volatile uint32_t work_us_last;    /* active CPU microseconds spent in last active slot */
    volatile uint32_t work_us_max;     /* peak active CPU microseconds in one slot step */
} rta7_ctrl_hdr_t;

/* Table of bare-metal cp_RTOSa.bin primitives (injectable for host simulation). */
typedef struct {
    int      (*mmu_set_region)(const rta7_mmu_region_t *desc);
    void     (*dcache_inv_range)(uintptr_t start, uintptr_t end, uint32_t line_bytes);
    uint32_t (*timer_get_cntfrq)(void);
    uint64_t (*timer_get_cntpct)(void);
    void     (*ose_delay)(uint32_t ticks);
    int32_t  (*disp_open)(void **out_disp);
    int32_t  (*disp_close)(void *disp);
    int32_t  (*disp_request_plane)(void *disp, uint8_t plane_id, void **out_plane);
    int32_t  (*disp_free_plane)(void *plane_handle);
    int32_t  (*disp_set_plane_src)(void *plane_handle, const uint32_t src_cfg[5]);
    int32_t  (*disp_set_plane_blend)(void *plane_handle, const rta7_plane_blend_t *blend);
    int32_t  (*disp_push_nonblock)(void *plane_handle, rta7_lcdc_frame_t *frame);
    int32_t  (*disp_reg_pop_cb)(void *plane_handle, rta7_plane_pop_cb_t cb, void *ctx);
    /* Optional hook run on every yield/idle poll (used by host tests to advance simulated time). */
    void     (*on_idle_poll)(uint32_t hint_us, void *user);
    void    *user;
} rta7_sys_api_t;

typedef struct {
    rta7_app_mode_t mode;
    int invert;
    cvbs_standard_t initial_std;
    const int16_t *iq_ring;       /* 0xFAD76780 on rta7 */
    uint32_t iq_mmu_base;         /* 0xFAD76000 on rta7 (0 to skip MMU remap) */
    uint32_t iq_mmu_bytes;        /* 92 * 4096 on rta7 */
    void *ddr_base;               /* 0x0B6E0000 on rta7 (video_ring in P1, 3xNV12 pool in P2) */
    uint32_t ddr_phys_base;       /* 0x0B6E0000 on rta7 */
    rta7_ctrl_hdr_t *ctrl;        /* 0x0BAE2000 on rta7 */
    uint8_t plane_candidates[6];  /* candidate LCDC plane IDs to try in Phase 2 (e.g. 6,7,4,3,2,1) */
    uint8_t plane_order;          /* Z-order (default 5) */
    int32_t hoffset;              /* (1440 - 720)/2 = 360 */
    int32_t voffset;              /* 575 + (810 - 576)/2 = 692 on V2 */
} rta7_app_config_t;

/* Runtime state (caller allocates in rta7 free RWX heap 0x10e35ae0..0x113b5000, ~60 KB). */
typedef struct {
    rta7_sys_api_t api;
    rta7_app_config_t cfg;
    uint32_t ticks_per_us;
    uint64_t boot_pct;
    uint32_t ose_yields;
    void *disp_handle;
    void *plane_handle;
    uint8_t acquired_plane_id;
    /* Pipeline union: Phase 1 uses p2.fm directly, Phase 2 uses full p2 */
    rta7_full_pipeline_t p2;
} rta7_app_ctx_t;

/* Populate `api` with the confirmed [C] cp_RTOSa.bin V01.07 bare-metal function addresses. */
void rta7_sys_api_init_v0107(rta7_sys_api_t *api);

/* Populate `cfg` with default Goggles V2 addresses (`0xFAD76780`, `0x0B6E0000`, `0x0BAE2000`). */
void rta7_app_default_config(rta7_app_config_t *cfg, rta7_app_mode_t mode);

/*
 * Run the complete rta7 task lifecycle until `ctrl->stop_req != 0` (or `vring->stop_req != 0` in
 * Phase 1):
 *   1. Remaps IQ SRAM pages `0xFAD76000..+368 KB` from Strongly-Ordered to Write-Back Cacheable.
 *   2. Calibrates microsecond clock from ARMv7 `CNTFRQ` (`52 MHz / div`).
 *   3. Initializes Phase 1 (`video_ring_t`) or Phase 2 (opens display, acquires plane, sets
 *      local non-VDEC source & blending, registers `rta7_full_on_plane_pop`).
 *   4. Runs cooperative follower loop (`ose_delay` when >=1 ms slack, sub-ms poll near edges),
 *      updating `rta7_ctrl_hdr_t` telemetry.
 *   5. On `stop_req`: disables blending, releases plane & display handle, marks `RTA7_STATE_STOPPED`.
 * Returns 0 on clean stop, negative error code on init failure.
 */
int32_t rta7_app_run(rta7_app_ctx_t *app, const rta7_app_config_t *cfg, const rta7_sys_api_t *api);

#endif /* RTA7_APP_ENTRY_H */
