#ifndef CVBS_DECODER_H
#define CVBS_DECODER_H

#include <stdint.h>

/*
 * Composite video (CVBS) decoder, luma only.
 *
 * Input: demodulated baseband video (int16, any DC offset and gain; sync tips
 * must be the most negative level). Output: 8-bit interlaced luma frames.
 *
 * - Sync slicer with adaptive levels (sync tip / blanking measured every line).
 * - Horizontal flywheel: accepts sync edges only near the predicted line start,
 *   so mid-line equalizing pulses and noise are ignored; coasts through dropouts.
 * - Vertical sync by broad-pulse detection; field parity from the phase of the
 *   first broad pulse relative to the line grid.
 * - Active video resampled to CVBS_OUT_WIDTH pixels with linear interpolation.
 *
 * Not implemented yet: colour (PAL/NTSC chroma), chroma notch, de-emphasis.
 */

#define CVBS_OUT_WIDTH 720
#define CVBS_OUT_MAX_HEIGHT 576
/*
 * Stream gap filler: a sample equal to CVBS_GAP_SAMPLE means "no signal captured here" (e.g. the
 * radio's periodic 3 ms capture pause, filled in by analog_dma.ko to keep time continuous). The
 * decoder coasts through it without slicing and leaves those rows untouched.
 */
#define CVBS_GAP_SAMPLE (-32768)
#define CVBS_UP_SRC_MAX 512 /* fast renderer: max input samples per active line */
#define CVBS_RING_BITS 12 /* 4096-sample history; must hold > 2 lines */

typedef enum {
    CVBS_PAL = 0, /* 625 lines, 64 us/line, 288 active lines per field */
    CVBS_NTSC = 1 /* 525 lines, 63.556 us/line, 240 active lines per field */
} cvbs_standard_t;

typedef void (*cvbs_frame_cb)(const uint8_t *luma, int width, int height, void *user);
typedef void (*cvbs_line_cb)(int row, const uint8_t *line, int width, void *user);

typedef struct {
    /* timing in samples, Q8 fixed point */
    int32_t line_nom_q8;
    int32_t win_q8;        /* acceptance window around the predicted edge */
    int32_t act_start_q8;  /* sync falling edge -> first active pixel */
    int32_t step_q16;      /* active length / CVBS_OUT_WIDTH, Q16 */
    int32_t tip_from, tip_to;     /* samples, sync tip measurement window */
    int32_t blank_from, blank_to; /* samples, back porch measurement window */
    int32_t hsync_min, hsync_max; /* samples, pulse width classes */
    int32_t broad_min;
    int first_k[2];        /* first active line index k per field (0 = first line after vsync) */
    int active_lines;      /* per field */
    int white_num, white_den; /* (white - blank) / (blank - sync tip): PAL 7/3, NTSC 5/2 */
    int field_k_lo, field_k_hi; /* plausible k at the next vsync (field length check) */

    /* slicer */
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
    int have_gap;         /* last_gap_t is valid */
    uint32_t gap_start_t; /* sample time of the first sample of the most recent gap run */
    uint32_t last_gap_t;  /* sample time of the most recent gap sample */
    int good_fields;      /* bit0: last field 1 valid, bit1: last field 2 valid */

    uint32_t t; /* absolute sample counter (wraps) */
    int16_t ring[1 << CVBS_RING_BITS];

    /*
     * Fast line renderer (NEON): levels/gain are applied on the input sample grid, then each group
     * of 8 output pixels takes its two neighbours from a 16-byte window with vtbl2 and blends them
     * (same single linear interpolation as the generic path). up_ok = 0 -> generic path.
     */
    int up_ok;
    int up_src_n;                                   /* input samples per active line (+2) */
    int32_t up_xstep[CVBS_OUT_WIDTH];               /* x * step_q16 */

    uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT];
    int height;
    cvbs_frame_cb on_frame;
    cvbs_line_cb on_line;
    void *user;

    /* statistics (for logs / tests) */
    uint32_t frames;
    uint32_t fields;
    uint32_t lines_rendered;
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
    int len_k[2];          /* measured field length (lines) per parity, flywheel close point */
    uint32_t relocks;      /* re-locks to a shifted line phase (capture glitches) */
    uint32_t bad_fields;
} cvbs_decoder_t;

int cvbs_decoder_init(cvbs_decoder_t *d, int32_t fs_hz, cvbs_standard_t std,
                      cvbs_frame_cb cb, void *user);
void cvbs_decoder_set_low_latency(cvbs_decoder_t *d, int enable, cvbs_line_cb on_line);
void cvbs_decoder_process(cvbs_decoder_t *d, const int16_t *v, int n);

#endif
