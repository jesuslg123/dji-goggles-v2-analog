/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DSP_SLOT_H
#define DSP_SLOT_H
#include <stddef.h>
#include "analog_neon.h"
#include "cvbs_decoder.h"

/* Single owner. Keep the large decoder/frame in DDR. The caller supplies
 * completed, stable slots, never an address guessed from the DSP image. */
typedef struct {
    cvbs_decoder_t decoder;
    struct fm_neon_state demod;
    int16_t video[FM_SLOT_SAMPLES];
    void *mailbox;
    int reset;
} dsp_slot_t;

int dsp_slot_init(dsp_slot_t *d, void *mailbox, size_t bytes, cvbs_standard_t standard);
/* One aligned IQ_SLOT_SAMPLES word slot. Mark the final slot before a
 * pause immediately, then report the edge interval once capture restarts. */
void dsp_slot_process(dsp_slot_t *d, const uint32_t *iq, int before_pause);
void dsp_slot_resume(dsp_slot_t *d, uint32_t edge_interval_ns);
#endif
