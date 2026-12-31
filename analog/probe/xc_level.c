/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_level: follow the level of the radio's IQ from Linux, with the stock link search of the
 * XC4500 #0 left alone or parked, as xc_live_stub.py --park does it.
 *
 *   xc_level MS [MS_PARKED MS [CYCLES [LOW]]]
 *
 * Search on, then parked, then on again, CYCLES times. With LOW, the search is only parked once
 * a look in the parked part has an rms under LOW: this shows whether the gain stays there.
 *
 * Reads the IQ through /dev/analog_iq (analog_dma.ko) and the search state through /dev/mem. When
 * parking, it writes that one data word: 2 when it is 4, and 4 after each parked part. The radio must
 * have been tuned before, receive only. One line per look: time in us, phase, state word, rms, peak.
 */
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define DTCM_PAGE 0xF8814000u
#define STATE (0x2A0u / 4)
#define COLLECT 4u
#define REST 2u
#define RING_BYTES (360u * 1024u)
#define LOOK_BYTES 2048u
#define MAX_LOOKS 20000u

struct look { uint32_t us, state, rms10; uint16_t phase, peak; };
static struct look g_look[MAX_LOOKS];
static volatile sig_atomic_t g_quit;

static void on_signal(int sig) { (void)sig; g_quit = 1; }

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

int main(int argc, char **argv)
{
    static int16_t iq[LOOK_BYTES / 2];
    unsigned long ms[5] = {0, 0, 0, 1, 0}, one, all;
    uint32_t n = 0, k, parked = 0, last = 0;
    int go = 0;
    volatile uint32_t *dtcm;
    uint64_t start;
    int fd, mem, i, phase = 0;

    for (i = 1; i < argc && i < 6; i++)
        ms[i - 1] = strtoul(argv[i], NULL, 10);
    if (argc < 2 || argc > 6 || ms[0] > 20000 || ms[1] > 20000 || ms[2] > 20000 || ms[3] > 100 ||
        !(one = ms[0] + ms[1] + ms[2]) || !ms[3] || (all = one * ms[3]) > 20000) {
        fprintf(stderr, "usage: %s MS [MS_PARKED MS [CYCLES [LOW]]]   (20000 ms in all at most)\n",
                argv[0]);
        return 2;
    }
    fd = open("/dev/analog_iq", O_RDONLY);
    mem = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0 || mem < 0) {
        perror("open");
        return 1;
    }
    dtcm = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mem, (off_t)DTCM_PAGE);
    if (dtcm == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    start = now_us();
    while (!g_quit && n < MAX_LOOKS) {
        uint64_t us = now_us() - start;
        uint32_t at = (uint32_t)(us % (one * 1000u));
        double sum = 0;
        int peak = 0;
        phase = at < ms[0] * 1000u ? 0 : at < (ms[0] + ms[1]) * 1000u ? 1 : 2;
        if (us >= all * 1000u)
            break;
        go = phase == 1 && (go || !ms[4] || (n && last < 10u * ms[4]));
        if (go && dtcm[STATE] >> 16 == COLLECT) {
            dtcm[STATE] = REST << 16;
            parked++;
        } else if (phase != 1 && parked && dtcm[STATE] >> 16 == REST) {
            dtcm[STATE] = COLLECT << 16;
        }
        g_look[n].state = dtcm[STATE];
        if (pread(fd, iq, LOOK_BYTES, (off_t)(n * 37u % (RING_BYTES / LOOK_BYTES) * LOOK_BYTES)) !=
            (ssize_t)LOOK_BYTES)
            break;
        for (k = 0; k < LOOK_BYTES / 2; k++) {
            int v = iq[k] < 0 ? -iq[k] : iq[k];
            sum += (double)v * v;
            if (v > peak)
                peak = v;
        }
        last = (uint32_t)(10.0 * sqrt(sum / (LOOK_BYTES / 2)) + 0.5);
        g_look[n].us = (uint32_t)us;
        g_look[n].phase = (uint16_t)phase;
        g_look[n].rms10 = last;
        g_look[n].peak = (uint16_t)peak;
        n++;
        usleep(700);
    }
    if (parked && dtcm[STATE] >> 16 == REST)
        dtcm[STATE] = COLLECT << 16;
    printf("# %u looks, parked %u times, state at the end %08X\n", n, parked, dtcm[STATE]);
    for (k = 0; k < n; k++)
        printf("%u %u %X %u.%u %u\n", g_look[k].us, g_look[k].phase, g_look[k].state,
               g_look[k].rms10 / 10u, g_look[k].rms10 % 10u, g_look[k].peak);
    return n == 0;
}
