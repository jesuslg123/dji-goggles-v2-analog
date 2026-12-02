#include "analog_rx.h"

void analog_rx_default_config(analog_rx_config_t *cfg)
{
    cfg->fs_in_hz = 30720000; /* assumed DFE output rate in 20 MHz mode (LTE numerology) */
    cfg->decim = 2;
    cfg->invert = 0;
    cfg->standard = CVBS_PAL;
    cfg->on_frame = 0;
    cfg->user = 0;
}

int analog_rx_init(analog_rx_t *rx, const analog_rx_config_t *cfg)
{
    if (cfg->decim < 1)
        return -1;
    fm_demod_init(&rx->fm, cfg->invert);
    /* Default taps assume fs_in = 30.72 MHz; regenerate with tools/gen_taps.py otherwise. */
    if (fir_decim_init(&rx->fir, 0, 0, cfg->decim) != 0)
        return -1;
    return cvbs_decoder_init(&rx->cvbs, cfg->fs_in_hz / cfg->decim, cfg->standard,
                             cfg->on_frame, cfg->user);
}

void analog_rx_process(analog_rx_t *rx, const int16_t *iq, int n)
{
    int m;

    if (n > ANALOG_RX_BLOCK_MAX)
        n = ANALOG_RX_BLOCK_MAX;
    fm_demod_process_fast(&rx->fm, iq, rx->scratch_demod, n);
    m = fir_decim_process(&rx->fir, rx->scratch_demod, n, rx->scratch_video);
    cvbs_decoder_process(&rx->cvbs, rx->scratch_video, m);
}
