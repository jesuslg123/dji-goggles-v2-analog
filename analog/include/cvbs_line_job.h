/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * cvbs_line_job.h: one line of the picture as a job for another core.
 *
 * The decoder decides (sync, levels, burst phase, which row) and this says what is left: read the
 * samples of one line and draw it. cvbs_job_draw() is that work in plain integers. It gives the
 * same bytes as cvbs_fast_neon.h, and it is the reference for the DSP.
 */
#ifndef CVBS_LINE_JOB_H
#define CVBS_LINE_JOB_H

#include <stdint.h>

#define CVBS_JOB_WIDTH 720
#define CVBS_JOB_SAMPLES 1152        /* most samples per line */
#define CVBS_JOB_BEFORE 13           /* samples read before the first one, and after the last */
#define CVBS_JOB_AFTER 30

/* The rounding of the subcarrier's phase adds up along the line, so here it starts afresh. It also
 * lets a DSP with two units work on both halves at once. Counted as `phase` is; a multiple of 8. */
#define CVBS_JOB_RESEED 192

enum {
    CVBS_JOB_COPY = 1,  /* no samples: take the row next to it (row ^ 1) */
    CVBS_JOB_COLOR = 2, /* else no notch, and neutral colour */
    CVBS_JOB_COMB = 4,  /* mean of this line's colour and the one before */
    CVBS_JOB_PAIR = 8   /* write the luma to row ^ 1 too */
};

typedef struct {
    uint32_t t;         /* time of the first sample, as the decoder counts them */
    uint16_t flags, row;
    int32_t sub;        /* place of the first pixel after that sample, Q16, 0..65535 */
    int32_t step;       /* samples per pixel, Q16 */
    int16_t count;      /* samples per line */
    int16_t blank, gain;             /* level = (sample - blank) * gain / 65536 */
    int16_t notch_side, notch_apart; /* luma and chroma apart, Q15 */
    int16_t image_side, image_apart; /* notch after the mixer; apart = 0: none */
    int16_t scale_cb, scale_cr;      /* Q15 */
    int16_t unused;
    uint32_t phase, turn;            /* subcarrier at sample -5, and per sample; 2^32 = one turn */
    uint32_t more[5];
} cvbs_line_job_t;                   /* 64 bytes */

/* What one line leaves for the next. */
typedef struct {
    uint8_t u[CVBS_JOB_WIDTH / 2], v[CVBS_JOB_WIDTH / 2];
} cvbs_job_state_t;

/* `sample` points at the sample of time job->t. frame and frame_uv are whole NV12 planes, `stride` bytes
 * per row. `sine` holds 257 values of the first quarter, Q14. */
void cvbs_job_draw(const cvbs_line_job_t *job, const int16_t *sample, const int16_t *sine,
                   cvbs_job_state_t *state, uint8_t *frame, uint8_t *frame_uv, int stride);

/* Sine and cosine of a phase, Q15, from the quarter wave of cvbs_job_draw(). */
static inline int32_t cvbs_job_sine14(const int16_t *t, uint32_t phase)
{
    uint32_t i = phase >> 22, q = i >> 8, f = i & 255u;
    int32_t v = t[q & 1u ? 256u - f : f];
    return q & 2u ? -v : v;
}

static inline void cvbs_job_sincos(const int16_t *t, uint32_t phase, int32_t *s, int32_t *c)
{
    int32_t rest = (int32_t)(((phase & 0x3fffffu) >> 8) * 201u) >> 14;
    int32_t sn = cvbs_job_sine14(t, phase), cs = cvbs_job_sine14(t, phase + 0x40000000u);
    int32_t a = 2 * sn + ((cs * rest) >> 14), b = 2 * cs - ((sn * rest) >> 14);
    *s = a > 32767 ? 32767 : a < -32768 ? -32768 : a;
    *c = b > 32767 ? 32767 : b < -32768 ? -32768 : b;
}

#endif
