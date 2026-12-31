/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ring_period.c: Safely measures the exact DMA write cadence and ring wrap period
 * of the baseband IQ ring buffer using ONLY /dev/analog_iq (0xFAD76780..0xFADC0000).
 * Never touches memory outside the proven-safe 301,184 B window.
 *
 *   ring_period            watch ring: slots of 122,880 B (30.72 Msps)
 *   ring_period --scan     scan ring:  slots of  61,440 B (15.36 Msps, analog_tune --scan) [?]
 * A ring with that slot size shows markers A, B, C each updating every ~3 ms, B 1 ms after A.
 */
#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

int main(int argc, char **argv)
{
    const off64_t slot = (argc > 1 && strcmp(argv[1], "--scan") == 0) ? 61440 : 122880;
    int fd = open("/dev/analog_iq", O_RDONLY);
    uint8_t prevA[64], curA[64];
    uint8_t prevB[64], curB[64];
    uint8_t prevC[64], curC[64];
    const off64_t offA = 0;       /* 0xFAD76780 */
    const off64_t offB = slot;     /* +1.000 ms */
    const off64_t offC = 2 * slot; /* +2.000 ms */
    double tA[12], tB[12], tC[12];
    int nA = 0, nB = 0, nC = 0;
    double t0 = now_ms();

    if (fd < 0) {
        perror("/dev/analog_iq");
        return 1;
    }

    pread64(fd, prevA, 64, offA);
    pread64(fd, prevB, 64, offB);
    pread64(fd, prevC, 64, offC);

    while ((nA < 10 || nB < 10 || nC < 10) && (now_ms() - t0) < 200.0) {
        double t = now_ms() - t0;
        if (pread64(fd, curA, 64, offA) == 64 && memcmp(curA, prevA, 64) != 0) {
            memcpy(prevA, curA, 64);
            if (nA < 12) tA[nA++] = t;
        }
        if (pread64(fd, curB, 64, offB) == 64 && memcmp(curB, prevB, 64) != 0) {
            memcpy(prevB, curB, 64);
            if (nB < 12) tB[nB++] = t;
        }
        if (pread64(fd, curC, 64, offC) == 64 && memcmp(curC, prevC, 64) != 0) {
            memcpy(prevC, curC, 64);
            if (nC < 12) tC[nC++] = t;
        }
    }
    close(fd);

    printf("Marker A (off=0, 0xFAD76780): %d updates\n", nA);
    for (int i = 0; i < nA; i++) {
        double dt = (i > 0) ? (tA[i] - tA[i - 1]) : 0.0;
        printf("  A[%d] = %.3f ms (dt=%.3f ms -> %.0f B at one slot per ms)\n",
               i, tA[i], dt, dt * (double)slot);
    }
    printf("Marker B (off=%lld, +1.0ms): %d updates\n", (long long)offB, nB);
    for (int i = 0; i < nB; i++) {
        double dt = (i > 0) ? (tB[i] - tB[i - 1]) : 0.0;
        printf("  B[%d] = %.3f ms (dt=%.3f ms)\n", i, tB[i], dt);
    }
    printf("Marker C (off=%lld, +2.0ms): %d updates\n", (long long)offC, nC);
    for (int i = 0; i < nC; i++) {
        double dt = (i > 0) ? (tC[i] - tC[i - 1]) : 0.0;
        printf("  C[%d] = %.3f ms (dt=%.3f ms)\n", i, tC[i], dt);
    }
    return 0;
}
