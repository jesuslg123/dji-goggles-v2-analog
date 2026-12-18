/* SPDX-License-Identifier: GPL-2.0-only */
/* Deterministic host replay. Each new IQ header records the 1-based millisecond
 * of air it belongs to. Stop on the last edge, before publishing that slot. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FM_NEON_ENTER() ((void)0)
#define FM_NEON_EXIT() ((void)0)
#include "fm_slot.h"

#define IQ_DATA_OFF 0
#define END_MS 15U
#define LONG_MS 30000U
static uint32_t horizon = END_MS, early_us, pair_period, ahead;
static int burst, periodic_pause;
static uint32_t ring[3][IQ_SLOT_SAMPLES];
static uint8_t *g_iq_map = (uint8_t *)ring;
static uint32_t g_st_edge_hist[6], g_st_late_hist[4];
static uint32_t g_fm_missed, g_st_sync_fail, g_st_gap_resync;
static struct fm_neon_state g_fm_dem;
static int done, sweep;
static uint32_t cost = 600, phase, offset_us;
static unsigned trials, wrong_time, repeated, missing_ids, misplaced, reads, heads;
static uint32_t now_us, edge, pause_ms, stall_at, resume_at;
static uint32_t output[2 * LONG_MS], count, expected[END_MS];

static void advance(uint32_t us)
{
    uint32_t target = now_us + us;
    if (now_us < stall_at && target >= stall_at && target < resume_at)
        target = resume_at;
    now_us = target;
    /* The first header appears at 1 ms. Stop after five slots for pause_ms,
     * then restart at physical slot 0. Continuous runs simply wrap. */
    while (edge <= horizon) {
        uint32_t when = (edge + 1U) * 1000U;
        if (burst && edge % 20 == 7)
            when -= 1000U; /* Two genuine starts observed at the same poll. */
        if (edge < horizon && edge % 10 == 4)
            when -= early_us;
        if (now_us < when)
            break;
        uint32_t t = edge++;
        if (t >= 5 && t < 5 + pause_ms)
            continue;
        uint32_t slot = pause_ms && t >= 5 ? (t - 5 - pause_ms) % 3 : (t + phase) % 3;
        if (periodic_pause) {
            if (t % 20 >= 17)
                continue;
            slot = (t % 20) % 3;
        }
        ring[slot][0] = t + 1;
        /* Synthetic early header write. Payload IDs still advance only once
         * per slot. The next actual start updates this same head again. */
        if (pair_period && t % pair_period == (periodic_pause ? 16U : 6U) && t + 1 < horizon)
            ring[(slot + 1) % 3][1]++;
    }
}

static unsigned long long sched_clock(void) { return now_us * 1000ULL; }
static int kthread_should_stop(void)
{
    if (now_us > (horizon + 15U) * 1000U)
        abort();
    return done || now_us >= (horizon + 2U) * 1000U;
}
static int fm_readers_active(void) { return 1; }
static void usleep_range(uint32_t lo, uint32_t hi) { (void)hi; advance(lo); }
static void sleep_ns(uint32_t ns) { advance(ns < 20000U ? 20U : ns / 1000U); }
static void note_edge(unsigned long long t) { done = t >= (horizon + 1U) * 1000000ULL; }
static void fm_stats_maybe_print(void) {}
static void v7_flush_kern_dcache_area(void *p, int n) { (void)p; (void)n; heads++; }

static void emit(uint32_t id)
{
    if (count >= sizeof(output) / sizeof(*output))
        abort();
    output[count++] = id;
    if (now_us < (count + 1U) * 1000U)
        ahead++;
}

static void fm_publish_gap(uint32_t n)
{
    while (n--)
        emit(0);
}

static void fm_publish_slot(const uint8_t *src, struct fm_neon_state *st, int valid, uint32_t tail)
{
    (void)st; (void)valid; (void)tail;
    emit(*(const uint32_t *)src);
    advance(cost);
}

#include "follower.inc"

static int run(const char *name, uint32_t pause, uint32_t stall, uint32_t resume,
               int extra, int duplicate, int lost)
{
    int seen[END_MS + 2] = {0};
    int repeats = 0, missing = 0, gaps = 0;
    memset(ring, 0, sizeof(ring));
    done = 0;
    now_us = edge = count = g_fm_missed = g_st_sync_fail = g_st_gap_resync = 0;
    now_us = offset_us;
    pause_ms = pause;
    stall_at = stall;
    resume_at = resume;
    for (uint32_t t = 0; t < END_MS; t++)
        expected[t] = t >= 5 && t < 5 + pause ? 0 : t + 1;
    fm_thread_fn(NULL);
    if (!sweep) printf("%-20s", name);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t id = output[i];
        if (id > END_MS + (uint32_t)sweep)
            return 1;
        if (!id)
            gaps++;
        else if (seen[id]++)
            repeats++;
        if (!sweep) printf(" %2u", id);
    }
    for (uint32_t i = 0; i < END_MS; i++)
        missing += expected[i] && !seen[expected[i]];
    if (sweep) {
        trials++;
        wrong_time += count != END_MS;
        repeated += repeats;
        missing_ids += missing;
        for (uint32_t i = 0; i < count; i++)
            misplaced += output[i] && (i >= END_MS || output[i] != expected[i]);
        reads += heads;
        heads = 0;
        /* Legacy can be waiting for a restart at the simulation cutoff.
         * Count that truncated trace in duration and ID errors above. */
#ifdef FM_SCAN_TRIAL
        if (resume == stall && missing)
            return 1;
#endif
        return g_st_sync_fail;
    }
    printf(" | second=%u gap=%d/%u repeat=%d lost=%d delta=%+d ms\n",
           g_fm_missed, gaps, pause, repeats, missing, (int)count - (int)END_MS);
