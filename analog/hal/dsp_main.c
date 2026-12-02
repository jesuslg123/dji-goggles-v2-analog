/*
 * DSP entry point: tune, then demodulate IQ blocks forever.
 * Built only for the target (CEVA toolchain) together with a pigeon_hal.c that
 * implements hal/pigeon_hal.h. Not part of the host build.
 */
#include "analog_rx.h"
#include "pigeon_hal.h"

#ifndef ANALOG_RX_NF
#define ANALOG_RX_NF (5800 - 3186) /* tune frequency in nf units (MHz - 3186) */
#endif

static analog_rx_t rx; /* ~440 KB, mostly the 720x576 frame: place it in DDR, not DSP local RAM */

static void on_frame(const uint8_t *luma, int w, int h, void *user)
{
    (void)user;
    hal_frame_out(luma, w, h);
}

int main(void)
{
    analog_rx_config_t cfg;
    const int16_t *iq;
    int n;

    analog_rx_default_config(&cfg);
    cfg.standard = CVBS_NTSC; /* the VTX measured on the bench is NTSC (docs/radio-bench.md, analog/README.md) */
    cfg.on_frame = on_frame;
    if (analog_rx_init(&rx, &cfg) != 0) {
        hal_log("analog_rx_init failed");
        return 1;
    }
    if (hal_rf_tune(ANALOG_RX_NF) != 0)
        hal_log("rf tune failed");

    for (;;) {
        if (hal_iq_next_block(&iq, &n) != 0)
            continue;
        while (n > 0) {
            int chunk = n > ANALOG_RX_BLOCK_MAX ? ANALOG_RX_BLOCK_MAX : n;
            analog_rx_process(&rx, iq, chunk);
            iq += 2 * chunk;
            n -= chunk;
        }
    }
}
