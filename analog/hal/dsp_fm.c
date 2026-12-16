/* SPDX-License-Identifier: GPL-2.0-only */
#include "dsp_fm.h"
#include "video_ring.h"
#define FM_NEON_ENTER() ((void)0)
#define FM_NEON_EXIT() ((void)0)
#include "fm_slot.h"

int dsp_fm_init(dsp_fm_t *d, void *ring, size_t bytes)
{
    if (!d || !ring || ((uintptr_t)ring & 3U) || bytes < VRING_TOTAL_BYTES)
        return -1;
    d->ring = ring;
    d->reset = 1;
    vring_producer_init(ring, FM_SLOT_SAMPLES * 1000U, 0, 0);
    return 0;
}

static int stopped(dsp_fm_t *d)
{
    video_ring_hdr_t *h = d->ring;
    if (h->state == 2)
        return 1;
    if (!h->stop_req)
        return 0;
    VRING_BARRIER();
    h->state = 2;
    return 1;
}

int dsp_fm_process(dsp_fm_t *d, const uint32_t *iq, int before_pause)
{
    uint32_t i;
    if (stopped(d))
        return 1;
    fm_slot_demod(iq, d->video, &d->demod, d->reset, before_pause ? FM_PAUSE_TAIL_BLANK : 0U);
    d->reset = before_pause;
    for (i = 0; i < FM_SLOT_SAMPLES; i++) {
        int v = d->video[i];
        /* Round to the viewer's 256-unit grid. Only gaps may encode -128. */
        int q = (v + 32768 + 128) / 256 - 128;
        d->packed[i] = (int8_t)(v == FM_GAP_SAMPLE ? -128 : q);
    }
    vring_producer_push(d->ring, d->packed, FM_SLOT_SAMPLES);
    return 0;
}

int dsp_fm_resume(dsp_fm_t *d, uint32_t edge_interval_ns)
{
    uint32_t i, fill = fm_pause_fill_slots(edge_interval_ns);
    d->reset = 1;
    if (stopped(d))
        return 1;
    if (fill) {
        for (i = 0; i < FM_SLOT_SAMPLES; i++)
            d->packed[i] = -128;
        while (fill--) {
            if (stopped(d))
                return 1;
            vring_producer_push(d->ring, d->packed, FM_SLOT_SAMPLES);
        }
    }
    return 0;
}
