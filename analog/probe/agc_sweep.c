/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * agc_sweep.c: Measures live IQ RMS amplitude every 5 ms for 1.5 s from /dev/analog_iq
 * to quantify X1643 AGC hunting / RF dropouts at different LO offsets.
 */
#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

int main(void)
{
    int fd = open("/dev/analog_iq", O_RDONLY);
    int16_t buf[2048];
    uint32_t rms[300], sorted[300];
    int i, drops = 0, run = 0, max_run = 0;

    if (fd < 0) {
        perror("/dev/analog_iq");
        return 1;
    }

    for (i = 0; i < 300; i++) {
        ssize_t n = pread64(fd, buf, sizeof(buf), 0);
        uint64_t acc = 0;
        int k;
        if (n == (ssize_t)sizeof(buf)) {
            for (k = 0; k < 2048; k++)
                acc += (uint64_t)((int32_t)buf[k] * (int32_t)buf[k]);
            rms[i] = (uint32_t)sqrt((double)acc / 2048.0);
        } else {
            rms[i] = 0;
        }
        sorted[i] = rms[i];
        usleep(5000);
    }
    close(fd);

    qsort(sorted, 300, sizeof(uint32_t), cmp_u32);
    uint32_t med = sorted[150];
    uint32_t thresh = med / 4u;
    if (thresh < 30u) thresh = 30u;

    for (i = 0; i < 300; i++) {
        if (rms[i] < thresh) {
            drops++;
            run++;
            if (run > max_run) max_run = run;
        } else {
            run = 0;
        }
    }

    printf("IQ RMS (1.5s @ 5ms): min=%u p5=%u med=%u p95=%u max=%u | drops(<%u)=%d/300 (%.1f%%) max_run=%dms\n",
           sorted[0], sorted[15], med, sorted[285], sorted[299],
           thresh, drops, drops * 100.0 / 300.0, max_run * 5);
    return 0;
}
