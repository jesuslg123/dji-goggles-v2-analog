/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_PUSH_STATS_H
#define ANALOG_PUSH_STATS_H
#include <stdint.h>

/* One presenter writes, the decoder samples counters once a second.
 * A successful push only means HAL acceptance, not scan-out completion. */
typedef struct {
    uint32_t accepted, failed;
} push_stats_t;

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