#ifdef FM_SCAN_TRIAL
    extra = duplicate = 0;
    lost = lost ? 4 : 0;
    if (lost)
        memset(expected + 4, 0, 4 * sizeof(*expected));
    if (count != END_MS || memcmp(expected, output, sizeof(expected)))
        return 1;
#endif
    return g_st_sync_fail || g_st_gap_resync || repeats != duplicate || missing != lost ||
           (int)count - (int)END_MS != extra ||
           (!extra && !duplicate && !lost && memcmp(expected, output, sizeof(expected)));
}

#ifdef FM_SCAN_TRIAL
static int long_run(uint32_t early, uint32_t period, uint32_t load)
{
    uint32_t wrong = 0, gaps = 0;
    horizon = LONG_MS;
    early_us = early;
    pair_period = period;
    cost = load;
    done = 0;
    phase = now_us = edge = count = pause_ms = stall_at = resume_at = ahead = heads = 0;
    g_st_sync_fail = g_st_gap_resync = 0;
    memset(ring, 0, sizeof(ring));
    memset(scan_masks, 0, sizeof(scan_masks));
    scan_deferred = scan_merged = scan_unconfirmed = 0;
    fm_thread_fn(NULL);
    for (uint32_t i = 0; i < count; i++) {
        gaps += !output[i];
        wrong += output[i] != ((periodic_pause && i % 20 >= 17) ? 0U : i + 1);
    }
    printf("30s: %s early=%u us pair_period=%u ms cost=%u us paired=%u slots=%u "
           "wrong=%u gaps=%u ahead=%u deferred=%u merged=%u unconfirmed=%u heads=%u\n",
           burst ? "burst" : periodic_pause ? "pause" : "regular",
           early, period, load, scan_masks[6], count, wrong, gaps, ahead,
           scan_deferred, scan_merged, scan_unconfirmed, heads);
    return scan_unconfirmed != (periodic_pause ? horizon / 20U : 0U) ||
           count != horizon || wrong || ahead || g_st_sync_fail || g_st_gap_resync ||
           ((period || burst) && (!scan_masks[6] || !scan_deferred)) ||
           (period && !periodic_pause && !scan_merged);
}
#endif

int main(void)
{
    int failed = 0;
    /* Boundaries are absolute microseconds. The fifth slot starts at 5000. */
    failed += run("continuous", 0, 0, 0, 0, 0, 0);
    failed += run("late, two fresh", 0, 5800, 7100, 0, 0, 0);
    failed += run("normal pause", 3, 0, 0, 0, 0, 0);
    failed += run("short pause", 1, 0, 0, 1, 0, 0);
    failed += run("late restart", 3, 8800, 10100, 1, 0, 0);
    failed += run("restart skips next", 1, 5800, 7100, 0, 1, 0);
    failed += run("ring overwritten", 0, 5800, 8150, 1, 1, 2);
    failed += run("slack boundary", 3, 8800, 9920, 1, 0, 0);
    failed += run("below boundary", 3, 8800, 9880, 0, 0, 0);
    sweep = 1;
    heads = 0;
    /* Start the synchronization poll at different phases. Delay a single
     * scheduling event across the fifth slot and the possible restart. */
    for (offset_us = 0; offset_us < 40; offset_us += 10)
    for (phase = 0; phase < 3; phase++)
        for (cost = 450; cost <= 900; cost += 150)
            for (uint32_t gap = 0; gap <= 5; gap++)
                for (uint32_t delay = 0; delay <= 3500; delay += 10)
                    failed += run("", gap, 5800, 5800 + delay, 0, 0, 0);
    printf("sweep: %u traces, %u duration errors, %u repeated IDs, %u lost IDs, "
           "%u misplaced IDs, %.1f header checks/trace\n",
           trials, wrong_time, repeated, missing_ids, misplaced, (double)reads / trials);
#ifdef FM_SCAN_TRIAL
    if (wrong_time || repeated || misplaced || trials != 101088)
        failed++;
    for (uint32_t load = 450; load <= 900; load += 150) {
        failed += long_run(120, 0, load);
        failed += long_run(0, 20, load);
        failed += long_run(120, 17, load);
        burst = 1;
        failed += long_run(0, 0, load);
        burst = 0;
        periodic_pause = 1;
        failed += long_run(0, 20, load);
        periodic_pause = 0;
    }
#endif
    printf("follower: %d unexpected traces (0 denotes gap in trace)\n", failed);
    return failed != 0;
}
