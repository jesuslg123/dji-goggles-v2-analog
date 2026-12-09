/*
 * analog_neon.h: NEON FM demodulator shared between analog_dma.c (soft-float kernel TU) and
 * analog_neon.c (compiled with -mfpu=neon-vfpv4, only ever executed between kernel_neon_begin() and
 * kernel_neon_end()).
 *
 * Integer implementation (16-bit lanes): the Cortex-A7 NEON unit is 64 bits wide, so 64-bit D-register
 * int16x4 ops issue in 1 cycle. Scratch buffers live inside struct fm_neon_state (.bss in analog_dma.c)
 * so kernel thread stack usage stays under 128 bytes with zero NEON register spills.
 */
#ifndef ANALOG_NEON_H
#define ANALOG_NEON_H

#include <stdint.h>

#ifndef FM_DECIM
#define FM_DECIM 3U /* 30.72 / 3 = 10.24 Msps (Nyquist 5.12 MHz: unaliased PAL 4.43 & NTSC 3.58 chroma) */
#endif
#define FM_FIR_LEN   12U                     /* low-pass taps at 30.72 Msps (multiple of FM_DECIM) */
#define FM_HIST      (FM_FIR_LEN - FM_DECIM) /* products carried over between chunks */
#define FM_TAIL_RAW  (FM_HIST + 3U)          /* raw IQ tail for [1,2,1] IQ prefilter + FIR history */
#define FM_CHUNK_OUT 64U                     /* outputs per NEON chunk */
#define FM_CHUNK_RAW (FM_CHUNK_OUT * FM_DECIM)

/* Sentinel pread64 offset on /dev/analog_fm returning uint32_t sample_rate_hz (e.g. 10240000). */
#define ANALOG_FM_INFO_OFFSET 0x7FFF0000LL

/*
 * Dead-carrier detector, per chunk (64 outputs, 6.25 us at 10.24 Msps): mean |Re| + |Im| of the
 * filtered conj-product vectors in raw IQ units (amplitude squared). On Goggles V2 in SILENT_IND=1,
 * all three X1643 AGC gain states (IQ RMS ~4200, ~115, and ~8.7) carry live coherent video + colorburst;
 * only genuinely dead RF/IQ (RMS <= 2.5) falls below FM_DEAD_ON.
 */
#define FM_DEAD_ON  20U /* below this: carrier dead */
#define FM_DEAD_OFF 34U /* above this: carrier back */

struct fm_neon_state {
    /* Raw IQ history across chunks (I = low 16 bits, Q = high 16 bits) */
    uint32_t tail[FM_TAIL_RAW];
    int32_t prev_sh;   /* block exponent of previous chunk (gain-step transient blanker) */
    uint32_t dead;     /* current dead/alive decision */
    uint32_t n_dead;   /* running count of samples written as dead */
    int16_t last_ang;  /* last clean demodulated angle (held across gain-step transients) */
    int16_t dsp_s0;    /* continuous 3-tap outlier-gated median despiker state */
    int16_t dsp_s1;
    int16_t dsp_init;

    /* Aligned scratch arrays kept off the 8 KiB Linux kernel thread stack */
    int16_t iq_i[FM_TAIL_RAW + FM_CHUNK_RAW + 8] __attribute__((aligned(16)));
    int16_t iq_q[FM_TAIL_RAW + FM_CHUNK_RAW + 8] __attribute__((aligned(16)));
    int16_t X[FM_HIST + FM_CHUNK_RAW + 16] __attribute__((aligned(16)));
    int16_t Y[FM_HIST + FM_CHUNK_RAW + 16] __attribute__((aligned(16)));
    int32_t AX[FM_CHUNK_OUT] __attribute__((aligned(16)));
    int16_t raw_ang[FM_CHUNK_OUT] __attribute__((aligned(16)));
};

/*
 * Demodulate `nchunks` chunks (FM_CHUNK_RAW raw IQ words -> FM_CHUNK_OUT int16 samples each).
 * out = atan2(Im, Re) of the FIR-filtered conj-product vectors in Q14 (pi == 16384); stretches where
 * the carrier is dead are written as -32768 (CVBS_GAP_SAMPLE).
 *
 * This is the ONLY entry point of analog_neon.o: it uses NEON/VFP everywhere, so it must only ever be
 * called between kernel_neon_begin() and kernel_neon_end().
 */
void fm_neon_demod(const uint32_t *iq, int16_t *out, struct fm_neon_state *st, uint32_t nchunks, int reset);

#endif
