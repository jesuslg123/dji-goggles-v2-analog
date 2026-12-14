/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * cap_fm: record N seconds of the continuous /dev/analog_fm stream into a file and report the real
 * rate. The reader thread never touches the (slow, stalling) flash: it only fills a 6 MiB RAM ring that
 * a second thread drains to the file. Decode it offline on the Mac with fm_offline. Read-only on the
 * radio; run it between `analog_tune <ch>` and `analog_tune --restore`.
 *
 *   cap_fm SECONDS OUT.raw [fs_hz=5120000]
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define RING (16u << 20)
#define ANALOG_FM_INFO_OFFSET 0x7FFF0000LL
static uint8_t *g_ring;
static volatile size_t g_wr, g_rd; /* monotonically increasing byte counters */
static volatile int g_done;
static int g_ofd;
static size_t g_lost;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void *writer(void *a)
{
    (void)a;
    for (;;) {
        size_t wr = g_wr, rd = g_rd;
        if (wr == rd) {
            if (g_done)
                break;
            usleep(2000);
            continue;
        }
        size_t o = rd % RING, n = wr - rd;
        if (n > RING - o)
            n = RING - o;
        if (n > 262144)
            n = 262144;
        if (write(g_ofd, g_ring + o, n) != (ssize_t)n)
            break;
        __sync_synchronize();
        g_rd = rd + n;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    double secs = argc > 1 ? atof(argv[1]) : 3.0;
    const char *out = argc > 2 ? argv[2] : "/tmp/fm.raw";
    double fs = argc > 3 ? atof(argv[3]) : 0.0;
    uint32_t qfs = 0;
    uint8_t buf[65536];
    size_t n = 0;
    uint32_t reads = 0, eagain = 0;
    int fd = open("/dev/analog_fm", O_RDONLY);
    double t0, t1;
    struct rusage ru;
    pthread_t th;

    g_ring = malloc(RING);
    g_ofd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0 || g_ofd < 0 || !g_ring) {
        perror("open/malloc");
        return 1;
    }
    if (pread64(fd, &qfs, sizeof(qfs), ANALOG_FM_INFO_OFFSET) == (ssize_t)sizeof(qfs) && qfs >= 3000000u)
        fs = (double)qfs;
    else if (fs <= 0.0)
        fs = 5120000.0;
    pthread_create(&th, NULL, writer, NULL);
    t0 = now_ms();
    while (now_ms() - t0 < secs * 1000.0) {
        ssize_t got = read(fd, buf, sizeof buf);
        if (got <= 0) {
            eagain++;
            continue;
        }
        n += (size_t)got;
        reads++;
        if (g_wr + (size_t)got - g_rd > RING) {
            g_lost += (size_t)got; /* flash too slow: would corrupt the stream, drop instead */
            continue;
        }
        {
            size_t o = g_wr % RING, c = (size_t)got;
            if (c > RING - o)
                c = RING - o;
            memcpy(g_ring + o, buf, c);
            if (c < (size_t)got)
                memcpy(g_ring, buf + c, (size_t)got - c);
            __sync_synchronize();
            g_wr += (size_t)got;
        }
    }
    t1 = now_ms();
    close(fd);
    g_done = 1;
    pthread_join(th, NULL);
    getrusage(RUSAGE_SELF, &ru);
    printf("cap_fm: %zu B in %.3f s = %.2f MB/s (exp %.2f) reads=%u eagain=%u ram_ring_lost=%zu utime=%ld.%06lds stime=%ld.%06lds\n",
           n, (t1 - t0) / 1e3, (double)n / ((t1 - t0) * 1e3), fs * 2.0 / 1e6, reads, eagain, g_lost,
           (long)ru.ru_utime.tv_sec, (long)ru.ru_utime.tv_usec, (long)ru.ru_stime.tv_sec,
           (long)ru.ru_stime.tv_usec);
    close(g_ofd);
    return 0;
}
