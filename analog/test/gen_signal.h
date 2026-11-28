/* Host-only test signal generator: test card -> PAL CVBS -> FM -> noisy Q15 IQ. */
#ifndef GEN_SIGNAL_H
#define GEN_SIGNAL_H

#include <stdint.h>

typedef struct {
    double fs;          /* IQ sample rate (Hz) */
    double dev_hz;      /* FM deviation per 1.0 of CVBS (sync tip -0.3 .. white +0.7) */
    double offset_hz;   /* carrier frequency error */
    double snr_db;      /* carrier-to-noise in the full fs bandwidth */
    double audio_amp;   /* 6.5 MHz audio subcarrier level (CVBS units), 0 = off */
    int invert;         /* transmit with inverted polarity */
    uint32_t seed;

    /* state */
    double phase;
    double t_line;      /* time within the current half-line (s) */
    long half_line;     /* 0..1249 within the frame */
    double audio_phase;
} gen_t;

void gen_init(gen_t *g, double fs);
/* Fills n complex samples (interleaved Q15). */
void gen_iq(gen_t *g, int16_t *iq, int n);

/* Reference picture used by the generator; x, y in [0, 1). Returns luma in [0, 1]. */
double gen_picture(double x, double y);

#endif
