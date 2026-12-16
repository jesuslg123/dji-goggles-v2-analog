/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DSP_FM_H
#define DSP_FM_H
#include <stddef.h>
#include "analog_neon.h"

#if IQ_RING_DECIM != 1U || FM_DECIM != 4U
#error "dsp_fm requires Watch /4"
#endif

/* Single owner. The external video ring must be coherent with the reader. */
typedef struct {
    struct fm_neon_state demod;
    int16_t video[FM_SLOT_SAMPLES];
    int8_t packed[FM_SLOT_SAMPLES];
    void *ring;
    int reset;
} dsp_fm_t;

int dsp_fm_init(dsp_fm_t *d, void *ring, size_t bytes);
/* Supply a stable, aligned IQ slot. After a pre-pause slot call resume
 * once at the restart edge. Both return 1 when stopped, 0 otherwise. */
int dsp_fm_process(dsp_fm_t *d, const uint32_t *iq, int before_pause);
int dsp_fm_resume(dsp_fm_t *d, uint32_t edge_interval_ns);
#endif
