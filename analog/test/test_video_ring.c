/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_video_ring.c: Real-time producer/consumer test for the Phase 4 bridge:
 *   30.72 Msps IQ (NTSC 240p, +2 MHz offset) -> r7_fm_bridge -> video_ring (7.68 MB/s int8)
 *   -> Linux consumer -> cvbs_decoder (7.68 Msps, low_latency=1).
 */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cvbs_decoder.h"
#include "gen_signal.h"
#include "r7_fm_bridge.h"
#include "rta7_app_entry.h"
#include "rta7_fm_worker.h"
#include "video_ring.h"

static uint8_t g_ring_mem[VRING_TOTAL_BYTES];
static r7_fm_bridge_t g_bridge;
static cvbs_decoder_t g_cvbs;
static volatile int g_prod_done = 0;

struct cap_state {
    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    int w, h, count;
};
static struct cap_state g_cap;

static void on_field(const uint8_t *luma, int w, int h, void *user)
{
    struct cap_state *c = (struct cap_state *)user;
    memcpy(c->frame, luma, (size_t)w * (size_t)h);
    c->w = w;
    c->h = h;
    c->count++;
}

static void *producer_thread(void *arg)
{
    static int16_t iq[2 * R7_BRIDGE_BLOCK_MAX];
    gen_t g;
    long total = (long)(30.72e6 * 0.14); /* ~8.4 NTSC fields */
    long done = 0;
    (void)arg;

    gen_init(&g, 30.72e6);
    g.snr_db = 22.0;
    g.offset_hz = 2.0e6;
    g.ntsc = 1;
    g.progressive = 1;

    while (done < total) {
        int n = R7_BRIDGE_BLOCK_MAX;
        gen_iq(&g, iq, n);
        r7_bridge_process_to_ring(&g_bridge, iq, n, g_ring_mem);
        done += n;
    }
    g_prod_done = 1;
    return NULL;
}

static uint32_t g_sim_inv_calls;
static uint32_t g_sim_head_inv_calls;
static uint32_t g_sim_yield_us;

static void sim_dcache_inv(const void *addr, uint32_t len)
{
    (void)addr;
    if (len == RTA7_IQ_SLOT_BYTES)
        g_sim_inv_calls++;
    else if (len == RTA7_HEAD_WORDS * 4U)
        g_sim_head_inv_calls++;
}

static uint32_t sim_now_us(void *ctx)
{
    return *(const uint32_t *)ctx;
}

static void sim_yield_us(uint32_t us, void *ctx)
{
    (void)ctx;
    g_sim_yield_us += us;
}

typedef struct {
    rta7_full_pipeline_t *pipe;
    rta7_lcdc_frame_t *on_screen;
} sim_lcdc_t;

static int32_t sim_push_nonblock(void *plane_handle, rta7_lcdc_frame_t *frame, void *ctx)
{
    sim_lcdc_t *lcdc = (sim_lcdc_t *)ctx;
    (void)plane_handle;
    if (!frame || frame->pixel_format != RTA7_LCDC_PIXFMT_NV12 || frame->plane_count != 2U ||
        frame->y_stride != RTA7_NV12_STRIDE || frame->uv_offset != RTA7_NV12_Y_BYTES)
        return RTA7_DISP_ERR_GENERIC;
    /* Realistic VSYNC scanout ownership: release previous scanout buffer when new one latches */
    if (lcdc->on_screen && lcdc->on_screen != frame)
        rta7_full_on_plane_pop(lcdc->on_screen, lcdc->pipe);
    lcdc->on_screen = frame;
    return 0;
}

/* Mock cp_RTOSa.bin (V01.07) system environment for testing `rta7_app_run` end to end. */
typedef struct {
    int16_t *iq_ring;
    const int16_t (*pre_slots)[RTA7_IQ_SLOT_SAMPLES * 2];
    rta7_ctrl_hdr_t *ctrl;
    uint64_t cntpct;
    int last_dma_ms;
    uint32_t cur_dma_slot;
    uint32_t mmu_calls;
    uint32_t inv_range_calls;
    uint32_t ose_delay_ticks;
    uint32_t disp_opens;
    uint32_t disp_closes;
    uint32_t plane_frees;
    uint32_t blend_enables;
    uint32_t blend_disables;
    rta7_plane_pop_cb_t pop_cb;
    void *pop_ctx;
    rta7_lcdc_frame_t *on_screen;
} mock_rtos_t;

