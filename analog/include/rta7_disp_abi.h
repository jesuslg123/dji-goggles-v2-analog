/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rta7_disp_abi.h: Decoded bare-metal ABI of the DJI Goggles V2 secondary Cortex-A7 RTOS
 * (`cp_RTOSa.bin`, DIY mode V01.07, SHA-256 81b1ef3bc182b098..., VMA 0x10020000).
 *
 * Every function address and struct offset below is confirmed [C] by static disassembly of:
 *   - MMU & cache primitives: 0x10155ce4..0x10155ec8, 0x1017f468
 *   - ARMv7 Generic Timer (CP15 c14): 0x101560e8 (CNTFRQ), 0x10156130 (CNTPCT)
 *   - OSE RTOS delay & thread primitives: 0x10177dc4, 0x10178260, 0x1017a290
 *   - DUSS / LCDC display layer (`p1_srv_disp.c` + `p1_srv_videoOut.c`):
 *       0x1013d6b0 (open), 0x1013d7e0 (close), 0x1013cfb0 (request_plane),
 *       0x1013cff0 (free_plane), 0x1013d01c (set_plane_src), 0x1013d118 (set_plane_blending),
 *       0x1013d2c0 (push_frame), 0x1013d2f4 (push_frame_nonblock),
 *       0x1013d328 (register_plane_pop_cb), 0x1014fcd4..0x10151758 (112-byte NV12 descriptor).
 *
 * Pure C99 / freestanding header: safe to include on bare-metal rta7 and in host tests.
 */
#ifndef RTA7_DISP_ABI_H
#define RTA7_DISP_ABI_H

#include <stdint.h>

/* ---- Confirmed [C] cp_RTOSa.bin V01.07 code addresses ---- */
#define RTA7_FN_DCACHE_CLEAN_INV_RANGE  0x10155ce4U /* void (uintptr_t start, uintptr_t end, uint32_t line) */
#define RTA7_FN_DCACHE_INV_RANGE        0x10155d18U /* void (uintptr_t start, uintptr_t end, uint32_t line) */
#define RTA7_FN_TLB_INV_ALL             0x10155df0U /* void (void) */
#define RTA7_FN_ICACHE_INV_ALL          0x10155ec8U /* void (void) */
#define RTA7_FN_MMU_SET_REGION          0x1017f468U /* int  (const rta7_mmu_region_t *desc) */

#define RTA7_FN_TIMER_GET_CNTFRQ        0x101560e8U /* uint32_t (void) -> MRC p15,0,r0,c14,c0,0 */
#define RTA7_FN_TIMER_GET_CNTPCT        0x10156130U /* uint64_t (void) -> MRRC p15,0,r0,r1,c14 */
#define RTA7_FN_OSE_DELAY               0x10178260U /* void (uint32_t ticks) */

#define RTA7_FN_DISP_OPEN               0x1013d6b0U /* int32_t (void **out_disp) */
#define RTA7_FN_DISP_CLOSE              0x1013d7e0U /* int32_t (void *disp) */
#define RTA7_FN_DISP_REQUEST_PLANE      0x1013cfb0U /* int32_t (void *disp, uint8_t plane_id, void **out_plane) */
#define RTA7_FN_DISP_FREE_PLANE         0x1013cff0U /* int32_t (void *plane_handle) */
#define RTA7_FN_DISP_SET_PLANE_SRC      0x1013d01cU /* int32_t (void *plane_handle, const uint32_t src_cfg[5]) */
#define RTA7_FN_DISP_SET_PLANE_BLEND    0x1013d118U /* int32_t (void *plane_handle, const rta7_plane_blend_t *b) */
#define RTA7_FN_DISP_PUSH_FRAME         0x1013d2c0U /* int32_t (void *plane_handle, rta7_lcdc_frame_t *frame) */
#define RTA7_FN_DISP_PUSH_NONBLOCK      0x1013d2f4U /* int32_t (void *plane_handle, rta7_lcdc_frame_t *frame) */
#define RTA7_FN_DISP_REG_POP_CB         0x1013d328U /* int32_t (void *plane_handle, rta7_plane_pop_cb_t cb, void *ctx) */

