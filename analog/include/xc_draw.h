/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_draw.h: hand the lines of the picture to the second XC4500 (probe/xc_draw_loop.py).
 *
 * Linux writes one slot per line into a ring and then the number of slots written. The DSP copies
 * the slot into its own memory, draws, and copies the finished rows to a frame that the display reads.
 * A slot is laid out as the front of the DSP's buffer, so one copy puts everything in place.
 *
 * The DSP code is made for one kind of line: 52.66 us of picture at 7.68 Msps. NTSC and PAL both are, and they
 * differ only in the numbers of the slot. xc_draw_pack() refuses all others.
 */
#ifndef XC_DRAW_H
#define XC_DRAW_H

#include <stdint.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#include "cvbs_big.h"
#include "cvbs_line_job.h"

/* Shared DDR, after the record ring of xc_feed.h. */
#define XC_DRAW_FRAMES_PHYS 0x0B9E0000u
#define XC_DRAW_FRAMES 3u
#define XC_DRAW_STRIDE 768u         /* the last 48 bytes of a row are not shown, and not kept */
#define XC_DRAW_ROWS 576u
#define XC_DRAW_FRAME_BYTES (XC_DRAW_STRIDE * XC_DRAW_ROWS * 3u / 2u)
/* The bigger picture has one frame in the same place, as wide as its largest size and black at the sides. The strip
 * for text above it is Linux's: the DSP does not write there. */
#define XC_BIG_STRIDE 1152u
#define XC_BIG_ROWS 810u
#define XC_BIG_STRIP 72u
#define XC_BIG_FRAME_BYTES (XC_BIG_STRIDE * XC_BIG_ROWS * 3u / 2u)
#define XC_BIG_TOP(size) ((XC_BIG_STRIP + (XC_BIG_ROWS - XC_BIG_STRIP - CVBS_BIG_HEIGHT(size)) / 2u) & ~1u)
#define XC_BIG_LEFT(size) ((XC_BIG_STRIDE - CVBS_BIG_PIXELS(size)) / 2u & ~15u)
#define XC_DRAW_SLOTS_PHYS 0x0BBC6000u
#define XC_DRAW_SLOTS 64u           /* 4 ms */
#define XC_DRAW_TIMES_PHYS 0x0BBD2000u /* per slot: radio timer at the start and at the end */

/* Words. Linux writes ARM, WRITTEN and STOP, and clears IDLE often. The DSP writes the rest. */
#define XC_DRAW_WORDS_PHYS 0x0BBDF180u
enum {
    XC_DRAW_EVENTS,  /* times the hook ran */
    XC_DRAW_ARM,     /* 1: the hook may start the loop. It writes 2 */
    XC_DRAW_WRITTEN, /* slots written since the loop started */
    XC_DRAW_DONE,    /* slots finished: their rows are in the frame */
    XC_DRAW_STOP,    /* 1: end the loop */
    XC_DRAW_IDLE,    /* looks without a new slot since Linux cleared it. Too many end the loop */
    XC_DRAW_BAD,     /* slots skipped: wrong number or sum */
    XC_DRAW_ENDED,   /* 1: the loop has ended */
    XC_DRAW_REFUSED  /* times the hook did not find the idle task as expected */
};

/* As the DSP code expects them: see xc_line_draw.py. */
#define XC_DRAW_STEP 36812
#define XC_DRAW_COUNT 406
#define XC_DRAW_IMAGE 7
#define XC_DRAW_BEFORE 24           /* samples in front of each half */
#define XC_DRAW_HALF 206            /* sample where the second half counts from */
#define XC_DRAW_MAGIC 0x11A106u

enum { XC_DRAW_LINE = 1, XC_DRAW_COPY = 2, XC_DRAW_BIG = 3 /* + size: see probe/xc_big_loop.py */ };

typedef struct {
    uint32_t number;                /* 1 for the first slot */
    uint32_t kind;
    uint32_t luma, other, uv;       /* physical addresses. LINE: other is a second row for the luma, or
                                     * 0. COPY: other is the row to copy */
    uint32_t sum;                   /* of the five words above and XC_DRAW_MAGIC */
    uint32_t unused[10];            /* BIG: the list of rows, see xc_draw_pack_big() */
    int32_t numbers[2][2][8];       /* the same for both units */
    int16_t phasor[2][16];          /* eight sines, eight cosines: at the start, and at CVBS_JOB_RESEED */
    int8_t sample[8][2][32];        /* per row, 32 samples of each half */
} xc_draw_slot_t;                   /* 768 bytes */

