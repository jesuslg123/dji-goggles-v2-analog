/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Target configuration for hal/pigeon_hal.c: the few values that only the person loading the DSP image
 * can supply. Copy this file to hal/target_config_local.h, fill the values and build with
 * -DANALOG_TARGET_CONFIG=\"target_config_local.h\" (see analog/README.md, "Loading on the DSP").
 *
 * The defaults below are the values I chose from what was measured (marked [C] confirmed, [S] assumed); the
 * parts that depend on the DSP side are the [S] ones: that the DSP sees these physical addresses, and that it may
 * write the mailbox region.
 */
#ifndef TARGET_CONFIG_H
#define TARGET_CONFIG_H

/*
 * 1. Where the decoded frames / demodulated stream go (required).
 *    Must lie in a Non-Secure modem-DDR region that Linux can map via /dev/mem without
 *    triggering f0480000.tzasc AND without overlapping DSP .data sections.
 *    Confirmed 2026-12-08: 0x11A00000 and 0x11F00000 hold live .data for XC4500 #0/#1
 *    (0x11F84E40..0x11FC4340). Use 0x0B6E0000 (static Non-Secure window, avoiding
 *    the live 12 KB header at 0x0B6DA000..0x0B6DD000 [C, hardware]) instead.
 */
#ifndef ANALOG_MAILBOX_BASE
#define ANALOG_MAILBOX_BASE ((void *)0x0B6E0000) /* [C] static Non-Secure DDR, free of XC4500 .data */
#endif

/*
 * 2. The IQ input (required).
 *    ANALOG_IQ_BASE   address (DSP view) of the buffer; Linux sees it at physical 0xFAD76780.
 *    ANALOG_IQ_BYTES  its size in bytes (at least 301184 are known to hold IQ).
 *    ANALOG_IQ_WAIT(off, len)  expression that blocks until a new block of interleaved int16 I,Q is ready,
 *                     stores its offset from ANALOG_IQ_BASE and its length in bytes through the two
 *                     uint32_t pointers and evaluates to 0 on success. How the radio signals "block ready"
 *                     is [?]; if the buffer is a ring written by the Rx DFE, poll its write pointer here.
 */
#ifndef ANALOG_IQ_BASE
#define ANALOG_IQ_BASE ((const int16_t *)0xFAD76780) /* [S] same address as Linux sees it */
#define ANALOG_IQ_BYTES 301184u                      /* [C] known to hold IQ */
#endif
/* ANALOG_IQ_WAIT is left undefined: the ring follower in include/iq_ring.h finds fresh samples by itself. */
/* #define ANALOG_IQ_WAIT(off, len) my_wait_for_block(off, len) */

/*
 * 3. Tuning and gain (optional).
 *    By default the stock X1643 keeps tuning (it hops 5745/5839 MHz while searching) and running the AGC,
 *    and nothing is sent from here [S]. Define these only if the image you load takes over tuning.
 *    nf = MHz - 3186 (confirmed on hardware).
 */
/* #define ANALOG_RF_TUNE(nf)       my_tune(nf) */
/* #define ANALOG_RF_SET_GAIN(idx)  my_set_gain(idx) */

/* 4. Tuning frequency passed to hal_rf_tune() by dsp_main (default: A7 5745 MHz). */
#ifndef ANALOG_RX_NF
#define ANALOG_RX_NF (5745 - 3186)
#endif

#endif
