/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * How much of the decoder's time is drawing? Decodes the same made-up video three times: drawing, only
 * writing line jobs, and only following the sync (no jobs either). Touches no device: no radio, no screen.
 * CPU time of this thread, so other programs disturb it little. Prints ms of CPU per second of video.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main
#include <time.h>

enum { RATE = 7680000, SAMPLES = RATE / 10, CHUNK = 7680, TURNS = 5 };
static int16_t video[SAMPLES];
static cvbs_line_job_t queue[256];
static unsigned jobs;

static void on_job(const cvbs_line_job_t *job, const int16_t *sample, void *user)
{
    (void)sample; (void)user;
    ((volatile cvbs_line_job_t *)queue)[jobs++ & 255] = *job;
}

static double cpu_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

int main(void)
{
    static const char *names[] = {"draws every line", "writes jobs", "sync only"};
    double best[3] = {1e9, 1e9, 1e9};
    long i;
    int turn, how;

    interlaced = 1;
    for (i = 0; i < SAMPLES; i++)
        video[i] = signal_at((double)i / RATE, 1, 1.0);
    for (turn = 0; turn < TURNS; turn++) {
        for (how = 0; how < 3; how++) {
            double t;
            cvbs_decoder_init(&fast, RATE, CVBS_NTSC, NULL, NULL);
            cvbs_decoder_set_low_latency(&fast, 1, NULL);
            if (how == 1)
                cvbs_decoder_set_jobs(&fast, on_job);
            fast.skip_render = how == 2;
            jobs = 0;
            t = cpu_ms();
            for (i = 0; i < SAMPLES; i += CHUNK)
                cvbs_decoder_process(&fast, video + i, CHUNK);
            t = (cpu_ms() - t) * RATE / SAMPLES;
            if (t < best[how])
                best[how] = t;
            if (turn == 0)
                printf("%s: %u lines, %u of them colour, %u jobs\n", names[how], fast.lines_rendered,
                       fast.color_lines, jobs);
        }
    }
    for (how = 0; how < 3; how++)
        printf("%-17s %7.1f ms of CPU per second of video\n", names[how], best[how]);
    return 0;
}
