/* SPDX-License-Identifier: GPL-2.0-only */
/* Time an XC4500 hook from Linux by sampling its busy flag (xc_bench_stub.py).
 *
 * busy share = samples with the flag set / samples
 * time per call = busy share * wall time / (ticks * calls)
 *
 * Preempted samples are only lost, so the share stays unbiased. Read-only. */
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

#define MAILBOX 0x0BBDF140u

struct duty {
    uint64_t samples, busy;
    uint32_t ticks;
    uint64_t ns;
};

static double call_us(const struct duty *d, unsigned calls)
{
    if (!d->samples || !d->ticks || !calls)
        return -1.0;
    return (double)d->busy / (double)d->samples * (double)d->ns / 1e3
           / ((double)d->ticks * calls);
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* A 1 ms tick that is busy for 4 calls of 25 us, sampled every 0.37 us. */
static int selftest(void)
{
    struct duty d = { 0, 0, 0, 0 };
    for (uint64_t t = 0; t < 1000000000u; t += 370) {
        d.samples++;
        d.busy += t % 1000000u < 100000u;
        d.ns = t;
    }
    d.ticks = 1000;
    double us = call_us(&d, 4);
    struct duty none = { 0, 0, 0, 0 };
    int ok = us > 24.9 && us < 25.1 && call_us(&none, 4) < 0 && call_us(&d, 0) < 0;
    printf("xc_duty selftest: %.3f us per call, %s\n", us, ok ? "passed" : "FAILED");
    return !ok;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--selftest"))
        return selftest();
    if (argc != 3) {
        fprintf(stderr, "usage: %s CALLS MILLISECONDS | --selftest\n", argv[0]);
        return 2;
    }
    unsigned calls = (unsigned)strtoul(argv[1], NULL, 0);
    uint64_t limit = strtoull(argv[2], NULL, 0) * 1000000u;
    long page = sysconf(_SC_PAGESIZE);
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        perror("open /dev/mem");
        return 1;
    }
    off_t base = MAILBOX & ~((off_t)page - 1);
    void *map = mmap(NULL, (size_t)page, PROT_READ, MAP_SHARED, fd, base);
    if (map == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return 1;
    }
    const volatile uint32_t *word =
        (const volatile uint32_t *)((const char *)map + (MAILBOX - base));
    struct duty d = { 0, 0, 0, 0 };
    uint32_t first = word[1];
    uint64_t start = now_ns();
    do {
        for (int i = 0; i < 64; i++)
            d.busy += word[0] == 1;
        d.samples += 64;
        d.ns = now_ns() - start;
    } while (d.ns < limit);
    d.ticks = word[1] - first;
    printf("samples=%llu busy=%.4f%% ticks=%u rate=%.1f Hz call=%.2f us\n",
           (unsigned long long)d.samples,
           100.0 * (double)d.busy / (double)d.samples, d.ticks,
           d.ticks * 1e9 / (double)d.ns, call_us(&d, calls));
    munmap(map, (size_t)page);
    close(fd);
    return 0;
}
