/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include "frame_cycle.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s\n", #x); return 1; } } while (0)

int main(void)
{
    frame_cycle_t c = {.lock = PTHREAD_MUTEX_INITIALIZER};
    int frame[3] = {0}, display = 0, other = 0;
    cycle_begin(&c);
    for (int i = 0; i < 3; i++) {
        CHECK(cycle_choose(&c, 2) == i);
        cycle_submit(&c, i, &frame[i], &display, 6, 100);
    }
    cycle_finish(&c, &frame[1], &display, 7, 101, 0);
    cycle_finish(&c, &frame[1], &other, 6, 101, 0);
    cycle_finish(&c, &other, &display, 6, 101, 0);
    CHECK(cycle_choose(&c, 0) == -1 && cycle_stats(&c).busy == 1);
    cycle_finish(&c, &frame[1], &display, 6, 150, 0);
    cycle_finish(&c, &frame[1], &display, 6, 151, 0);
    CHECK(cycle_choose(&c, 1) == 1 && cycle_stats(&c).pending == 2);
    cycle_submit(&c, 1, &frame[1], &display, 6, 200);
    cycle_finish(&c, &frame[1], &display, 6, 0, 1);
    cycle_stats_t s = cycle_stats(&c);
    CHECK(s.returned == 1 && s.max_ns == 50 && s.total_ns == 50 && s.pending == 2);
    cycle_begin(&c);
    CHECK(cycle_stats(&c).pending == 2 && cycle_choose(&c, 2) == 1);
    cycle_finish(&c, &frame[0], &display, 6, 500, 0);
    cycle_finish(&c, &frame[2], &display, 6, 510, 0);
    s = cycle_stats(&c);
    CHECK(!s.returned && !s.pending && !s.busy && !s.total_ns);
    pthread_mutex_destroy(&c.lock);
    puts("frame cycle passed");
    return 0;
}
