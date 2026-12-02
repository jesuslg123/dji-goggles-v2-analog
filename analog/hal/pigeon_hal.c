/*
 * Target implementation of pigeon_hal.h.
 *
 * Everything that depends on facts we do not have (buffer address as seen by the DSP, "block ready"
 * event, mailbox address) comes from hal/target_config.h; the build stops with a message if a required
 * value is missing instead of guessing. The frame output uses include/frame_mailbox.h.
 */
#ifdef ANALOG_TARGET_CONFIG
#include ANALOG_TARGET_CONFIG
#else
#include "target_config.h"
#endif

#include "frame_mailbox.h"
#include "pigeon_hal.h"

#ifndef ANALOG_MAILBOX_BASE
#error "ANALOG_MAILBOX_BASE not defined: see hal/target_config.h (1)"
#endif
#ifndef ANALOG_IQ_BASE
#error "ANALOG_IQ_BASE not defined: see hal/target_config.h (2)"
#endif
#ifndef ANALOG_IQ_BYTES
#error "ANALOG_IQ_BYTES not defined: see hal/target_config.h (2)"
#endif
#ifndef ANALOG_IQ_WAIT
#error "ANALOG_IQ_WAIT not defined: see hal/target_config.h (2)"
#endif

static void *const mailbox = (void *)ANALOG_MAILBOX_BASE;
static int mailbox_ready;

static void mailbox_start(void)
{
    if (!mailbox_ready) {
        fm_init(mailbox);
        mailbox_ready = 1;
    }
}

int hal_iq_next_block(const int16_t **iq, int *n)
{
    uint32_t off = 0, len = 0;
    mailbox_start();
    if (ANALOG_IQ_WAIT(&off, &len) != 0 || len < 4u || off + len > (uint32_t)(ANALOG_IQ_BYTES))
        return -1;
    *iq = (const int16_t *)((const uint8_t *)(ANALOG_IQ_BASE) + off);
    *n = (int)(len / 4u); /* complex samples */
    return 0;
}

int hal_rf_tune(uint16_t nf)
{
#ifdef ANALOG_RF_TUNE
    return ANALOG_RF_TUNE(nf);
#else
    (void)nf; /* the stock X1643 keeps tuning */
    return 0;
#endif
}

int hal_rf_set_gain_index(int index)
{
#ifdef ANALOG_RF_SET_GAIN
    return ANALOG_RF_SET_GAIN(index);
#else
    (void)index; /* the stock AGC keeps running */
    return 0;
#endif
}

int hal_frame_out(const uint8_t *luma, int width, int height)
{
    mailbox_start();
    return fm_publish(mailbox, luma, width, height);
}

void hal_log(const char *msg)
{
    mailbox_start();
    fm_log(mailbox, msg);
}

void hal_report(uint32_t lines_rendered, uint32_t coasted_lines, uint32_t relocks, uint32_t lock_losses)
{
    mailbox_start();
    fm_stats(mailbox, lines_rendered, coasted_lines, relocks, lock_losses);
}

void hal_heartbeat(void)
{
    mailbox_start();
    fm_beat(mailbox);
}