#define RTA7_CACHE_LINE_BYTES           64U
#define RTA7_DISP_ERR_GENERIC           (-1001)     /* mvn r0, #1000 */

/* ---- MMU region descriptor for mmu_set_region (0x1017f468, ldm r0, {r1,r2,r3,r5,r8,r9,fp}) ---- */
#define RTA7_MMU_TYPE_SECTION_1M        2U
#define RTA7_MMU_TYPE_PAGE_4K           3U

typedef struct {
    uint32_t type;       /* +0x00: 2 = 1 MB L1 section, 3 = 4 KB L2 page */
    uint32_t va;         /* +0x04: virtual start address (va == pa on rta7) */
    uint32_t pa;         /* +0x08: physical start address */
    uint32_t size;       /* +0x0C: byte length (e.g. 92 * 4096 = 376,832 B for IQ ring) */
    uint32_t executable; /* +0x10: 0 -> XN=1 (non-executable), !=0 -> XN=0 */
    uint32_t cacheable;  /* +0x14: 1 -> Normal Write-Back Cacheable, 0 -> Non-Cacheable */
    uint32_t writable;   /* +0x18: 1 -> RW, 0 -> Read-Only */
} rta7_mmu_region_t;

/* ---- Plane blending config (20 bytes, passed to 0x1013d118 -> disp_lcdc_set_plane_prop #2) ---- */
typedef struct {
    uint32_t is_enable;     /* +0x00: 1 = plane visible, 0 = disabled */
    uint32_t glb_alpha_val; /* +0x04: global alpha (0..255) */
    uint8_t  blending_alg;  /* +0x08: 1 = standard alpha/layer blend */
    uint8_t  order;         /* +0x09: Z-order (e.g. 5, or below Linux OSD planes) */
    uint8_t  glb_alpha_en;  /* +0x0A: 0 = opaque */
    uint8_t  pad0;          /* +0x0B */
    int32_t  hoffset;       /* +0x0C: horizontal offset on 1440-wide panel ((1440 - 720)/2 = 360) */
    int32_t  voffset;       /* +0x10: vertical offset (e.g. 575 + (810 - h)/2 on V2) */
} rta7_plane_blend_t;

/*
 * Native 112-byte (0x70) LCDC frame descriptor consumed by `disp_lcdc_push_frame[_nonblock]`
 * (`0x100a5cb4` / `0x100a5dc0`) and returned asynchronously via `rta7_plane_pop_cb_t`.
 *
 * Confirmed [C] field offsets from `p1_srv_videoOut.c` (`0x1014fcd4..0x1014fe4c` and
 * `0x10150384..0x101503f0`) + `p1_srv_disp.c` (`0x1014553c..0x101455c4`):
 *   +0x00: pixel_format   (0 = NV12 / YUV8_SP420 in native LCDC enum; `0x1014fdc8`: `& 7`)
 *   +0x04: total_bytes    (`w * h * 3 / 2` for NV12)
 *   +0x08: phys_addr      (physical / DMA base address of Y plane in Non-Secure DDR)
 *   +0x0C: virt_addr      (same as phys_addr on rta7 identity map)
 *   +0x10: width          (active pixel width, e.g. 720)
 *   +0x14: height         (active pixel height, e.g. 480 NTSC / 576 PAL)
 *   +0x18: timestamp_us   (64-bit presentation timestamp, 0 for immediate live push)
 *   +0x20: plane_count    (2 for NV12: Y plane + interleaved UV plane)
 *   +0x24: y_stride       (bytes per Y row, 128-aligned -> 768)
 *   +0x28: y_offset       (0)
 *   +0x2C: y_height       (height)
 *   +0x30: y_reserved     (0)
 *   +0x34: uv_stride      (bytes per UV row, 768)
 *   +0x38: uv_offset      (byte offset from phys_addr to UV plane = y_stride * buf_h)
 *   +0x3C: uv_height      (height / 2)
 *   +0x40..0x63:          plane[2..3] / crop reserved (zero)
 *   +0x64: mem_type       (uint8_t, set to 2 in `0x1014fd9c`)
 *   +0x68: priv           (caller context / buffer slot pointer for pop callback)
 *   +0x6C: frame_id       (monotonic sequence / slot index)
 */
