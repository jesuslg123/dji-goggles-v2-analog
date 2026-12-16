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

/* Pack directly into the ring. Q14 fits in [-64,64] after rounding,
 * leaving -128 exclusively for gaps. NULL means a whole missing slot. */
static void publish(dsp_fm_t *d, const int16_t *src)
{
    video_ring_hdr_t *h = d->ring;
    int8_t *data = (int8_t *)d->ring + VRING_HEADER_BYTES;
    uint32_t wp = h->write_pos;
    uint32_t i;
    for (i = 0; i < FM_SLOT_SAMPLES; i++) {
        int32_t v = src ? src[i] : FM_GAP_SAMPLE;
        data[(wp + i) & VRING_DATA_MASK] = (int8_t)((v + 32768 + 128) / 256 - 128);
    }
    vring_producer_commit(h, wp, FM_SLOT_SAMPLES);
}

int dsp_fm_process(dsp_fm_t *d, const uint32_t *iq, int before_pause)
{
    if (stopped(d))
        return 1;
    fm_slot_demod(iq, d->video, &d->demod, d->reset, before_pause ? FM_PAUSE_TAIL_BLANK : 0U);
    d->reset = before_pause;
    publish(d, d->video);
    return 0;
}

int dsp_fm_resume(dsp_fm_t *d, uint32_t edge_interval_ns)
{
    uint32_t fill = fm_pause_fill_slots(edge_interval_ns);
    d->reset = 1;
    while (fill--) {
        if (stopped(d))
            return 1;
        publish(d, NULL);
    }
    return stopped(d);
}