/* The line's numbers and samples. Returns 0 if the DSP cannot draw it. */
static inline int xc_draw_fill(xc_draw_slot_t *slot, const cvbs_line_job_t *job, const int16_t *sample, const int16_t *sine)
{
    int color = job->flags & CVBS_JOB_COLOR, i, k, half;
    int32_t n[10], s, c;

    if (job->step != XC_DRAW_STEP || job->count != XC_DRAW_COUNT || job->sub < 0 || job->sub > 65535 ||
        (color && (job->notch_apart != 1 || job->notch_side < 0 ||  /* the DSP needs no limit then */
                   (job->image_apart && job->image_apart != XC_DRAW_IMAGE))))
        return 0;
    /* A line without colour goes the same way with nothing taken out: neutral colour, and luma with
     * a little peaking, which cvbs_job_draw() does not add there. */
    cvbs_job_sincos(sine, 8u * job->turn, &s, &c);
    n[0] = job->blank;
    n[1] = job->gain;
    n[2] = color ? job->notch_side : 0;
    n[3] = color && job->image_apart ? job->image_side : 0;
    n[4] = color ? job->scale_cb : 0;
    n[5] = color ? job->scale_cr : 0;
    n[6] = job->sub;
    n[7] = color && (job->flags & CVBS_JOB_COMB) ? -1 : 0;
    n[8] = s;
    n[9] = c;
    for (i = 0; i < 16; i++)
        for (half = 0; half < 2; half++)
            slot->numbers[i >> 3][half][i & 7] = i < 10 ? n[i] : 0;
    for (half = 0; half < 2; half++)
        for (k = 0; k < 8; k++) {
            cvbs_job_sincos(sine, job->phase + (uint32_t)(half * CVBS_JOB_RESEED + k) * job->turn, &s, &c);
            slot->phasor[half][k] = (int16_t)s;
            slot->phasor[half][k + 8] = (int16_t)c;
        }
    /* The record's samples are bytes, so nothing is lost here. The decoder promises only the samples from
     * -10 to count + 29; the drawing does not use the others. */
    int8_t line[XC_DRAW_HALF + 256] = {0};
    for (i = -10; i < XC_DRAW_COUNT + 30; i++)
        line[XC_DRAW_BEFORE + i] = (int8_t)(sample[i] >> 8);
    for (i = 0; i < 8; i++)
        for (half = 0; half < 2; half++)
            memcpy(slot->sample[i][half], line + half * XC_DRAW_HALF + 32 * i, 32);
    return 1;
}

/* Fill a slot in ordinary memory; the caller copies it to the ring. frame: physical address. top: even, the
 * frame's row for row 0 of the picture. sample points at the sample of time job->t. Returns 0 if the DSP cannot
 * draw this line. */
static inline int xc_draw_pack(xc_draw_slot_t *slot, const cvbs_line_job_t *job, const int16_t *sample,
                               const int16_t *sine, uint32_t number, uint32_t frame, uint32_t top)
{
    uint32_t uv = frame + XC_DRAW_STRIDE * XC_DRAW_ROWS;
    uint32_t row = job->row + top;

    if (row >= XC_DRAW_ROWS || top % 2u || frame < XC_DRAW_FRAMES_PHYS || frame % 64u ||
        frame > XC_DRAW_FRAMES_PHYS + (XC_DRAW_FRAMES - 1u) * XC_DRAW_FRAME_BYTES)
        return 0;
    slot->number = number;
    slot->luma = frame + row * XC_DRAW_STRIDE;
    slot->other = frame + (row ^ 1u) * XC_DRAW_STRIDE;
    slot->uv = uv + (row >> 1) * XC_DRAW_STRIDE;
    slot->kind = XC_DRAW_COPY;
    if (!(job->flags & CVBS_JOB_COPY)) {
        if (!xc_draw_fill(slot, job, sample, sine))
            return 0;
        slot->kind = XC_DRAW_LINE;
        if (!(job->flags & CVBS_JOB_PAIR))
            slot->other = 0;
    }
    slot->sum = slot->number + slot->kind + slot->luma + slot->other + slot->uv + XC_DRAW_MAGIC;
    return 1;
}

