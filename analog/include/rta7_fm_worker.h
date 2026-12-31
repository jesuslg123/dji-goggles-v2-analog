/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rta7_fm_worker.h: Freestanding 3x1 ms radio IQ ring follower + FM demodulator + optional
 * Phase 2 direct-to-LCDC CVBS pipeline for `rta7` (the secondary ARMv7-A Cortex-A7 + NEON core
 * running cp_RTOSa.bin).
 *
 * Zero libc/libgcc/libm/OS dependencies: platform hooks (D-cache invalidate, time_us, yield_us,
 * and optional non-blocking LCDC push) are passed via ops structs so the exact same code runs
 * bare-metal on rta7 and in the host test bench.
 */
#ifndef RTA7_FM_WORKER_H
#define RTA7_FM_WORKER_H

#include <stdint.h>

#include "cvbs_decoder.h"
#include "r7_fm_bridge.h"
#include "rta7_disp_abi.h"

#define RTA7_IQ_SLOTS          3U
#define RTA7_IQ_SLOT_SAMPLES   30720U                     /* 1.000 ms @ 30.72 Msps */
#define RTA7_IQ_SLOT_BYTES     (RTA7_IQ_SLOT_SAMPLES * 4U) /* 122,880 B */
#define RTA7_FM_SLOT_SAMPLES   (RTA7_IQ_SLOT_SAMPLES / 4U) /* 7,680 int8 @ 7.68 Msps */
#define RTA7_PAUSE_TAIL_BLANK  (RTA7_FM_SLOT_SAMPLES / 5U) /* 200 us pre-pause stale IQ */
#define RTA7_MAX_FILL_SLOTS    16U

/* Slot-edge follower timing thresholds (microseconds, matching analog_dma.ko [C]). */
#define RTA7_HEAD_WORDS        8U        /* 32-byte cache-line prefix polled per slot */
#define RTA7_EDGE_LEAD_US      850U      /* yield until ~150 us before next 1 ms slot edge */
#define RTA7_PAUSE_DETECT_US   1300U     /* no edge by 1.3 ms -> radio entered ~3 ms capture pause */
#define RTA7_PAUSE_WAKE_US     3850U     /* sleep through most of the ~3 ms radio pause */
#define RTA7_GAP_RESYNC_US     18000U    /* no edge for 18 ms -> resync slot follower */

/* Confirmed [C] cp_RTOSa.bin V01.07 addresses for bare-metal rta7 wiring. */
#define RTA7_CP_DCACHE_INV_RANGE_ADDR   RTA7_FN_DCACHE_INV_RANGE
#define RTA7_CP_DCACHE_CLEAN_INV_ADDR   RTA7_FN_DCACHE_CLEAN_INV_RANGE
#define RTA7_CP_MMU_SET_REGION_ADDR     RTA7_FN_MMU_SET_REGION
#define RTA7_CP_OSE_DELAY_ADDR          RTA7_FN_OSE_DELAY
#define RTA7_IQ_RING_PHYS               0xFAD76780U
#define RTA7_VIDEO_RING_PHYS            0x0B6E0000U

typedef struct {
    /* Optional: invalidate D-cache over [addr, addr + len) before reading a radio slot / head. */
    void (*dcache_inv)(const void *addr, uint32_t len);
    /* Monotonic microsecond clock (e.g. ARMv7 CNTPCT / (CNTFRQ / 1e6)). */
    uint32_t (*now_us)(void *ctx);
    /* Cooperative RTOS yield for `us` microseconds (e.g. ose_delay(1) when us >= 1000). */
    void (*yield_us)(uint32_t us, void *ctx);
    void *ctx;
} rta7_worker_ops_t;

typedef struct {
    const int16_t *iq_ring;       /* 3 x 30,720 complex int16 pairs (368,640 B) */
    void *video_ring;             /* shared video_ring_t in Non-Secure DDR (0x0B6E0000), or NULL */
    rta7_worker_ops_t ops;
    r7_fm_bridge_t bridge;
    uint32_t last_slot_us;
    uint32_t last_slot_idx;
    int synced;
    /* Autonomous 3-slot DMA edge follower state */
    uint32_t saved_heads[RTA7_IQ_SLOTS][RTA7_HEAD_WORDS];
    uint32_t grid_us;
    uint32_t last_edge_us;
    uint32_t active_slot;
    int follower_locked;
    int follower_in_pause;
    int follower_prev_valid;
    /* Counters */
    uint32_t slots_pub;
    uint32_t slots_gap;
    uint32_t pauses;
    uint32_t sync_resets;
} rta7_fm_worker_t;

