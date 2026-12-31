/* SPDX-License-Identifier: GPL-2.0-only */
/* Measure how busy an XC4500 is, from Linux and without running code on it.
 *
 * The V01.07 firmware (cp_X450a.bin, cp_X451a.bin) keeps in data memory the running task and
 * the event nesting level. The core is free when the level is zero and the idle
 * task runs. Event handlers log level, id, time and the interrupted address in
 * a ring. An event that interrupted the wait loop tells which task is idle.
 *
 * Short interrupt entries before an event are not counted. Read-only. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

struct core {
    uint32_t nesting;           /* 16 bits, events being handled */
    uint32_t task;              /* control block of the running task */
    uint32_t ring;              /* newest entry, then 128 entries of 3 words */
    uint32_t wait_start, wait_end;      /* the idle task branches to itself here */
};
static const struct core cores[2] = {
    { 0xF8800228u, 0xF8812AB0u, 0x11AB172Cu, 0x2582u, 0x2594u },
    { 0xF9000228u, 0xF900A968u, 0x11FB1CF4u, 0x240Cu, 0x241Eu },
};
static const struct core *core = &cores[0];
#define RING_WORDS (1 + 3 * 128)
#define TASKS 16
#define IDS 256
#define GAP_NS 20000            /* longer: Linux was preempted */

struct load {
    uint32_t task[TASKS];
    uint64_t alone[TASKS];      /* samples with no event being handled */
    uint32_t votes[TASKS];      /* events that found this task in the wait loop */
    uint64_t samples, events, busy, lost_tasks;
    uint32_t idle;              /* 0 until known */
    uint64_t last_ns, change_ns, longest_busy, longest_free;
    int was_busy, clean;
    uint32_t count[IDS], in_wait[IDS], logged, first_time, last_time;
    uint32_t seen;
};

static int task_index(struct load *l, uint32_t task)
{
    for (int i = 0; i < TASKS; i++) {
        if (l->task[i] == task)
            return i;
        if (!l->task[i]) {
            l->task[i] = task;
            return i;
        }
    }
    l->lost_tasks++;
    return -1;
}

static void sample(struct load *l, uint32_t nesting, uint32_t task, uint64_t ns)
{
    int busy = nesting || task != l->idle;
    int at = task ? task_index(l, task) : -1;
    l->samples++;
    l->events += nesting != 0;
    if (!nesting && at >= 0)
        l->alone[at]++;
    l->busy += busy;
    if (!l->last_ns || ns - l->last_ns > GAP_NS) {
        l->clean = 0;           /* the state in the gap is unknown */
        l->change_ns = ns;
    } else if (busy != l->was_busy) {
        uint64_t *best = l->was_busy ? &l->longest_busy : &l->longest_free;
        if (l->clean && ns - l->change_ns > *best)
            *best = ns - l->change_ns;
        l->clean = 1;
        l->change_ns = ns;
    }
    l->was_busy = busy;
    l->last_ns = ns;
}

/* Read the entries added since the last call. The newest one may be half
 * written, so it waits. before: task and level of the previous sample. */
static void log_events(struct load *l, const volatile uint32_t *ring,
                       uint32_t before, uint32_t level)
{
    uint32_t newest = ring[0] & 127, fresh = (newest - l->seen) & 127;
    for (uint32_t k = 0; k < fresh; k++) {
        const volatile uint32_t *e = ring + 1 + 3 * ((l->seen + k) & 127);
        uint32_t id = e[0] >> 16 & (IDS - 1), pc = e[2];
        int waiting = pc >= core->wait_start && pc < core->wait_end;
        l->count[id]++;
        l->in_wait[id] += waiting;
        if (!l->logged++)
            l->first_time = e[1];
        l->last_time = e[1];
        if (waiting && fresh == 1 && !level && before) {
            int at = task_index(l, before);
            if (at >= 0)
                l->votes[at]++;
        }
    }
    l->seen = newest;
}

