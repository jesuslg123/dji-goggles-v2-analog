/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Slots for the second XC4500 from the real decoder and made-up video: FROM COUNT PAUSES PAL, for
 * probe/test_xc_draw_loop.py: which jobs are accepted, and the rows that cvbs_job_draw() makes of them.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main
#include "xc_draw.h"

static cvbs_decoder_t dec;
static cvbs_job_state_t state;
static uint8_t frame[XC_DRAW_FRAME_BYTES];
static uint32_t number, refused, kinds[8];
static uint32_t from, count, top; /* NTSC: 480 rows in the middle of 576. PAL: all */

/* Bytes, as in the records of the first XC4500 (include/xc_feed.h). */
static int16_t video(int16_t v) { return (int16_t)((v >> 8) * 256); }

static void on_job(const cvbs_line_job_t *j, const int16_t *sample, void *user)
{
    enum { N = 10 + XC_DRAW_COUNT + 30 };
    int16_t *copy = malloc(N * sizeof(*copy)); /* the promised samples only, for the address checker */
    xc_draw_slot_t slot;
    int i;
    (void)user, (void)sample;
    memset(&slot, 0, sizeof(slot));
    for (i = 0; i < N && !(j->flags & CVBS_JOB_COPY); i++)
        copy[i] = dec.ring[(j->t - 10u + (uint32_t)i) & RING_MASK];
    if (xc_draw_pack(&slot, j, copy + 10, cvbs_sine_q14(), number + 1u - from, XC_DRAW_FRAMES_PHYS, top)) {
        number++;
        kinds[j->flags & 7]++;
        cvbs_job_draw(j, copy + 10, cvbs_sine_q14(), &state, frame + top * XC_DRAW_STRIDE,
                      frame + XC_DRAW_STRIDE * (XC_DRAW_ROWS + top / 2), XC_DRAW_STRIDE);
        if (number == from) /* what the DSP starts with */
            fwrite(frame, 1, sizeof(frame), stdout), fwrite(&state, 1, sizeof(state), stdout);
        if (number > from && number <= from + count)
            fwrite(&slot, 1, sizeof(slot), stdout);
        if (number == from + count)
            fwrite(frame, 1, sizeof(frame), stdout);
    } else {
        refused++;
    }
    free(copy);
}

/* Lines that the DSP code is not made for, and rows or frames outside the shared memory. */
static void check_refusals(void)
{
    static const int16_t sample[10 + XC_DRAW_COUNT + 30];
    static xc_draw_slot_t slot;
    const uint32_t good = XC_DRAW_FRAMES_PHYS, last = good + (XC_DRAW_FRAMES - 1u) * XC_DRAW_FRAME_BYTES;
    int k;
    for (k = 0; k < 16; k++) {
        cvbs_line_job_t j = {.flags = CVBS_JOB_COLOR, .row = 575, .step = XC_DRAW_STEP, .count = XC_DRAW_COUNT,
                             .notch_apart = 1, .image_apart = XC_DRAW_IMAGE};
        uint32_t to = good, first = 0;
        if (k == 1) to = last;
        if (k == 2) j.image_apart = 0;
        if (k == 3) j.flags = CVBS_JOB_COPY, j.step = 0;
        if (k == 4) j.step++;
        if (k == 5) j.count--;
        if (k == 6) j.sub = -1;
        if (k == 7) j.sub = 65536;
        if (k == 8) j.notch_apart = 2;
        if (k == 9) j.image_apart = 6;
        if (k == 10) j.row = 576;
        if (k == 11) to = good - 64u;
        if (k == 12) to = last + 64u;
        if (k == 13) to = good + 32u;
        if (k == 14) first = 2;
        if (k == 15) j.row = 100, first = 47;
        if (xc_draw_pack(&slot, &j, sample + 10, cvbs_sine_q14(), 1, to, first) != (k < 4))
            fprintf(stderr, "FAIL refusal %d\n", k), exit(2);
    }
}

int main(int argc, char **argv)
{
    static int16_t chunk[512];
    int pauses = argc > 3 && atoi(argv[3]), pal = argc > 4 && atoi(argv[4]), fill = 0, i;
    from = argc > 1 ? (uint32_t)atoi(argv[1]) : 300;
    count = argc > 2 ? (uint32_t)atoi(argv[2]) : 20;
    _Static_assert(sizeof(xc_draw_slot_t) == 768, "slot size");
    check_refusals();
    interlaced = 1;
    top = pal ? 0 : 48;
    cvbs_decoder_init(&dec, 7680000, pal ? CVBS_PAL : CVBS_NTSC, NULL, NULL);
    cvbs_decoder_set_low_latency(&dec, 1, NULL);
    cvbs_decoder_set_jobs(&dec, on_job);
    for (i = 0; i < 7680000 / 3 && number < from + count; i++) {
        chunk[fill++] = pauses && i % (7680000 / 47) < 7680000 / 330 ? CVBS_GAP_SAMPLE
                                                                     : video(signal_at((double)i / 7680000, !pal, 1.0));
        if (fill == 512) {
            cvbs_decoder_process(&dec, chunk, fill);
            fill = 0;
        }
    }
    fprintf(stderr, "jobs %u refused %u not jobs %u copies %u mono %u colour %u comb %u\n", number, refused,
            dec.lines_not_jobs, kinds[1], kinds[0], kinds[2], kinds[6]);
    return number < from + count;
}
