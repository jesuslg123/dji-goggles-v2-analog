/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Save what core #0 sends while the video runs, to work on the picture offline: every record whole, 96 bytes (64 samples
 * at 7.68 Msps, header, two IQ samples), 11.5 MB/s. Only reads the record ring. One thread copies, one writes the file.
 * usage: feed_record FILE [SECONDS]   (1 to 30, default 20)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "xc_feed.h"

enum { BLOCK = 8192, BLOCKS = 6 }; /* records in a block (0.8 MB, 68 ms), blocks in between */

static uint32_t buffer[BLOCKS][BLOCK * sizeof(xc_feed_record_t) / 4] __attribute__((aligned(64)));
static volatile uint32_t filled, saved;
static volatile int ended, failed;
static int out;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* sync_file_range: this Android has no function for it. Without it the pages wait, which is only less good. */
static void send(off_t at, size_t size)
{
#if defined(__arm__)
    syscall(__NR_arm_sync_file_range, out, 2 /* WRITE */, (long)at, 0L, (long)size, 0L);
#else
    (void)at;
    (void)size;
#endif
}

static void *writer(void *unused)
{
    off_t at = 0;
    (void)unused;
    for (;;) {
        if (saved == filled) {
            if (ended && saved == filled)
                return NULL;
            usleep(3000);
            continue;
        }
        __sync_synchronize();
        const char *p = (const char *)buffer[saved % BLOCKS];
        size_t left = sizeof(buffer[0]);
        while (left) {
            ssize_t n = write(out, p, left);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                failed = 1;
                return NULL;
            }
            p += n;
            left -= (size_t)n;
        }
        /* There is little memory: send it to the disk now, and drop what has arrived there. */
        send(at, sizeof(buffer[0]));
        if (at >= (off_t)(4 * sizeof(buffer[0])))
            posix_fadvise(out, 0, at - (off_t)(4 * sizeof(buffer[0])), POSIX_FADV_DONTNEED);
        at += sizeof(buffer[0]);
        __sync_synchronize();
        saved++;
    }
}

static void copy(uint32_t *to, const volatile void *from)
{
#if defined(__arm__)
    __asm__ volatile("vldmia %0, {d0-d11}\n\tvstmia %1, {d0-d11}" : : "r"(from), "r"(to)
                     : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "memory");
#else
    for (int i = 0; i < 24; i++)
        to[i] = ((const volatile uint32_t *)from)[i];
#endif
}

int main(int argc, char **argv)
{
    int seconds = argc > 2 ? atoi(argv[2]) : 20, fd = open("/dev/mem", O_RDONLY | O_SYNC);
    uint32_t next, in = 0, wrong = 0, lost = 0, most = 0, want;
    uint8_t *m = fd < 0 ? MAP_FAILED : mmap(NULL, XC_FEED_MAP_BYTES, PROT_READ, MAP_SHARED, fd, XC_FEED_PHYS);
    pthread_t thread;
    double begin, last;

    if (argc < 2 || seconds < 1 || seconds > 30 || m == MAP_FAILED)
        return puts("usage: feed_record FILE [SECONDS]"), 2;
    out = open(argv[1], O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (out < 0)
        return perror(argv[1]), 1;
    const volatile xc_feed_record_t *records = (const volatile xc_feed_record_t *)(const void *)m;
    const volatile uint32_t *count = (const volatile uint32_t *)(const void *)(m + XC_FEED_COUNT_OFF);
    memset(buffer, 0, sizeof(buffer));
    pthread_create(&thread, NULL, writer, NULL);
    want = (uint32_t)seconds * (XC_FEED_FS_HZ / XC_FEED_VIDEO) / BLOCK;
    next = *count - 2u;
    begin = last = now();
    while (filled < want && !failed && now() - last < 1.0) {
        uint32_t ready = *count - 1u, behind = ready - next;
        if (behind > most)
            most = behind;
        if (behind > XC_FEED_RECORDS - 512u) { /* too late: go on with newer ones */
            lost += behind - XC_FEED_RECORDS / 2u;
            next += behind - XC_FEED_RECORDS / 2u;
        }
        if (next == ready || filled - saved >= BLOCKS) {
            usleep(1000);
            continue;
        }
        last = now();
        for (uint32_t n = 0; next != ready && n < 1024u; n++, next++) {
            uint32_t *to = buffer[filled % BLOCKS] + in * (sizeof(xc_feed_record_t) / 4);
            copy(to, &records[next % XC_FEED_RECORDS]);
            wrong += to[19] != next; /* the header's count */
            if (++in == BLOCK) {
                in = 0;
                __sync_synchronize();
                filled++;
                next++;
                break; /* the next block may still be in use */
            }
        }
    }
    double span = now() - begin;
    ended = 1;
    pthread_join(thread, NULL);
    fsync(out);
    close(out);
    printf("%u records in %.2f s, %u lost, %u wrong, most behind %u of %u%s\n", saved * BLOCK, span, lost, wrong, most, XC_FEED_RECORDS,
           failed ? ", WRITING FAILED" : filled < want ? ", THE DSP STOPPED" : "");
    return failed || filled < want || lost || wrong;
}