static uint32_t elect(const struct load *l)
{
    uint32_t all = 0;
    int best = 0;
    for (int i = 0; i < TASKS; i++) {
        all += l->votes[i];
        if (l->votes[i] > l->votes[best])
            best = i;
    }
    /* A task switch can fall between a sample and the event. */
    return all >= 20 && l->votes[best] * 10 >= all * 9 ? l->task[best] : 0;
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static uint64_t watch(struct load *l, const volatile uint16_t *nesting,
                      const volatile uint32_t *task, const volatile uint32_t *ring,
                      uint64_t limit, uint64_t pause)
{
    uint64_t start = now_ns(), ns = start;
    uint32_t before = 0, level = 1;
    l->seen = ring[0] & 127;
    while (ns - start < limit) {
        uint32_t n = *nesting, t = *task;
        ns = now_ns();
        sample(l, n, t, ns);
        if ((ring[0] & 127) != l->seen)
            log_events(l, ring, before, level);
        before = t;
        level = n;
        while (pause && now_ns() - ns < pause)
            ;                   /* leaves the radio bus alone */
    }
    return ns - start;
}

static void report(const struct load *l, uint64_t ns)
{
    double all = l->samples ? (double)l->samples : 1.0;
    printf("samples=%llu over %.2f s, one per %.2f us\n",
           (unsigned long long)l->samples, (double)ns / 1e9, (double)ns / 1e3 / all);
    printf("handling events: %.2f%%\n", 100.0 * (double)l->events / all);
    for (int i = 0; i < TASKS && l->task[i]; i++)
        printf("task 0x%08X: %.2f%%%s\n", l->task[i], 100.0 * (double)l->alone[i] / all,
               l->task[i] == l->idle ? " (idle)" : "");
    if (l->idle)
        printf("BUSY=%.2f%%\n", 100.0 * (double)l->busy / all);
    if (l->longest_busy)        /* unknown when sampling is too slow */
        printf("longest busy=%.1f us longest free=%.1f us\n",
               (double)l->longest_busy / 1e3, (double)l->longest_free / 1e3);
    if (l->lost_tasks)
        printf("WARNING: %llu samples of unlisted tasks\n", (unsigned long long)l->lost_tasks);
    printf("events=%u, %.0f/s, radio timer %u -> %u\n", l->logged,
           l->logged * 1e9 / (double)ns, l->first_time, l->last_time);
    for (int i = 0; i < IDS; i++)
        if (l->count[i])
            printf("  id 0x%02X: %.0f/s, %.0f%% found the core waiting\n", i,
                   l->count[i] * 1e9 / (double)ns, 100.0 * l->in_wait[i] / l->count[i]);
}

/* 1 ms period: an event for 100 us, a task for 50 us, then the idle task. */
static int selftest(void)
{
    static struct load l;
    uint32_t ring[RING_WORDS] = { 0 }, before = 0x1900, level = 0, tick = 0;
    memset(&l, 0, sizeof l);
    int ok = elect(&l) == 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t idle = l.idle;
        memset(&l, 0, sizeof l);
        l.idle = idle;
        l.seen = ring[0];
        for (uint64_t t = 500000; t < 100500000; t += 500) {
            uint32_t phase = t % 1000000, n = phase < 100000;
            uint32_t task = phase >= 100000 && phase < 150000 ? 0x1800 : 0x1900;
            if (!phase) {
                uint32_t *e = ring + 1 + 3 * (++tick & 127);
                e[0] = 2 | 0x4Fu << 16;
                e[1] = tick * 1000;
                e[2] = core->wait_start + (tick & 1 ? 2 : 0);
                ring[0] = tick & 127;
            }
            sample(&l, n, task, t + 1);
            if (ring[0] != l.seen)
                log_events(&l, ring, before, level);
            before = task;
            level = n;
        }
        if (!pass)
            l.idle = elect(&l);
    }
    double busy = 100.0 * (double)l.busy / (double)l.samples;
    ok &= l.idle == 0x1900 && busy > 14.9 && busy < 15.1 && l.logged == 100
          && l.count[0x4F] == 100 && l.in_wait[0x4F] == 100
          && l.longest_busy == 150000 && l.longest_free == 850000;
    /* A hole in the samples must not count as a long busy or free time. */
    struct load gap = { .idle = 1 };
    sample(&gap, 0, 1, 1000);
    sample(&gap, 1, 1, 2000);
    sample(&gap, 1, 1, 900000);
    sample(&gap, 0, 1, 901000);
    sample(&gap, 1, 1, 903000);
    ok &= gap.longest_busy == 0 && gap.longest_free == 2000;
    /* Mixed votes must not elect a task. */
    struct load mixed = { .task = { 1, 2 }, .votes = { 60, 40 } };
    ok &= elect(&mixed) == 0;
    printf("xc_load selftest, core %d: %.2f%% busy, %s\n", (int)(core - cores), busy, ok ? "passed" : "FAILED");
    return !ok;
}

static const volatile void *map(int fd, uint32_t address)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    char *p = mmap(NULL, page, PROT_READ, MAP_SHARED, fd, (off_t)(address & ~(page - 1)));
    if (p == MAP_FAILED) {
        perror("mmap");
        exit(1);
    }
    return p + (address & (page - 1));
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--selftest")) {
        int bad = selftest();
        core = &cores[1];
        return bad | selftest();
    }
    if (argc > 1 && !strcmp(argv[1], "--core1")) {
        core = &cores[1];
        argv++;
        argc--;
    }
    unsigned long ms = argc == 2 || argc == 3 ? strtoul(argv[1], NULL, 10) : 0;
    unsigned long pause = argc == 3 ? strtoul(argv[2], NULL, 10) : 0;
    if (!ms || ms > 10000 || pause > 1000) {
        fprintf(stderr, "usage: xc_load [--core1] MILLISECONDS (up to 10000) [PAUSE_US (up to 1000)]"
                " | --selftest\n");
        return 2;
    }
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);     /* never /dev/fmem here */
    if (fd < 0) {
        perror("open /dev/mem");
        return 1;
    }
    const volatile uint16_t *nesting = map(fd, core->nesting);
    const volatile uint32_t *task = map(fd, core->task), *ring = map(fd, core->ring);
    static struct load find, l;
    watch(&find, nesting, task, ring, 500000000u, 0);
    l.idle = elect(&find);
    if (!l.idle)
        printf("idle task not identified: no BUSY figure\n");
    for (int i = 0; i < TASKS; i++)
        if (find.votes[i])
            printf("wait loop votes: task 0x%08X %u\n", find.task[i], find.votes[i]);
    report(&l, watch(&l, nesting, task, ring, ms * 1000000ull, pause * 1000ull));
    return 0;
}