static mock_rtos_t g_mock_rtos;

static int mock_mmu_set_region(const rta7_mmu_region_t *d)
{
    if (!d || d->type != RTA7_MMU_TYPE_PAGE_4K || d->cacheable != 1U || d->executable != 0U)
        return -1;
    g_mock_rtos.mmu_calls++;
    return 0;
}

static void mock_dcache_inv_range(uintptr_t s, uintptr_t e, uint32_t line)
{
    if (e > s && line == RTA7_CACHE_LINE_BYTES)
        g_mock_rtos.inv_range_calls++;
}

static uint32_t mock_get_cntfrq(void) { return 26000000U; /* 52 MHz / 2 */ }
static uint64_t mock_get_cntpct(void) { return g_mock_rtos.cntpct; }

static void mock_advance_us(uint32_t step_us)
{
    uint32_t target_us = (uint32_t)(g_mock_rtos.cntpct / 26ULL) + step_us;
    while ((uint32_t)(g_mock_rtos.cntpct / 26ULL) < target_us) {
        uint32_t next_us = (uint32_t)(g_mock_rtos.cntpct / 26ULL) + 100U;
        int ms;
        if (next_us > target_us)
            next_us = target_us;
        g_mock_rtos.cntpct = (uint64_t)next_us * 26ULL;
        ms = (int)(next_us / 1000U);
        if (ms != g_mock_rtos.last_dma_ms) {
            g_mock_rtos.last_dma_ms = ms;
            if (ms < 142) {
                if ((ms % 20) < 17) {
                    memcpy(g_mock_rtos.iq_ring +
                               g_mock_rtos.cur_dma_slot * RTA7_IQ_SLOT_SAMPLES * 2U,
                           g_mock_rtos.pre_slots[ms], RTA7_IQ_SLOT_BYTES);
                    g_mock_rtos.cur_dma_slot = (g_mock_rtos.cur_dma_slot + 1U) % RTA7_IQ_SLOTS;
                }
            } else if (g_mock_rtos.ctrl) {
                g_mock_rtos.ctrl->stop_req = 1U;
            }
        }
    }
}

static void mock_ose_delay(uint32_t ticks)
{
    g_mock_rtos.ose_delay_ticks += ticks;
}

static void mock_on_idle_poll(uint32_t hint_us, void *user)
{
    uint32_t step = (hint_us >= 1000U) ? hint_us : 100U;
    (void)user;
    mock_advance_us(step);
}

static int32_t mock_disp_open(void **out_disp)
{
    g_mock_rtos.disp_opens++;
    *out_disp = (void *)(uintptr_t)0x104D0000U;
    return 0;
}

static int32_t mock_disp_close(void *disp)
{
    if (disp != (void *)(uintptr_t)0x104D0000U)
        return RTA7_DISP_ERR_GENERIC;
    g_mock_rtos.disp_closes++;
    return 0;
}

static int32_t mock_disp_req_plane(void *disp, uint8_t pid, void **out_plane)
{
    if (!disp || pid != 7U) /* simulate plane 6 busy, plane 7 free */
        return RTA7_DISP_ERR_GENERIC;
    *out_plane = (void *)(uintptr_t)0x104E0007U;
    return 0;
}

static int32_t mock_disp_free_plane(void *ph)
{
    if (ph != (void *)(uintptr_t)0x104E0007U)
        return RTA7_DISP_ERR_GENERIC;
    g_mock_rtos.plane_frees++;
    return 0;
}

static int32_t mock_disp_set_src(void *ph, const uint32_t cfg[5])
{
    (void)ph;
    return (cfg[0] == 0U) ? 0 : RTA7_DISP_ERR_GENERIC;
}

static int32_t mock_disp_set_blend(void *ph, const rta7_plane_blend_t *b)
{
    (void)ph;
    if (b->is_enable)
        g_mock_rtos.blend_enables++;
    else
        g_mock_rtos.blend_disables++;
    return 0;
}

