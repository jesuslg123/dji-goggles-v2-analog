/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_PUSH_STATS_H
#define ANALOG_PUSH_STATS_H
#include <stdint.h>

/* One presenter writes, the decoder samples counters once a second.
 * A successful push only means HAL acceptance, not scan-out completion. */
typedef struct {
    uint32_t accepted, failed;
    /* Time of each push. A refusal for full slots comes back at once, one that gave up waiting
     * for its answer takes over 10 ms. Written and read by the presenter only. */
    uint32_t ok_us, ok_max_us, failed_us, failed_max_us, failed_slow;
} push_stats_t;

#define PUSH_SLOW_US 8000u

static inline void push_time(push_stats_t *stats, int32_t rc, uint32_t us)
{
    uint32_t *sum = rc == 0 ? &stats->ok_us : &stats->failed_us;
    uint32_t *max = rc == 0 ? &stats->ok_max_us : &stats->failed_max_us;
    *sum += us;
    if (us > *max)
        *max = us;
    if (rc != 0 && us >= PUSH_SLOW_US)
        stats->failed_slow++;
}

static inline void push_record(push_stats_t *stats, int32_t rc)
{
    uint32_t *count = rc == 0 ? &stats->accepted : &stats->failed;
    __atomic_fetch_add(count, 1u, __ATOMIC_RELAXED);
}

static inline uint32_t push_accepted(const push_stats_t *stats)
{
    return __atomic_load_n(&stats->accepted, __ATOMIC_RELAXED);
}

static inline uint32_t push_failed(const push_stats_t *stats)
{
    return __atomic_load_n(&stats->failed, __ATOMIC_RELAXED);
}
#endif
