/* SPDX-License-Identifier: GPL-2.0-only */
/* Linux's end of the ring to the second XC4500 (include/xc_draw.h), with a DSP that only counts. */
#include <stdio.h>
#include <stdlib.h>
#include "cvbs_decoder.h"
#include "xc_draw.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint32_t words[16];
static uint8_t ring[XC_DRAW_SLOTS * sizeof(xc_draw_slot_t) + 16] __attribute__((aligned(16)));

int main(void)
{
    static int16_t samples[10 + XC_DRAW_COUNT + 30];
    const int16_t *sine = cvbs_sine_q14();
    cvbs_line_job_t job = {.flags = CVBS_JOB_COLOR, .row = 7, .step = XC_DRAW_STEP, .count = XC_DRAW_COUNT, .notch_apart = 1};
    xc_draw_writer_t w;
    uint32_t k;

    for (k = 0; k < sizeof(samples) / 2; k++)
        samples[k] = (int16_t)((int)(k % 251u - 125u) * 256);
    CHECK(!xc_draw_ready(words));
    words[XC_DRAW_ARM] = 1;
    CHECK(!xc_draw_ready(words));
    words[XC_DRAW_ARM] = 2;
    CHECK(xc_draw_ready(words));
    memset(ring + sizeof(ring) - 16, 0xA5, 16);
    words[XC_DRAW_WRITTEN] = words[XC_DRAW_DONE] = 5;
    xc_draw_open(&w, words, ring, XC_DRAW_FRAMES_PHYS, 48);
    CHECK(xc_draw_alive(&w) && xc_draw_alive(&w)); /* nothing to do is no fault */

    for (k = 0; k < XC_DRAW_SLOTS; k++)
        CHECK(xc_draw_put(&w, &job, samples + 10, sine) && words[XC_DRAW_WRITTEN] == 6 + k);
    CHECK(!xc_draw_put(&w, &job, samples + 10, sine)); /* full: the oldest is not overwritten */
    CHECK(w.dropped == 1 && words[XC_DRAW_WRITTEN] == 5 + XC_DRAW_SLOTS);
    for (k = 0; k < XC_DRAW_SLOTS; k++) {
        const xc_draw_slot_t *s = (const xc_draw_slot_t *)(const void *)ring + (5 + k) % XC_DRAW_SLOTS;
        CHECK(s->number == 6 + k && s->kind == XC_DRAW_LINE && s->other == 0);
        CHECK(s->luma == XC_DRAW_FRAMES_PHYS + 55 * 768 && s->uv == XC_DRAW_FRAMES_PHYS + (576 + 27) * 768);
        CHECK(s->sum == s->number + s->kind + s->luma + s->other + s->uv + XC_DRAW_MAGIC);
        CHECK(s->sample[0][0][13] == 0 && s->sample[0][0][14] == samples[0] / 256);
        CHECK(s->sample[2][1][5] == samples[10 + 206 - 24 + 64 + 5] / 256);
    }
    CHECK(ring[sizeof(ring) - 16] == 0xA5);

    CHECK(xc_draw_alive(&w));   /* it may just have begun */
    CHECK(!xc_draw_alive(&w));  /* slots wait and none was done since */
    words[XC_DRAW_DONE]++;
    CHECK(xc_draw_alive(&w) && xc_draw_put(&w, &job, samples + 10, sine));
    job.step++;
    words[XC_DRAW_DONE]++;
    CHECK(!xc_draw_put(&w, &job, samples + 10, sine) && w.refused == 1);
    CHECK(xc_draw_alive(&w));
    words[XC_DRAW_DONE]++;
    words[XC_DRAW_ENDED] = 1;
    CHECK(!xc_draw_alive(&w));

    /* The counters go round after 2^32 lines. */
    job.step--;
    words[XC_DRAW_ENDED] = 0;
    words[XC_DRAW_WRITTEN] = words[XC_DRAW_DONE] = 0xFFFFFFFEu;
    xc_draw_open(&w, words, ring, XC_DRAW_FRAMES_PHYS, 48);
    for (k = 0; k < XC_DRAW_SLOTS; k++)
        CHECK(xc_draw_put(&w, &job, samples + 10, sine));
    CHECK(!xc_draw_put(&w, &job, samples + 10, sine) && words[XC_DRAW_WRITTEN] == 62);
    puts("xc draw writer passed");
    return 0;
}
