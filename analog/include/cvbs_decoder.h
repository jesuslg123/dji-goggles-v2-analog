/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CVBS_DECODER_H
#define CVBS_DECODER_H

#include <stdint.h>
#include "cvbs_line_job.h"

/*
 * Composite video (CVBS) decoder with Y/C comb-notch separation and PAL/NTSC NV12 colour.
 *
 * Input: demodulated baseband video (int16, any DC offset and gain; sync tips
 * must be the most negative level).
 * Output:
 *   - frame:    8-bit luma plane (720 x 480 NTSC / 720 x 576 PAL)
 *   - frame_uv: 8-bit interleaved NV12 CbCr plane (720 x 240 NTSC / 720 x 288 PAL, 128 = neutral)
 *
 * - Dedicated ~550 kHz sync-separator LPF (crushes 3.58/4.43 MHz chroma & FM clicks before slicing)
 *   with exact step-delay compensation and fast NEON active-video block scanning.
 * - Horizontal flywheel with strict coast-gated re-acquisition (immune to dark-scene/OSD hijacks).
 * - Vertical sync by broad-pulse detection with field-timing gate.
 * - Continuous-clock subcarrier burst PLL (NTSC 3.579545 MHz + PAL 4.433619 MHz swinging burst),
 *   coherence-gated colour killer, Automatic Colour Control (ACC), fractional +-0.5*T_sc luma
 *   comb-notch + HF peaking, and 1H PAL U/V delay comb.
 */

#define CVBS_OUT_WIDTH 720
#define CVBS_OUT_MAX_HEIGHT 576
/*
 * Stream gap filler: a sample equal to CVBS_GAP_SAMPLE means "no signal captured here" (e.g. the
 * radio's periodic 3 ms capture pause, filled in by analog_dma.ko to keep time continuous). The
 * decoder coasts through it without slicing and leaves those rows untouched.
 */
#define CVBS_GAP_SAMPLE (-32768)
#define CVBS_UP_SRC_MAX 1152 /* fast NEON renderer: max input samples per active line (up to 15.36 Msps) */
#define CVBS_RING_BITS 13    /* 8192-sample history; holds > 2 PAL lines up to 30.72 Msps */

typedef enum {
    CVBS_PAL = 0, /* 625 lines, 64 us/line, 288 active lines per field */
    CVBS_NTSC = 1 /* 525 lines, 63.556 us/line, 240 active lines per field */
} cvbs_standard_t;

typedef void (*cvbs_frame_cb)(const uint8_t *luma, int width, int height, void *user);
typedef void (*cvbs_line_cb)(int row, const uint8_t *line, int width, void *user);
/* `sample` is the sample of time job->t in the decoder's ring, or a copy. Valid during the call. */
typedef void (*cvbs_job_cb)(const cvbs_line_job_t *job, const int16_t *sample, void *user);