#define RTA7_LCDC_PIXFMT_NV12  0U
#define RTA7_NV12_WIDTH        720U
#define RTA7_NV12_MAX_HEIGHT   576U
#define RTA7_NV12_STRIDE       768U /* 128-byte aligned for Pigeon LCDC AXI burst */
#define RTA7_NV12_Y_BYTES      (RTA7_NV12_STRIDE * RTA7_NV12_MAX_HEIGHT)         /* 442,368 B */
#define RTA7_NV12_UV_BYTES     (RTA7_NV12_STRIDE * (RTA7_NV12_MAX_HEIGHT / 2U))  /* 221,184 B */
#define RTA7_NV12_BUF_BYTES    (RTA7_NV12_Y_BYTES + RTA7_NV12_UV_BYTES)          /* 663,552 B */

typedef struct {
    uint32_t pixel_format;  /* +0x00 */
    uint32_t total_bytes;   /* +0x04 */
    uint32_t phys_addr;     /* +0x08 */
    uint32_t virt_addr;     /* +0x0C */
    uint32_t width;         /* +0x10 */
    uint32_t height;        /* +0x14 */
    uint64_t timestamp_us;  /* +0x18 */
    uint32_t plane_count;   /* +0x20 */
    uint32_t y_stride;      /* +0x24 */
    uint32_t y_offset;      /* +0x28 */
    uint32_t y_height;      /* +0x2C */
    uint32_t y_pad;         /* +0x30 */
    uint32_t uv_stride;     /* +0x34 */
    uint32_t uv_offset;     /* +0x38 */
    uint32_t uv_height;     /* +0x3C */
    uint32_t reserved[9];   /* +0x40..0x63 */
    uint8_t  mem_type;      /* +0x64 */
    uint8_t  pad_65[3];     /* +0x65..0x67 */
    uint32_t priv_addr;     /* +0x68: 32-bit caller pointer / buffer slot tag on rta7 */
    uint32_t frame_id;      /* +0x6C */
} rta7_lcdc_frame_t;

/* Pop callback signature confirmed at 0x10145104 & 0x1014fe70: void cb(rta7_lcdc_frame_t *f, void *ctx) */
typedef void (*rta7_plane_pop_cb_t)(rta7_lcdc_frame_t *frame, void *ctx);

/* Populate a 112-byte NV12 LCDC frame descriptor for an identity-mapped DDR buffer. */
static inline void rta7_lcdc_frame_init_nv12(rta7_lcdc_frame_t *f, uint32_t phys_addr,
                                             uint32_t width, uint32_t height, uint32_t stride,
                                             uint32_t uv_offset, uint32_t frame_id,
                                             uint32_t priv_addr)
{
    uint32_t i;
    uint8_t *raw = (uint8_t *)f;
    for (i = 0; i < (uint32_t)sizeof(*f); i++)
        raw[i] = 0;
    f->pixel_format = RTA7_LCDC_PIXFMT_NV12;
    f->total_bytes = stride * height + stride * (height >> 1);
    f->phys_addr = phys_addr;
    f->virt_addr = phys_addr;
    f->width = width;
    f->height = height;
    f->timestamp_us = 0ULL;
    f->plane_count = 2U;
    f->y_stride = stride;
    f->y_offset = 0U;
    f->y_height = height;
    f->uv_stride = stride;
    f->uv_offset = uv_offset;
    f->uv_height = height >> 1;
    f->mem_type = 2U;
    f->priv_addr = priv_addr;
    f->frame_id = frame_id;
}

#endif /* RTA7_DISP_ABI_H */
