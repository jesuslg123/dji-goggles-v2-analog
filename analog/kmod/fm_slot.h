/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fm_slot.h: per-slot FM work of the analog_dma.ko producer, shared with the host test bench.
 *
 * analog_dma.c (soft-float TU) and analog/test/test_kmod_sim.c both include this, so the host
 * bench demodulates radio slots with the module's own piece split, reset and pause rules instead
 * of a re-implementation. Plain C only: no NEON here (all NEON stays in analog_neon.c).
 *
 * The includer defines FM_NEON_ENTER() / FM_NEON_EXIT() before including this file:
 * kernel_neon_begin()/kernel_neon_end() in the module, nothing on the host.
 */
#ifndef FM_SLOT_H
#define FM_SLOT_H

#include <stdint.h>

#include "analog_neon.h"

#ifndef FM_NEON_ENTER
#error "define FM_NEON_ENTER()/FM_NEON_EXIT() before including fm_slot.h"
#endif

/* One 1.000 ms radio slot: 30,720 IQ samples (int16 I,Q) in, FM_SLOT_SAMPLES int16 out. */
#define IQ_SLOT_SAMPLES 30720U
#define IQ_SLOT_BYTES   122880UL /* IQ_SLOT_SAMPLES * 4 B = 0x1E000 B */
#define FM_SLOT_SAMPLES (IQ_SLOT_SAMPLES / FM_DECIM)
#define FM_SLOT_CHUNKS  (IQ_SLOT_SAMPLES / FM_CHUNK_RAW)

#define FM_NEON_PIECES 4U /* kernel_neon_begin() sections per slot: bounds preempt-off time */

/* Radio pause handling (measured on Goggles V2: the ring stops ~3 ms every ~20 ms [C]). */
#define FM_GRID_SLACK_NS 100000U                   /* clock-skew slack when flooring dt to whole slots */
#define FM_PAUSE_TAIL_BLANK (FM_SLOT_SAMPLES / 5U) /* last 200 us of the pre-pause slot hold 3 ms-old IQ */
#define FM_MAX_FILL_SLOTS 16U                      /* fill up to 16 ms of radio pause with gap samples */
#define FM_GAP_SAMPLE (-32768)                     /* == CVBS_GAP_SAMPLE; |atan2 Q14| <= 16384 never hits it */

#if FM_SLOT_CHUNKS * FM_CHUNK_RAW != IQ_SLOT_SAMPLES
#error "a slot must be a whole number of chunks"
#endif
#if FM_SLOT_CHUNKS % FM_NEON_PIECES != 0
#error "a slot must split into FM_NEON_PIECES whole pieces"
#endif

/*
 * Demodulate one complete 1 ms ring slot (IQ_SLOT_BYTES at `src`) into FM_SLOT_SAMPLES int16 at
 * `dst`. reset != 0 restarts the discriminator (the previous slot was not contiguous).
 * tail_blank > 0 overwrites the last tail_blank outputs with FM_GAP_SAMPLE.
 * Returns the number of outputs the demod squelched as dead carrier (and clears st->n_dead).
 */
static inline uint32_t fm_slot_demod(const void *src, int16_t *dst, struct fm_neon_state *st, int reset,
                                     uint32_t tail_blank)
{
    const uint32_t per = FM_SLOT_CHUNKS / FM_NEON_PIECES;
    uint32_t piece, dead;

    for (piece = 0; piece < FM_NEON_PIECES; piece++) {
        /* Everything in analog_neon.o (the stream reset included) runs inside this section. */
        FM_NEON_ENTER();
        fm_neon_demod((const uint32_t *)src + (uint32_t)piece * per * FM_CHUNK_RAW,
                      dst + (uint32_t)piece * per * FM_CHUNK_OUT, st, per, piece == 0U && reset);
        FM_NEON_EXIT();
    }
    dead = st->n_dead;
    st->n_dead = 0;
    if (tail_blank > 0U && tail_blank <= FM_SLOT_SAMPLES) {
        uint32_t i;
        for (i = FM_SLOT_SAMPLES - tail_blank; i < FM_SLOT_SAMPLES; i++)
            dst[i] = (int16_t)FM_GAP_SAMPLE;
    }
    return dead;
}

/* Fill one slot with FM_GAP_SAMPLE (time the radio did not capture). */
static inline void fm_slot_gap(int16_t *dst)
{
    typedef uint32_t __attribute__((may_alias)) u32_alias;
    u32_alias *d32 = (u32_alias *)dst; /* two samples per store; dst is 4-byte aligned */
    uint32_t i;
    for (i = 0; i < FM_SLOT_SAMPLES / 2U; i++)
        d32[i] = 0x80008000U; /* FM_GAP_SAMPLE twice */
}

/*
 * Whole slots of gap filler to publish after a pause, given dt_ns between the last edge before the
 * pause and the restart edge. The restart is noticed 0..~0.9 ms after it happened, never before,
 * so floor (plus slack) instead of rounding. Returns 0 when the pause is too long to bridge.
 */
static inline uint32_t fm_pause_fill_slots(uint32_t dt_ns)
{
    uint32_t n_ms = (dt_ns + FM_GRID_SLACK_NS) / 1000000U;
    uint32_t fill = n_ms > 1U ? n_ms - 1U : 0U;
    return fill <= FM_MAX_FILL_SLOTS ? fill : 0U;
}

#endif
