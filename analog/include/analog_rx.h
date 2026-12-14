/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_rx: 5.8 GHz FM analog video receiver pipeline for the Pigeon CEVA DSPs.
 *
 *   IQ (Q15, interleaved) -> FM discriminator -> low-pass + decimate -> CVBS decoder -> luma frames
 *
 * Integer-only (no FPU, no libm), no dynamic allocation, so it can be built
 * with the CEVA toolchain. Everything here is tested on the host (see test/).
 * What is NOT known about the target hardware lives in hal/pigeon_hal.h.
 */
#ifndef ANALOG_RX_H
#define ANALOG_RX_H

#include <stdint.h>

#include "cvbs_decoder.h"
#include "fir_decim.h"
#include "fm_demod.h"

#define ANALOG_RX_BLOCK_MAX 4096 /* max complex samples per analog_rx_process() call */

typedef struct {
    int32_t fs_in_hz;        /* complex IQ sample rate from the DFE; default 30720000 */
    int32_t ddc_shift_hz;    /* complex frequency shift before FM demod (Hz); e.g. -2000000 for +2 MHz LO offset */
    int iq_decim;            /* pre-discriminator IQ half-band LPF + decimation: 1 (off, default) or 2 */
    int decim;               /* decimation after the discriminator; default 2 */
    int invert;              /* initial FM polarity: 1 if the transmitter's polarity is inverted */
    int auto_polarity;       /* flip polarity when no lock/frame is decoded for a while (default 1) */
    int chroma_notch;        /* remove the colour subcarrier from the luma (default 1) */
    int low_latency;         /* 1 = field-rate / 240p / free-run snow / fast HSYNC polarity (default 0) */
    cvbs_standard_t standard;
    cvbs_frame_cb on_frame;  /* called once per frame (or per field when low_latency=1) */
    cvbs_line_cb on_line;    /* optional immediate per-line callback when low_latency=1 */
    void *user;
} analog_rx_config_t;

typedef struct {
    analog_rx_config_t cfg;
    uint32_t samples_without_frame; /* video samples since the last frame/lock or polarity flip */
    uint32_t last_frames;
    uint32_t polarity_flips;
    uint32_t nco_phase;      /* 32-bit phase accumulator for complex DDC shift */
    uint32_t nco_step;       /* phase increment per input IQ sample */
    int16_t iq_hist_i[6];    /* 7-tap half-band LPF history for I (when iq_decim == 2) */
    int16_t iq_hist_q[6];    /* 7-tap half-band LPF history for Q (when iq_decim == 2) */
    int iq_phase;            /* 0 or 1 decimation toggle */
    fm_demod_t fm;
    fir_decim_t fir;
    int32_t notch_inv_q15; /* 1/(2+c) in Q15 */
    int32_t notch_c_q15;   /* colour-subcarrier notch: y = (x + c*x1 + x2) / (2 + c), c = 2*cos(w) */
    int16_t notch_x1, notch_x2;
    cvbs_decoder_t cvbs;
    int16_t scratch_iq[2 * ANALOG_RX_BLOCK_MAX];
    int16_t scratch_demod[ANALOG_RX_BLOCK_MAX];
    int16_t scratch_video[ANALOG_RX_BLOCK_MAX];
} analog_rx_t;

void analog_rx_default_config(analog_rx_config_t *cfg);
int analog_rx_init(analog_rx_t *rx, const analog_rx_config_t *cfg);

/* iq: n complex samples, interleaved I,Q in Q15. n <= ANALOG_RX_BLOCK_MAX. */
void analog_rx_process(analog_rx_t *rx, const int16_t *iq, int n);

#endif
