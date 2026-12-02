#include "analog_rx.h"

void analog_rx_default_config(analog_rx_config_t *cfg)
{
    cfg->fs_in_hz = 30720000; /* DFE output rate in 20 MHz mode: firmware table + measured NTSC line period */
    cfg->decim = 2;
    cfg->invert = 0;
    cfg->auto_polarity = 1;
    cfg->chroma_notch = 1;
    cfg->standard = CVBS_PAL;
    cfg->on_frame = 0;
    cfg->user = 0;
}

int analog_rx_init(analog_rx_t *rx, const analog_rx_config_t *cfg)
{
    if (cfg->decim < 1)
        return -1;
    rx->cfg = *cfg;
    rx->samples_without_frame = 0;
    rx->last_frames = 0;
    rx->polarity_flips = 0;
    rx->notch_x1 = rx->notch_x2 = 0;
    /*
     * Zeros at the colour subcarrier (NTSC 3.579545 MHz, PAL 4.433619 MHz) at the video rate
     * fs_in/decim: c = 2*cos(2*pi*f/fs_v), Q15. At 15.36 MHz: NTSC 0.2 (6.6e3), PAL -0.484 (-15.9e3).
     */
    rx->notch_c_q15 = 0;
    rx->notch_inv_q15 = 0;
    if (cfg->chroma_notch) {
        int32_t fs_v = cfg->fs_in_hz / cfg->decim;
        rx->notch_c_q15 = fs_v == 15360000 ? (cfg->standard == CVBS_NTSC ? 6554 : -15860) : 0;
        if (rx->notch_c_q15)
            rx->notch_inv_q15 = (int32_t)((1 << 30) / (2 * 32768 + rx->notch_c_q15)); /* 1/(2+c), Q15 */
    }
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
    if (rx->notch_c_q15) {
        int k;
        for (k = 0; k < m; k++) {
            /* 32-bit only (no 64-bit division on the DSP): y = (x + x2 + c*x1) * inv, inv = 1/(2+c) in Q15 */
            int32_t x = rx->scratch_video[k];
            int32_t s = x + rx->notch_x2 + ((rx->notch_c_q15 * rx->notch_x1) >> 15);
            rx->notch_x2 = rx->notch_x1;
            rx->notch_x1 = (int16_t)x;
            rx->scratch_video[k] = (int16_t)((s * rx->notch_inv_q15) >> 15);
        }
    }
    cvbs_decoder_process(&rx->cvbs, rx->scratch_video, m);

    /*
     * Polarity is not standardised across VTXs (and a mirrored IQ spectrum also flips it).
     * With the wrong polarity the decoder never validates a frame, so if none arrives for
     * ~150 ms (several frame periods) try the other polarity with a fresh decoder state.
     */
    if (rx->cvbs.frames != rx->last_frames) {
        rx->last_frames = rx->cvbs.frames;
        rx->samples_without_frame = 0;
    } else if (rx->cfg.auto_polarity) {
        int32_t fs_v = rx->cfg.fs_in_hz / rx->cfg.decim;
        rx->samples_without_frame += (uint32_t)m;
        if (rx->samples_without_frame > (uint32_t)(fs_v / 1000) * 150) {
            rx->fm.invert = !rx->fm.invert;
            cvbs_decoder_init(&rx->cvbs, fs_v, rx->cfg.standard, rx->cfg.on_frame, rx->cfg.user);
            rx->last_frames = 0;
            rx->samples_without_frame = 0;
            rx->polarity_flips++;
        }
    }
}
