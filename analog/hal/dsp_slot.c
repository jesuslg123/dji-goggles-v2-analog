/* SPDX-License-Identifier: GPL-2.0-only */
#include "dsp_slot.h"
#include "frame_mailbox.h"
#define FM_NEON_ENTER() ((void)0)
#define FM_NEON_EXIT() ((void)0)
#include "fm_slot.h"

static void publish(const uint8_t *luma, int w, int h, void *user)
{
    dsp_slot_t *d = user;
    fm_publish_planes(d->mailbox, FM_NV12_BYTES, luma, d->decoder.frame_uv, w, h);
}

int dsp_slot_init(dsp_slot_t *d, void *mailbox, size_t bytes, cvbs_standard_t standard)
{
    if (!d || !mailbox || bytes < FM_NV12_BYTES ||
        cvbs_decoder_init(&d->decoder, (int32_t)FM_SLOT_SAMPLES * 1000,
                          standard, publish, d) != 0)
        return -1;
    cvbs_decoder_set_low_latency(&d->decoder, 1, NULL);
    d->reset = 1;
    d->mailbox = mailbox;
    fm_init(mailbox);
    return 0;
}

static void decode_slot(dsp_slot_t *d)
{
    cvbs_decoder_t *v = &d->decoder;
    cvbs_decoder_process(v, d->video, FM_SLOT_SAMPLES);
    fm_stats(d->mailbox, v->lines_rendered, v->coasted_lines, v->relocks, v->lock_losses);
}

void dsp_slot_process(dsp_slot_t *d, const uint32_t *iq, int before_pause)
{
    fm_slot_demod(iq, d->video, &d->demod, d->reset, before_pause ? FM_PAUSE_TAIL_BLANK : 0U);
    d->reset = before_pause;
    decode_slot(d);
    fm_beat(d->mailbox);
}

void dsp_slot_resume(dsp_slot_t *d, uint32_t edge_interval_ns)
{
    uint32_t fill = fm_pause_fill_slots(edge_interval_ns);
    d->reset = 1;
    if (fill) {
        fm_slot_gap(d->video);
        while (fill--)
            decode_slot(d);
    }
}
