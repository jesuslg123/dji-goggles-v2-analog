/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The picture drawn from line jobs (src/cvbs_line_draw.c) against the one the decoder draws itself. With
 * NEON, colour lines must be the same byte for byte: that code is what the DSP has to match.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main

static cvbs_decoder_t own, jobs;
static cvbs_job_state_t state;
static uint8_t frame[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT], uv[CVBS_OUT_WIDTH * CVBS_OUT_MAX_HEIGHT / 2];
static long n_color, n_mono, n_copy, n_pair, n_comb;

static void on_job(const cvbs_line_job_t *j, const int16_t *sample, void *user)
{
    /* Only the samples that the job may read: anything else is a fault for the address checker. */
    enum { N = CVBS_JOB_BEFORE + CVBS_JOB_SAMPLES + CVBS_JOB_AFTER };
    int n = CVBS_JOB_BEFORE + j->count + CVBS_JOB_AFTER;
    int16_t *copy = malloc((size_t)(n < N ? n : N) * 2);
    (void)user;
    if (j->flags & CVBS_JOB_COPY) {
        n_copy++;
    } else {
        if (memcmp(&sample[0], &jobs.ring[j->t & RING_MASK], 2))
            fails++, printf("FAIL job time\n");
        for (int i = 0; i < n; i++)
            copy[i] = jobs.ring[(j->t - CVBS_JOB_BEFORE + (uint32_t)i) & RING_MASK];
        n_color += j->flags & CVBS_JOB_COLOR ? 1 : 0;
        n_mono += j->flags & CVBS_JOB_COLOR ? 0 : 1;
        n_comb += j->flags & CVBS_JOB_COMB ? 1 : 0;
        n_pair += j->flags & CVBS_JOB_PAIR ? 1 : 0;
    }
    cvbs_job_draw(j, copy + CVBS_JOB_BEFORE, cvbs_sine_q14(), &state, frame, uv, CVBS_OUT_WIDTH);
    free(copy);
}

static long copies, checked_rows, wrong_rows;
static void on_frame(const uint8_t *luma, int w, int h, void *user)
{
    (void)luma; (void)user;
    if (own.fields < 6) /* until both have drawn every row */
        return;
    for (int y = 0; y < h; y++) {
        const uint8_t *a = own.frame + (long)y * w, *b = frame + (long)y * w;
        checked_rows++;
        wrong_rows += memcmp(a, b, (size_t)w) != 0;
    }
    for (int y = 0; y < h / 2; y++)
        wrong_rows += memcmp(own.frame_uv + (long)y * w, uv + (long)y * w, (size_t)w) != 0;
}

int main(void)
{
    static const int rates[] = {7680000, 9600000, 10240000};
    static const double sizes[] = {0.06, 0.5, 1.0, 1.5};
    static int16_t chunk[4096];
    _Static_assert(sizeof(cvbs_line_job_t) == 64, "job size");

    for (int c = 0; c < 2 * 3 * 4 * 4; c++) {
        int ntsc = c & 1, rate = rates[c / 2 % 3], pauses = c / 6 % 2, z = c / 12 % 4;
        long n = rate / 6, fill = 0;
        interlaced = c / 48;
        n_color = n_mono = n_copy = n_pair = n_comb = checked_rows = wrong_rows = 0;
        memset(&state, 0, sizeof(state));
        cvbs_decoder_init(&jobs, rate, ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
        cvbs_decoder_init(&own, rate, ntsc ? CVBS_NTSC : CVBS_PAL, NULL, NULL);
        cvbs_decoder_set_low_latency(&jobs, 1, NULL);
        cvbs_decoder_set_low_latency(&own, 1, NULL);
        cvbs_decoder_set_jobs(&jobs, on_job);
        /* Rows that no line reached yet must agree too. */
        memcpy(frame, own.frame, sizeof(frame));
        memcpy(uv, own.frame_uv, sizeof(uv));
        srand((unsigned)c);
        for (long i = 0; i < n; i++) {
            chunk[fill++] = pauses && i % (rate / 47) < rate / 330 ? CVBS_GAP_SAMPLE
                                                                : signal_at((double)i / rate, ntsc, sizes[z]);
            if (fill == 4096 || i == n - 1) {
                uint32_t fields = own.fields;
                cvbs_decoder_process(&jobs, chunk, (int)fill);
                cvbs_decoder_process(&own, chunk, (int)fill);
                if (own.fields != fields)
                    on_frame(NULL, CVBS_OUT_WIDTH, own.height, NULL);
                fill = 0;
            }
        }
        printf("%s%s %5.2f Msps size %.2f%s: colour %ld comb %ld mono %ld copy %ld pair %ld, own %u; rows %ld wrong %ld",
               ntsc ? "NTSC" : "PAL ", interlaced ? "i" : "p", rate / 1e6, sizes[z], pauses ? " pauses" : "", n_color, n_comb, n_mono, n_copy,
               n_pair, jobs.lines_not_jobs, checked_rows, wrong_rows);
        copies += n_copy;
#ifdef CVBS_FAST
        if (wrong_rows)
            printf(" FAIL"), fails++;
#endif
        if (own.lines_rendered != jobs.lines_rendered || own.color_lines != jobs.color_lines ||
            own.fields != jobs.fields || checked_rows < 1000)
            printf(" FAIL: lines %u %u", own.lines_rendered, jobs.lines_rendered), fails++;
        puts("");
    }
    if (copies == 0)
        printf("FAIL: no row was copied\n"), fails++;
    puts(fails ? "line_jobs: FAILED" : "line_jobs: ok");
    return fails != 0;
}