/* The same for the bigger picture. lines: 480 or 576. alone: the line before in this field was not drawn. */
static inline int xc_draw_pack_big(xc_draw_slot_t *slot, const cvbs_line_job_t *job, const int16_t *sample,
                                   const int16_t *sine, uint32_t number, uint32_t frame, int size, int lines, int alone)
{
    /* Words of the slot for the address and the mix of each row: five of luma, then three of colour. */
    static const uint8_t to[8] = {2, 3, 4, 6, 7, 8, 9, 10}, mix[8] = {11, 12, 13, 14, 15, 34, 35, 36};
    uint32_t *word = (uint32_t *)(void *)slot, at, k;
    cvbs_big_rows_t rows;

    if (size < 0 || size >= CVBS_BIG_SIZES || (lines != 480 && lines != 576) || job->row >= lines ||
        (job->flags & CVBS_JOB_COPY) || frame % 64u || frame < XC_DRAW_FRAMES_PHYS ||
        frame > XC_DRAW_SLOTS_PHYS - XC_BIG_FRAME_BYTES || !xc_draw_fill(slot, job, sample, sine))
        return 0;
    cvbs_big_rows(&rows, size, lines, job->row, alone);
    slot->number = number;
    slot->kind = XC_DRAW_BIG + (uint32_t)size;
    slot->sum = number + slot->kind + XC_DRAW_MAGIC;
    for (k = 0; k < 8u; k++) {
        word[to[k]] = word[mix[k]] = 0;
        if (k < rows.luma) {
            at = XC_BIG_TOP(size) + rows.luma_row[k];
            word[mix[k]] = 16u * rows.luma_part[k];
        } else if (k >= CVBS_BIG_LUMA_ROWS && k < CVBS_BIG_LUMA_ROWS + rows.uv) {
            at = XC_BIG_ROWS + XC_BIG_TOP(size) / 2u + rows.uv_row[k - CVBS_BIG_LUMA_ROWS];
            word[mix[k]] = 16u * (5u + rows.uv_part[k - CVBS_BIG_LUMA_ROWS]);
        } else {
            continue;
        }
        word[to[k]] = frame + at * XC_BIG_STRIDE;
        slot->sum += word[to[k]] + word[mix[k]];
    }
    return 1;
}

/* Linux's end of the ring. */
typedef struct {
    volatile uint32_t *words;
    volatile uint8_t *slots;
    uint32_t frame, top;
    uint32_t written;
    uint32_t dropped, refused;      /* lines without a slot: ring full, or not for this DSP code */
    uint32_t seen;                  /* DONE at the last xc_draw_alive(), */
    int waiting;                    /* and whether slots were waiting then */
    int lines;                      /* 480 or 576: bigger picture, of this size. 0: dot for dot */
    int size, before;               /* before: row of the last line, or less than -1 */
} xc_draw_writer_t;

/* The hook has started the loop and it has not ended. */
static inline int xc_draw_ready(const volatile uint32_t *words)
{
    return words[XC_DRAW_ARM] == 2u && words[XC_DRAW_ENDED] == 0u && words[XC_DRAW_STOP] == 0u;
}

static inline void xc_draw_open(xc_draw_writer_t *w, volatile uint32_t *words, volatile uint8_t *slots,
                                uint32_t frame, uint32_t top)
{
    *w = (xc_draw_writer_t){.words = words, .slots = slots, .frame = frame, .top = top};
    w->written = words[XC_DRAW_WRITTEN];
}

/* From the next line on, draw the bigger picture. */
static inline void xc_draw_set_big(xc_draw_writer_t *w, int size, int lines)
{
    w->size = size;
    w->lines = lines;
    w->before = -9;                 /* the DSP forgets it when the size changes */
}

/* Returns 1 if the line has a slot, or needs none, 0 if it was left out. */
static inline int xc_draw_put(xc_draw_writer_t *w, const cvbs_line_job_t *job, const int16_t *sample,
                              const int16_t *sine)
{
    static xc_draw_slot_t slot __attribute__((aligned(16)));
    volatile uint8_t *to = w->slots + (w->written % XC_DRAW_SLOTS) * sizeof(slot);
    uint32_t i;
    int before = w->before, good;

    if (w->lines && (job->flags & CVBS_JOB_COPY))
        return 1;                   /* a line that was lost: what the last field left there stays */
    w->before = -9;
    if (w->written - w->words[XC_DRAW_DONE] >= XC_DRAW_SLOTS) {
        w->dropped++;
        return 0;
    }
    good = w->lines ? xc_draw_pack_big(&slot, job, sample, sine, w->written + 1u, w->frame, w->size, w->lines, before + 2 != job->row)
                    : xc_draw_pack(&slot, job, sample, sine, w->written + 1u, w->frame, w->top);
    if (!good) {
        w->refused++;
        return 0;
    }
    /* Whole aligned words: the ring is not cached. */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (i = 0; i < sizeof(slot); i += 16)
        vst1q_u32((uint32_t *)(uintptr_t)(to + i), vld1q_u32((const uint32_t *)&slot + i / 4u));
#else
    for (i = 0; i < sizeof(slot) / 4u; i++)
        ((volatile uint32_t *)to)[i] = ((const uint32_t *)&slot)[i];
#endif
    __sync_synchronize();
    w->words[XC_DRAW_WRITTEN] = ++w->written;
    w->before = job->row;
    return 1;
}

/* Call now and then, at least 20 ms apart. Returns 0 when the loop has ended or makes no progress. */
static inline int xc_draw_alive(xc_draw_writer_t *w)
{
    uint32_t done = w->words[XC_DRAW_DONE];
    int stuck = w->waiting && done == w->seen;
    w->seen = done;
    w->waiting = done != w->written;
    return !stuck && xc_draw_ready(w->words);
}

#endif
