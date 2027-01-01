/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * cvbs_big.h: the bigger picture, 50 to 100 % in steps of 10.
 *
 * All sizes have the shape 3:2, for NTSC and for PAL: what 720x480 has on the panel. 100 % is 1080x720, below a strip
 * for text. A line is drawn at its final width at once, and each field fills the whole picture: the rows between two
 * lines of a field are means of both, in quarters. See docs/big-picture.md.
 */
#ifndef CVBS_BIG_H
#define CVBS_BIG_H

#include "cvbs_line_job.h"

#define CVBS_BIG_SIZES 6
#define CVBS_BIG_WIDTH 1080             /* the largest */
#define CVBS_BIG_PIXELS(size) (540 + 108 * (size))
#define CVBS_BIG_HEIGHT(size) (360 + 72 * (size))
#define CVBS_BIG_PERCENT(size) (50 + 10 * (size))
#define CVBS_BIG_SAMPLES 405            /* of a line at 7.68 Msps, in all those pixels */
#define CVBS_BIG_LUMA_ROWS 5            /* at most, for one line. The last line of a field has the most */
#define CVBS_BIG_UV_ROWS 3

/* The DSP draws a line in two parts, and rounds from the start of each. */
static const uint16_t cvbs_big_split[CVBS_BIG_SIZES] = {272, 328, 384, 440, 496, 544};

/* Rows that a line completes. part: how much of this line, in quarters; the rest is the line before it. */
typedef struct {
    uint8_t luma, uv;                   /* how many */
    uint16_t luma_row[CVBS_BIG_LUMA_ROWS], uv_row[CVBS_BIG_UV_ROWS];
    uint8_t luma_part[CVBS_BIG_LUMA_ROWS], uv_part[CVBS_BIG_UV_ROWS];
} cvbs_big_rows_t;

/* height: rows of the big picture. lines: 480 or 576. row: of this line. alone: the line before it in this field was not
 * drawn, so only the rows next to this one are written. */
static inline int cvbs_big_list(int32_t height, int32_t lines, int32_t row, int alone, int uv, uint16_t *rows, uint8_t *parts)
{
    int32_t here = row * 2 * height, all = uv ? height / 2 : height, step = (uv ? 4 : 2) * lines;
    int32_t first = (uv ? 2 : 1) * lines - height, from = here - (alone ? 2 : 4) * height, r, y;
    int n = 0;
    if (alone && row < 2)
        from = -height * 2;
    r = from < first ? 0 : (from - first) / step + 1;
    for (y = first + r * step; r < all && (y <= here || row >= lines - 2); r++, y += step) {
        rows[n] = (uint16_t)r;
        parts[n++] = alone || y > here ? 4 : (uint8_t)((y - from + height / 2) / height);
    }
    return n;
}

static inline void cvbs_big_rows(cvbs_big_rows_t *r, int size, int lines, int row, int alone)
{
    int32_t height = CVBS_BIG_HEIGHT(size);
    r->luma = (uint8_t)cvbs_big_list(height, lines, row, alone, 0, r->luma_row, r->luma_part);
    r->uv = (uint8_t)cvbs_big_list(height, lines, row, alone, 1, r->uv_row, r->uv_part);
}

/* What one line leaves for the next. */
typedef struct {
    uint8_t u[CVBS_BIG_WIDTH / 2], v[CVBS_BIG_WIDTH / 2];
    uint8_t luma[CVBS_BIG_WIDTH], uv[CVBS_BIG_WIDTH];
} cvbs_big_state_t;

/* The reference for the DSP: one line, and the rows it completes. frame points at the picture's first pixel. */
void cvbs_big_draw(const cvbs_line_job_t *job, const int16_t *sample, const int16_t *sine, cvbs_big_state_t *state,
                   int size, const cvbs_big_rows_t *rows, uint8_t *frame, uint8_t *frame_uv, int stride);

#endif
