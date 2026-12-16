/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_neon.h: Single-pass zero-spill ARMv7 SIMD32 FM demodulator for the radio IQ ring.
 *
 * Two compile-time knobs pick the geometry:
 *   IQ_RING_DECIM  1 = watch ring, 30.72 Msps (SET_VT_CONFIG_INFO tune, default)
 *                  2 = scan ring, 15.36 Msps (radio scan 0x09/0x66 with bw=10 MHz): the radio's own
 *                      front end does the /2, so the A7 reads half the bytes and skips its /2 stage
 *   FM_DECIM       FM output rate = 30.72 Msps / FM_DECIM, whatever the ring rate
 * Supported pairs (anything else is an #error):
 *   watch: FM_DECIM 3 (10.24 Msps), 4 (7.68 Msps)
 *   scan:  FM_DECIM 4 (7.68 Msps),  6 (5.12 Msps)
 */
#ifndef ANALOG_NEON_H
#define ANALOG_NEON_H

#include <stdint.h>


#ifndef FM_DECIM
#define FM_DECIM 3U /* 30.72 / 3 = 10.24 Msps (4 = 7.68 Msps) */
#endif
#ifndef IQ_RING_DECIM
#define IQ_RING_DECIM 1U
#endif

#if IQ_RING_DECIM == 1U
#if FM_DECIM != 3U && FM_DECIM != 4U
#error "watch ring (IQ_RING_DECIM=1): FM_DECIM must be 3 or 4"
#endif
#elif IQ_RING_DECIM == 2U
#if FM_DECIM != 4U && FM_DECIM != 6U
#error "scan ring (IQ_RING_DECIM=2): FM_DECIM must be 4 or 6"
#endif
#else
#error "IQ_RING_DECIM must be 1 (watch, 30.72 Msps) or 2 (scan, 15.36 Msps)"
#endif

/* Ring samples consumed per FM output sample: 2 (scan /4), 3 (watch /3, scan /6), 4 (watch /4). */
#define FM_RAW_PER_OUT (FM_DECIM / IQ_RING_DECIM)

#define FM_CHUNK_OUT 64U
#define FM_CHUNK_RAW (FM_CHUNK_OUT * FM_RAW_PER_OUT)

/* One 1.000 ms radio slot. */
#define IQ_RING_HZ       (30720000U / IQ_RING_DECIM)
#define IQ_SLOT_SAMPLES  (30720U / IQ_RING_DECIM)       /* complex int16 pairs */
#define IQ_SLOT_BYTES    (IQ_SLOT_SAMPLES * 4U)         /* 122,880 B watch, 61,440 B scan */
#define FM_SLOT_SAMPLES  (30720U / FM_DECIM)
#define FM_SLOT_CHUNKS   (IQ_SLOT_SAMPLES / FM_CHUNK_RAW)

#if FM_SLOT_CHUNKS * FM_CHUNK_RAW != IQ_SLOT_SAMPLES || FM_SLOT_CHUNKS * FM_CHUNK_OUT != FM_SLOT_SAMPLES
#error "slot geometry must be a whole number of chunks"
#endif

/* Public /dev/analog_fm sample-rate query. */
#define ANALOG_FM_INFO_OFFSET 0x7FFF0000LL

#define FM_DEAD_ON  1100U
#define FM_DEAD_OFF 1900U

struct fm_neon_state {
    uint32_t prev_w;
    uint32_t prev_zf;
    int32_t px, py;     /* FIR overlap: [1,2,2,1] (3 raw/out) or [1,2,1] (2 or 4 raw/out) */
    int32_t prev_sh;
    uint32_t dead;
    uint32_t n_dead;
    int16_t last_ang;
    int16_t dsp_s0;
    int16_t dsp_s1;
    int16_t dsp_init;
};

void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset);

#endif
