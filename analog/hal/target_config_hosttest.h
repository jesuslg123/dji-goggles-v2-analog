/* SPDX-License-Identifier: GPL-2.0-only */
/* Configuration used by test/test_dsp_loop.c: the "radio" is plain host memory. */
#ifndef TARGET_CONFIG_HOSTTEST_H
#define TARGET_CONFIG_HOSTTEST_H
#include <stdint.h>
extern uint8_t test_mailbox[];
extern int16_t test_iq[];
int test_wait_block(uint32_t *off, uint32_t *len);
#define ANALOG_MAILBOX_BASE ((void *)test_mailbox)
#define ANALOG_IQ_BASE ((const int16_t *)test_iq)
#define ANALOG_IQ_BYTES (4096u * 4u)
#define ANALOG_IQ_WAIT(off, len) test_wait_block(off, len)
#ifndef ANALOG_RX_NF
#define ANALOG_RX_NF (5745 - 3186)
#endif
#endif