static int32_t mock_disp_reg_pop(void *ph, rta7_plane_pop_cb_t cb, void *ctx)
{
    (void)ph;
    g_mock_rtos.pop_cb = cb;
    g_mock_rtos.pop_ctx = ctx;
    return 0;
}

static int32_t mock_disp_push_nb(void *ph, rta7_lcdc_frame_t *f)
{
    if (ph != (void *)(uintptr_t)0x104E0007U || !f)
        return RTA7_DISP_ERR_GENERIC;
    if (g_mock_rtos.on_screen && g_mock_rtos.on_screen != f && g_mock_rtos.pop_cb)
        g_mock_rtos.pop_cb(g_mock_rtos.on_screen, g_mock_rtos.pop_ctx);
    g_mock_rtos.on_screen = f;
    return 0;
}

int main(void)
{
    pthread_t th;
    video_ring_consumer_t cons;
    static int16_t vid[2048];
    int failures = 0;
    double se = 0.0, psnr = 0.0;
    long n_pix = 0;
    int x, y;

    memset(g_ring_mem, 0, sizeof(g_ring_mem));
    memset(&g_cap, 0, sizeof(g_cap));

    vring_producer_init(g_ring_mem, 7680000u, -2000000, 0);
    r7_bridge_init(&g_bridge, 30720000, -2000000, 0);

    if (vring_consumer_attach(&cons, g_ring_mem) != 0) {
        fprintf(stderr, "FAIL: vring_consumer_attach\n");
        return 1;
    }
    if (cvbs_decoder_init(&g_cvbs, 7680000, CVBS_NTSC, on_field, &g_cap) != 0) {
        fprintf(stderr, "FAIL: cvbs_decoder_init(7.68 MHz)\n");
        return 1;
    }
    cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

    if (pthread_create(&th, NULL, producer_thread, NULL) != 0) {
        fprintf(stderr, "FAIL: pthread_create\n");
        return 1;
    }

    for (;;) {
        uint32_t got = vring_consumer_pull_i16(&cons, vid, 2048);
        if (got > 0) {
            cvbs_decoder_process(&g_cvbs, vid, (int)got);
        } else if (g_prod_done) {
            break;
        } else {
            usleep(100);
        }
    }
    pthread_join(th, NULL);

    for (y = 0; y < g_cap.h; y += 2) {
        for (x = 0; x < g_cap.w; x++) {
            double ref = 255.0 * gen_shown((double)x / g_cap.w, (double)y / g_cap.h, g_cap.h);
            double e = g_cap.frame[y * g_cap.w + x] - ref;
            se += e * e;
            n_pix++;
        }
    }
    if (n_pix > 0 && se > 0.0)
        psnr = 10.0 * log10(255.0 * 255.0 / (se / (double)n_pix));

    printf("video_ring (7.68 MB/s int8): fields=%d progressive=%d overruns=%u heartbeat=%u PSNR=%.1f dB\n",
           g_cap.count, g_cvbs.progressive, cons.overruns, cons.hdr->heartbeat, psnr);

    if (cons.overruns != 0) {
        fprintf(stderr, "FAIL: expected 0 overruns, got %u\n", cons.overruns);
        failures++;
    }
    if (g_cap.count < 6) {
        fprintf(stderr, "FAIL: expected >=6 fields, got %d\n", g_cap.count);
        failures++;
    }
    if (g_cvbs.progressive != 1) {
        fprintf(stderr, "FAIL: expected progressive=1\n");
        failures++;
    }
    if (psnr < 25.0) {
        fprintf(stderr, "FAIL: PSNR %.1f dB < 25.0 dB\n", psnr);
        failures++;
    }

    /* Second pass: fast single-pass rta7 SIMD bridge (0 MHz LO) with 3 ms radio pauses every 20 ms */
    {
        static int16_t iq_slot[2 * 30720];
        gen_t g;
        int ms;

        memset(g_ring_mem, 0, sizeof(g_ring_mem));
        memset(&g_cap, 0, sizeof(g_cap));
        vring_producer_init(g_ring_mem, 7680000u, 0, 0);
        r7_bridge_init(&g_bridge, 30720000, 0, 0);
        vring_consumer_attach(&cons, g_ring_mem);
        cvbs_decoder_init(&g_cvbs, 7680000, CVBS_NTSC, on_field, &g_cap);
        cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

        gen_init(&g, 30.72e6);
        g.snr_db = 22.0;
        g.offset_hz = 0.0;
        g.ntsc = 1;
        g.progressive = 1;

        for (ms = 0; ms < 140; ms++) {
            gen_iq(&g, iq_slot, 30720);
            if ((ms % 20) >= 17) {
                /* 3 ms radio pause: push time-continuous gap filler (7,680 samples/ms) */
                r7_bridge_push_gap_to_ring(&g_bridge, 7680u, g_ring_mem);
            } else {
                int tb = ((ms % 20) == 16) ? 1536 : 0; /* blank 200 us tail before pause */
                r7_bridge_process_fast_to_ring(&g_bridge, iq_slot, 30720, g_ring_mem, tb);
            }
            for (;;) {
                uint32_t got = vring_consumer_pull_i16(&cons, vid, 2048);
                if (got == 0)
                    break;
                cvbs_decoder_process(&g_cvbs, vid, (int)got);
            }
        }

        se = 0.0;
        n_pix = 0;
        for (y = 0; y < g_cap.h; y += 2) {
            for (x = 0; x < g_cap.w; x++) {
                double ref = 255.0 * gen_shown((double)x / g_cap.w, (double)y / g_cap.h, g_cap.h);
                double e = g_cap.frame[y * g_cap.w + x] - ref;
                se += e * e;
                n_pix++;
            }
        }
        psnr = (n_pix > 0 && se > 0.0) ? 10.0 * log10(255.0 * 255.0 / (se / (double)n_pix)) : 0.0;
        printf("video_ring_fast (rta7 SIMD + 3ms pauses): fields=%d losses=%u overruns=%u PSNR=%.1f dB\n",
               g_cap.count, g_cvbs.lock_losses, cons.overruns, psnr);
        if (cons.overruns != 0 || g_cap.count < 6 || g_cvbs.lock_losses != 0 || psnr < 22.0) {
            fprintf(stderr, "FAIL: fast rta7 bridge test failed\n");
            failures++;
        }
    }

    /* End-to-end test of freestanding rta7_fm_worker over a 3x1 ms IQ ring + 3 ms radio pauses */
    {
        static int16_t iq_ring3[RTA7_IQ_SLOTS * RTA7_IQ_SLOT_SAMPLES * 2];
        static rta7_fm_worker_t worker;
        uint32_t sim_us = 0;
        rta7_worker_ops_t ops;
        gen_t g;
        int ms;

        memset(g_ring_mem, 0, sizeof(g_ring_mem));
        memset(&g_cap, 0, sizeof(g_cap));
        g_sim_inv_calls = 0;
        vring_producer_init(g_ring_mem, 7680000u, 0, 0);
        memset(&ops, 0, sizeof(ops));
        ops.dcache_inv = sim_dcache_inv;
        ops.now_us = sim_now_us;
        ops.ctx = &sim_us;
        rta7_worker_init(&worker, iq_ring3, g_ring_mem, &ops, 0);
        vring_consumer_attach(&cons, g_ring_mem);
        cvbs_decoder_init(&g_cvbs, 7680000, CVBS_NTSC, on_field, &g_cap);
        cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

        gen_init(&g, 30.72e6);
        g.snr_db = 22.0;
        g.offset_hz = 0.0;
        g.ntsc = 1;
        g.progressive = 1;

        for (ms = 0; ms < 140; ms++) {
            uint32_t slot_idx = (uint32_t)ms % RTA7_IQ_SLOTS;
            int16_t *dst = iq_ring3 + (slot_idx * RTA7_IQ_SLOT_SAMPLES * 2U);
            gen_iq(&g, dst, (int)RTA7_IQ_SLOT_SAMPLES);
            sim_us = (uint32_t)ms * 1000U;
            if ((ms % 20) >= 17)
                continue; /* radio paused for 3 ms; worker bridges automatically on resume */
            rta7_worker_on_slot(&worker, slot_idx, ((ms % 20) == 16));
            for (;;) {
                uint32_t got = vring_consumer_pull_i16(&cons, vid, 2048);
                if (got == 0)
                    break;
                cvbs_decoder_process(&g_cvbs, vid, (int)got);
            }
        }

        se = 0.0;
        n_pix = 0;
        for (y = 0; y < g_cap.h; y += 2) {
            for (x = 0; x < g_cap.w; x++) {
                double ref = 255.0 * gen_shown((double)x / g_cap.w, (double)y / g_cap.h, g_cap.h);
                double e = g_cap.frame[y * g_cap.w + x] - ref;
                se += e * e;
                n_pix++;
            }
        }
        psnr = (n_pix > 0 && se > 0.0) ? 10.0 * log10(255.0 * 255.0 / (se / (double)n_pix)) : 0.0;
        printf("rta7_fm_worker (3x1ms ring + auto 3ms pauses): pub=%u gap=%u pauses=%u inv=%u fields=%d losses=%u PSNR=%.1f dB\n",
               worker.slots_pub, worker.slots_gap, worker.pauses, g_sim_inv_calls,
               g_cap.count, g_cvbs.lock_losses, psnr);
        if (worker.pauses != 6 || worker.slots_gap != 18 || g_sim_inv_calls != worker.slots_pub ||
            cons.overruns != 0 || g_cap.count < 6 || g_cvbs.lock_losses != 0 || psnr < 22.0) {
            fprintf(stderr, "FAIL: rta7_fm_worker end-to-end test failed\n");
            failures++;
        }
    }

    /* Phase 1 autonomous 3-slot follower (`rta7_worker_poll_step`) + Phase 2 full LCDC pipeline */
    {
        static int16_t iq_ring3[RTA7_IQ_SLOTS * RTA7_IQ_SLOT_SAMPLES * 2];
        static int16_t pre_slots[160][RTA7_IQ_SLOT_SAMPLES * 2];
        static rta7_fm_worker_t p1_worker;
        static rta7_full_pipeline_t p2_pipe;
        static uint8_t nv12_pool[RTA7_DISP_NBUF * RTA7_NV12_BUF_BYTES];
        uint32_t sim_us = 0;
        int last_dma_ms = -1;
        uint32_t cur_dma_slot = 0;
        rta7_worker_ops_t ops;
        rta7_disp_ops_t dops;
        sim_lcdc_t lcdc;
        gen_t g;
        uint32_t t_us;

        if (sizeof(rta7_lcdc_frame_t) != 112U) {
            fprintf(stderr, "FAIL: sizeof(rta7_lcdc_frame_t)=%zu != 112\n",
                    sizeof(rta7_lcdc_frame_t));
            failures++;
        }

        gen_init(&g, 30.72e6);
        g.snr_db = 24.0;
        g.offset_hz = 0.0;
        g.ntsc = 1;
        g.progressive = 1;
        for (last_dma_ms = 0; last_dma_ms < 145; last_dma_ms++)
            gen_iq(&g, pre_slots[last_dma_ms], (int)RTA7_IQ_SLOT_SAMPLES);

        /* --- Subtest A: Phase 1 autonomous follower (`rta7_worker_poll_step`) --- */
        memset(iq_ring3, 0, sizeof(iq_ring3));
        memset(g_ring_mem, 0, sizeof(g_ring_mem));
        memset(&g_cap, 0, sizeof(g_cap));
        g_sim_inv_calls = g_sim_head_inv_calls = g_sim_yield_us = 0;
        vring_producer_init(g_ring_mem, 7680000u, 0, 0);
        memset(&ops, 0, sizeof(ops));
        ops.dcache_inv = sim_dcache_inv;
        ops.now_us = sim_now_us;
        ops.yield_us = sim_yield_us;
        ops.ctx = &sim_us;
        rta7_worker_init(&p1_worker, iq_ring3, g_ring_mem, &ops, 0);
        vring_consumer_attach(&cons, g_ring_mem);
        cvbs_decoder_init(&g_cvbs, 7680000, CVBS_NTSC, on_field, &g_cap);
        cvbs_decoder_set_low_latency(&g_cvbs, 1, NULL);

        last_dma_ms = -1;
        cur_dma_slot = 0;
        for (t_us = 0; t_us < 142000U; t_us += 100U) {
            int ms = (int)(t_us / 1000U);
            sim_us = t_us;
            if (ms != last_dma_ms && ms < 142) {
                last_dma_ms = ms;
                if ((ms % 20) < 17) {
                    memcpy(iq_ring3 + cur_dma_slot * RTA7_IQ_SLOT_SAMPLES * 2U, pre_slots[ms],
                           RTA7_IQ_SLOT_BYTES);
                    cur_dma_slot = (cur_dma_slot + 1U) % RTA7_IQ_SLOTS;
                }
            }
            if (rta7_worker_poll_step(&p1_worker) > 0U) {
                for (;;) {
                    uint32_t got = vring_consumer_pull_i16(&cons, vid, 2048);
                    if (got == 0)
                        break;
                    cvbs_decoder_process(&g_cvbs, vid, (int)got);
                }
            }
        }
        printf("rta7_follower_p1: pub=%u gap=%u pauses=%u head_inv=%u yield_ms=%u fields=%d losses=%u\n",
               p1_worker.slots_pub, p1_worker.slots_gap, p1_worker.pauses, g_sim_head_inv_calls,
               g_sim_yield_us / 1000U, g_cap.count, g_cvbs.lock_losses);
        if (p1_worker.slots_pub < 110U || p1_worker.pauses < 5U || g_cap.count < 6 ||
            g_cvbs.lock_losses != 0U || g_sim_yield_us < 50000U) {
            fprintf(stderr, "FAIL: Phase 1 autonomous follower failed\n");
            failures++;
        }

        /* --- Subtest B: Phase 2 full freestanding pipeline (`rta7_full_poll_step` -> LCDC NV12) --- */
        memset(iq_ring3, 0, sizeof(iq_ring3));
        memset(nv12_pool, 0, sizeof(nv12_pool));
        g_sim_inv_calls = g_sim_head_inv_calls = g_sim_yield_us = 0;
        lcdc.pipe = &p2_pipe;
        lcdc.on_screen = NULL;
        dops.push_nonblock = sim_push_nonblock;
        dops.plane_handle = (void *)(uintptr_t)0x104E0000U;
        dops.ctx = &lcdc;

        if (rta7_full_init(&p2_pipe, iq_ring3, nv12_pool, RTA7_VIDEO_RING_PHYS, CVBS_NTSC, 0, &ops, &dops) != 0) {
            fprintf(stderr, "FAIL: rta7_full_init\n");
            failures++;
        }

        last_dma_ms = -1;
        cur_dma_slot = 0;
        for (t_us = 0; t_us < 142000U; t_us += 100U) {
            int ms = (int)(t_us / 1000U);
            sim_us = t_us;
            if (ms != last_dma_ms && ms < 142) {
                last_dma_ms = ms;
                if ((ms % 20) < 17) {
                    memcpy(iq_ring3 + cur_dma_slot * RTA7_IQ_SLOT_SAMPLES * 2U, pre_slots[ms],
                           RTA7_IQ_SLOT_BYTES);
                    cur_dma_slot = (cur_dma_slot + 1U) % RTA7_IQ_SLOTS;
                }
            }
            (void)rta7_full_poll_step(&p2_pipe);
        }

        se = 0.0;
        n_pix = 0;
        if (lcdc.on_screen) {
            uint32_t slot_off = lcdc.on_screen->phys_addr - RTA7_VIDEO_RING_PHYS;
            const uint8_t *y_plane = nv12_pool + slot_off;
            int y_off = (RTA7_NV12_MAX_HEIGHT - 480) / 2;
            for (y = 0; y < 480; y += 2) {
                for (x = 0; x < 720; x++) {
                    double ref = 255.0 * gen_picture((double)x / 720.0, (double)y / 480.0);
                    double e = y_plane[(size_t)(y + y_off) * RTA7_NV12_STRIDE + (size_t)x] - ref;
                    se += e * e;
                    n_pix++;
                }
            }
        }
        psnr = (n_pix > 0 && se > 0.0) ? 10.0 * log10(255.0 * 255.0 / (se / (double)n_pix)) : 0.0;
        printf("rta7_full_p2 (IQ -> FM -> CVBS -> NV12 LCDC): pushed=%u returned=%u drops=%u errs=%u PSNR=%.1f dB\n",
               p2_pipe.frames_pushed, p2_pipe.frames_returned, p2_pipe.busy_drops,
               p2_pipe.push_errors, psnr);
        if (p2_pipe.frames_pushed < 6U || p2_pipe.frames_returned + 1U != p2_pipe.frames_pushed ||
            p2_pipe.busy_drops != 0U || p2_pipe.push_errors != 0U || psnr < 22.0) {
            fprintf(stderr, "FAIL: Phase 2 full rta7 LCDC pipeline failed\n");
            failures++;
        }

        /* --- Subtest C: Top-level `rta7_app_run` lifecycle (MMU remap + CNTPCT + OSE + LCDC) --- */
        {
            static rta7_app_ctx_t app_ctx;
            static rta7_ctrl_hdr_t ctrl_hdr;
            rta7_app_config_t acfg;
            rta7_sys_api_t sapi;
            int32_t arc;

            memset(iq_ring3, 0, sizeof(iq_ring3));
            memset(nv12_pool, 0, sizeof(nv12_pool));
            memset(&ctrl_hdr, 0, sizeof(ctrl_hdr));
            memset(&g_mock_rtos, 0, sizeof(g_mock_rtos));
            g_mock_rtos.iq_ring = iq_ring3;
            g_mock_rtos.pre_slots = (const int16_t (*)[RTA7_IQ_SLOT_SAMPLES * 2])pre_slots;
            g_mock_rtos.ctrl = &ctrl_hdr;
            g_mock_rtos.last_dma_ms = -1;

            rta7_app_default_config(&acfg, RTA7_MODE_PHASE2_LCDC);
            acfg.iq_ring = iq_ring3;
            acfg.ddr_base = nv12_pool;
            acfg.ddr_phys_base = RTA7_VIDEO_RING_PHYS;
            acfg.ctrl = &ctrl_hdr;

            memset(&sapi, 0, sizeof(sapi));
            sapi.mmu_set_region = mock_mmu_set_region;
            sapi.dcache_inv_range = mock_dcache_inv_range;
            sapi.timer_get_cntfrq = mock_get_cntfrq;
            sapi.timer_get_cntpct = mock_get_cntpct;
            sapi.ose_delay = mock_ose_delay;
            sapi.disp_open = mock_disp_open;
            sapi.disp_close = mock_disp_close;
            sapi.disp_request_plane = mock_disp_req_plane;
            sapi.disp_free_plane = mock_disp_free_plane;
            sapi.disp_set_plane_src = mock_disp_set_src;
            sapi.disp_set_plane_blend = mock_disp_set_blend;
            sapi.disp_push_nonblock = mock_disp_push_nb;
            sapi.disp_reg_pop_cb = mock_disp_reg_pop;
            sapi.on_idle_poll = mock_on_idle_poll;

            arc = rta7_app_run(&app_ctx, &acfg, &sapi);
            printf("rta7_app_run (P2 lifecycle): rc=%d state=%u plane=%u mmu=%u ose_ticks=%u "
                   "pushed=%u ret=%u teardown=%u/%u/%u\n",
                   (int)arc, ctrl_hdr.state, ctrl_hdr.plane_id, g_mock_rtos.mmu_calls,
                   g_mock_rtos.ose_delay_ticks, ctrl_hdr.frames_pushed, ctrl_hdr.frames_returned,
                   g_mock_rtos.blend_disables, g_mock_rtos.plane_frees, g_mock_rtos.disp_closes);
            if (arc != 0 || ctrl_hdr.magic != RTA7_CTRL_MAGIC ||
                ctrl_hdr.state != RTA7_STATE_STOPPED || ctrl_hdr.plane_id != 7U ||
                ctrl_hdr.ticks_per_us != 26U || g_mock_rtos.mmu_calls != 1U ||
                g_mock_rtos.ose_delay_ticks < 10U || ctrl_hdr.frames_pushed < 6U ||
                g_mock_rtos.blend_enables != 1U || g_mock_rtos.blend_disables != 1U ||
                g_mock_rtos.plane_frees != 1U || g_mock_rtos.disp_closes != 1U) {
                fprintf(stderr, "FAIL: rta7_app_run Phase 2 lifecycle test failed\n");
                failures++;
            }
        }
    }

    if (failures == 0) {
        printf("video_ring ok\n");
        return 0;
    }
    return 1;
}