void rta7_worker_init(rta7_fm_worker_t *w, const int16_t *iq_ring, void *video_ring,
                      const rta7_worker_ops_t *ops, int invert);

/*
 * Process one newly completed 1 ms radio slot `slot_idx` (0..2) into `w->video_ring` (Phase 1).
 */
uint32_t rta7_worker_on_slot(rta7_fm_worker_t *w, uint32_t slot_idx, int pre_pause);

/*
 * Non-blocking / cooperative single step of the autonomous 3-slot IQ ring follower (Phase 1):
 *   - Snapshots 32-byte slot heads (invalidating D-cache over 32 B first).
 *   - Yields via `ops.yield_us` when >150 us away from the next 1 ms DMA edge or during a
 *     detected ~3 ms radio capture pause, keeping higher-priority LCDC/radio IRQs unhindered.
 *   - Publishes completed slots and exact gap filler slots to `w->video_ring`.
 * Returns number of FM samples pushed to `video_ring` on this step (0 if yielded/waiting).
 */
uint32_t rta7_worker_poll_step(rta7_fm_worker_t *w);

/*
 * ---- Phase 2: Full freestanding pipeline on rta7 (IQ -> FM NEON -> CVBS NEON -> NV12 -> LCDC) ----
 *
 * Manages a 3-buffer lock-free NV12 pool in Non-Secure DDR (`0x0B6DA000` window: 3 x 663,552 B =
 * 1.90 MB, fitting comfortably inside the 5 MB window) with asynchronous LCDC pop-callback return
 * tracking (`disp_lcdc_plane_pop_cb_register` + `disp_lcdc_push_frame_nonblock`), automatic
 * PAL/NTSC switching, and zero Linux involvement on the video path.
 */
#define RTA7_DISP_NBUF 3U

typedef struct {
    int32_t (*push_nonblock)(void *plane_handle, rta7_lcdc_frame_t *frame, void *ctx);
    void *plane_handle;
    void *ctx;
} rta7_disp_ops_t;

typedef struct {
    rta7_fm_worker_t fm;
    cvbs_decoder_t cvbs;
    cvbs_standard_t std;
    rta7_disp_ops_t disp;
    uint8_t *nv12_base;                         /* contiguous 3 * RTA7_NV12_BUF_BYTES in DDR */
    uint32_t nv12_phys_base;                    /* physical address of nv12_base */
    rta7_lcdc_frame_t desc[RTA7_DISP_NBUF];     /* 112-byte native LCDC descriptors */
    volatile uint8_t buf_in_flight[RTA7_DISP_NBUF]; /* 1 while owned by LCDC, cleared by pop_cb */
    uint8_t uv_neutral[RTA7_DISP_NBUF];
    uint32_t front_idx;
    uint32_t lines_at_field;
    uint32_t votes_pal;
    uint32_t votes_ntsc;
    uint32_t vote_slots;
    /* Scratch buffers for direct FM -> CVBS feed (no shared ring needed in Phase 2) */
    int8_t fm_i8[RTA7_FM_SLOT_SAMPLES];
    int16_t fm_i16[RTA7_FM_SLOT_SAMPLES];
    /* Telemetry */
    uint32_t frames_pushed;
    uint32_t frames_returned;
    uint32_t push_errors;
    uint32_t busy_drops;
    uint32_t std_switches;
} rta7_full_pipeline_t;

int rta7_full_init(rta7_full_pipeline_t *p, const int16_t *iq_ring,
                   uint8_t *nv12_base, uint32_t nv12_phys_base,
                   cvbs_standard_t initial_std, int invert,
                   const rta7_worker_ops_t *worker_ops,
                   const rta7_disp_ops_t *disp_ops);

/*
 * Feed one completed 1 ms radio slot directly through NEON FM -> NEON CVBS -> NV12 -> LCDC
 * (inserting exact gap-filler samples if a ~3 ms radio pause preceded this slot).
 * Returns total FM samples fed into CVBS.
 */
uint32_t rta7_full_on_slot(rta7_full_pipeline_t *p, uint32_t slot_idx, int pre_pause);

/*
 * Cooperative single step of the autonomous Phase 2 follower + full CVBS/LCDC pipeline.
 */
uint32_t rta7_full_poll_step(rta7_full_pipeline_t *p);

/*
 * Asynchronous buffer-release callback matching `disp_lcdc_plane_pop_cb_register` (`0x1013d328`):
 * pass `p` as `ctx` when registering on `rta7`.
 */
void rta7_full_on_plane_pop(rta7_lcdc_frame_t *frame, void *ctx);

#endif /* RTA7_FM_WORKER_H */