typedef struct {
    /* timing in samples, Q8 fixed point */
    int32_t line_nom_q8;
    int32_t win_q8;        /* acceptance window around the predicted edge */
    int32_t act_start_q8;  /* sync falling edge -> first active pixel */
    int32_t step_q16;      /* active length / CVBS_OUT_WIDTH, Q16 */
    int32_t tip_from, tip_to;     /* samples, sync tip measurement window */
    int32_t blank_from, blank_to; /* samples, back porch measurement window */
    int32_t burst_from, burst_to; /* samples, back porch colourburst window (5.3..7.8 us) */
    int32_t hsync_min, hsync_max; /* samples, pulse width classes */
    int32_t broad_min;
    int std_is_ntsc;
    int first_k[2];        /* first active line index k per field (0 = first line after vsync) */
    int active_lines;      /* per field */
    int white_num, white_den; /* (white - blank) / (blank - sync tip): PAL 7/3, NTSC 5/2 */
    int field_k_lo, field_k_hi; /* plausible k at the next vsync (field length check) */

    /* slicer & ~550 kHz LM1881-style sync separator */
    int32_t sync_lpf;
    int sync_lpf_shift;
    int sync_lpf_init;
    int32_t sync_delay_q8; /* exact midpoint step-delay of sync_lpf in Q8 samples */
    int32_t prev_s;        /* previous sync_lpf value for sub-sample edge interpolation */
    uint32_t unlock_samps; /* samples spent unlocked (for coarse mn/mx trap recovery) */
    uint32_t reacquire_win;
    int32_t mn, mx;     /* coarse trackers used before lock */
    int32_t tip, blank; /* measured levels */
    int levels_valid;
    int alt_cnt;              /* consistent out-of-range level measurements (see update_levels) */
    int32_t alt_tip, alt_blank;
    int32_t thr, hyst;
    int low;
    int16_t prev_v;
    uint32_t fall_q8; /* last falling edge, absolute sample time Q8 */

    /* horizontal lock */
    int locked;
    int cand_cnt;
    uint32_t cand_q8;
    uint32_t line_q8;     /* current line start */
    uint32_t pred_q8;     /* predicted next line start */
    int32_t line_len_q8;  /* tracked line length */
    int coast_cnt;
    int cur_is_hsync;     /* the pulse at line_q8 was a normal hsync */

    /* vertical */
    int field;            /* 0 = unknown, 1 = top (even rows), 2 = bottom (odd rows) */
    int prev_field;       /* previous field parity, for 240p/288p progressive detection */
    int progressive;      /* 1 if consecutive fields have identical parity (CMOS FPV 240p/288p) */
    int low_latency;      /* 1 = field-rate output, 240p/288p line-doubling, free-run snow */
    int cur_k;            /* line index within field, -1 = unknown */
    int pending_k0;
    uint32_t vsync_q8;
    uint32_t last_broad_q8;
    uint32_t freerun_next_q8; /* next synthetic line start when unlocked in low_latency mode */
    int have_broad;
    int rows_written;
    int skip_render;      /* caller-set load shedding: keep sync/flywheel, draw no lines */
    int in_gap;           /* current sample is CVBS_GAP_SAMPLE */
    int have_gap;         /* last_gap_t is valid (only for true gaps >= hsync_min) */
    uint32_t cur_gap_start_t;
    uint32_t cur_gap_len;
    uint32_t gap_start_t; /* sample time of the first sample of the most recent true gap run */
    uint32_t last_gap_t;  /* sample time of the most recent true gap sample */
    int good_fields;      /* bit0: last field 1 valid, bit1: last field 2 valid */

    uint32_t t; /* absolute sample counter (wraps) */
    int16_t ring[1 << CVBS_RING_BITS];

    /*
     * Fast line renderer (NEON): levels/gain are applied on the input sample grid, then each group
     * of 8 output pixels takes its two neighbours from a 16-byte window with vtbl2 and blends them.
     */
    int up_ok;
    int up_src_n;                                   /* input samples per active line (+2) */
    int32_t up_xstep[CVBS_OUT_WIDTH];               /* x * step_q16 */

    /* Subcarrier colourburst PLL, Y/C comb-notch & NV12 CbCr demodulator */
    int chroma_capable;        /* 1 when fs_hz is above 2 * f_sc (unaliased subcarrier) */
    int notch_stride;          /* integer tap spacing m (1..4) with cos(m * w_sc) <= 0 */
    int32_t notch_a_q15;       /* center tap of exact zero-at-f_sc 3-tap luma notch */
    int32_t notch_b_q15;       /* side taps of exact zero-at-f_sc 3-tap luma notch */
    uint32_t fsc_dphi_q32;     /* 2^32 * f_sc / fs_hz */
    int image_stride;          /* tap spacing of the 2*f_sc notch after demodulation, 0 = not needed */
    int32_t image_a_q15;       /* center tap of that notch */
    int32_t image_b_q15;       /* side taps of that notch */
    int32_t pll_c, pll_s;      /* coherent burst phasor (Q14-scaled raw units) */
    int32_t pll_inst_amp;      /* instantaneous burst amplitude tracker (for coherence gate) */
    int32_t pll_dphi_line;     /* tracked VTX crystal drift (Q32 phase units per line) */
    int32_t pal_prev_bc;
    int32_t pal_prev_bs;
    int pal_v_sign;            /* +1 or -1 PAL V-axis alternation */
    int pll_init;              /* 0 = uninit, 1 = 1st line, 2 = locked */
    int pll_rephase;           /* 1 = snap carrier phase on first burst after a radio gap */
    int color_locked;          /* 1 = active colour decoding + Y/C comb-notch, 0 = monochrome */
    int pal_comb_valid;        /* 1: pal_prev_* hold the line before, 2: fast_prev_* do */
    int16_t pal_prev_u[CVBS_OUT_WIDTH / 2];
    int16_t pal_prev_v[CVBS_OUT_WIDTH / 2];
    int fast_ok;               /* the rate allows the 8 and 16-bit renderer (cvbs_fast_neon.h) */
    uint8_t fast_prev_u[CVBS_OUT_WIDTH / 2];
    uint8_t fast_prev_v[CVBS_OUT_WIDTH / 2];

    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    uint8_t frame_uv[CVBS_OUT_WIDTH * (CVBS_OUT_MAX_HEIGHT / 2)]; /* NV12 interleaved Cb, Cr */
    int32_t stale_t;                       /* samples: a row older than this missed an update */
    uint32_t row_t[CVBS_OUT_MAX_HEIGHT];   /* sample time each row was last drawn */
    int height;
    cvbs_frame_cb on_frame;
    cvbs_line_cb on_line;
    cvbs_job_cb on_job;    /* set: lines go out as jobs, and frame and frame_uv are not drawn */
    void *user;

    /* statistics (for logs / tests) */
    uint32_t frames;
    uint32_t fields;
    uint32_t lines_rendered;
    uint32_t color_lines;
    uint32_t lines_not_jobs; /* with on_job: too weak for a job, drawn in `frame`; only these go to on_line */
    uint32_t coasted_lines;
    uint32_t lock_losses;
    uint32_t false_vsyncs; /* VSYNCs rejected by the field-timing gate */
    int32_t field_q8;      /* nominal field period, q8 samples */
    uint32_t vs_cand_q8;   /* last rejected VSYNC (re-phase candidate) */
    int vs_cand_ok;
    uint32_t raw_vs_q8;    /* last raw broad-pulse VSYNC (pre-gate, for PAL/NTSC auto-detect) */
    uint32_t raw_vs_period; /* samples between last two raw VSYNCs (0 if none yet) */
    uint32_t noise_until;  /* RF dropout: treat samples before this time as a gap */
    uint32_t unlocked_lines; /* lines since the last accepted level measurement */
    uint32_t relearns;       /* sync levels dropped after a long unlock */
    uint32_t last_jump_t;  /* time of the last implausible sample-to-sample jump */
    int16_t prev_raw;      /* previous input sample, before gap/noise substitution */
    uint32_t noise_samples; /* out-of-range (below sync tip) samples seen */
    int no_vsync;          /* low_latency: lines since the last vertical sync or the lock */
    int field_guessed;     /* the field runs without one: take the next as it comes */
    int low_halves;        /* halves of the last line at the level of the sync, see find_weak_vsync(): 1 first, 2 second */
    int len_k[2];          /* measured field length (lines) per parity, flywheel close point */
    uint32_t relocks;      /* re-locks to a shifted line phase (capture glitches) */
    uint32_t bad_fields;
} cvbs_decoder_t;

int cvbs_decoder_init(cvbs_decoder_t *d, int32_t fs_hz, cvbs_standard_t std,
                      cvbs_frame_cb cb, void *user);
/* Hand the drawing to somebody else, or take it back with NULL. */
void cvbs_decoder_set_jobs(cvbs_decoder_t *d, cvbs_job_cb on_job);
const int16_t *cvbs_sine_q14(void); /* 257 values, for cvbs_job_draw() */
void cvbs_decoder_set_low_latency(cvbs_decoder_t *d, int enable, cvbs_line_cb on_line);
void cvbs_decoder_process(cvbs_decoder_t *d, const int16_t *v, int n);

#endif
