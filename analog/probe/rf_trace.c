/* SPDX-License-Identifier: GPL-2.0-only */
/* Standalone RX diagnostic. Same read-only 8 KiB as hoploop.sh. Run only
 * with the scan /4 reader, after silent tuning. Caller handles restoration. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return 1000. * t.tv_sec + t.tv_nsec / 1e6;
}

/* Compact variant for short transitions. Only the two tested rates. */
static void print_configs(double t, const unsigned char *rf)
{
    printf("%.3f", t);
    for (int i = 6; i + 14 <= 8192; i += 2) {
        const unsigned char *p = rf + i;
        if ((p[1] == 60 || p[1] == 120) && !p[0] && !p[2] && !p[3] &&
            !p[4] && !p[5] && !p[6] && p[7] == 240)
            printf(" %x,%u,%u,%u,%u", i, p[-6] + 256*p[-5], p[1],
                   3186 + p[10] + 256*p[11], p[12]);
    }
    puts("");
}

int main(int argc, char **argv)
{
    int fast = argc == 2 && !strcmp(argv[1], "--fast");
    if (argc != 1 && !fast)
        return 1;
    static int16_t block[7680];
    static unsigned char rf[8192];
    int mem = open("/dev/fmem", O_RDONLY);
    int fm = open("/dev/analog_fm", O_RDONLY);
    int out = fast ? -1 : open("trace.bin", O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (mem < 0 || fm < 0 || (!fast && out < 0)) {
        perror("open");
        return 1;
    }
    double start = ms(), next = start;
    unsigned n = 0;
    while (ms() - start < 28000) {
        size_t used = 0;
        while (used < sizeof block) {
            ssize_t r = read(fm, (char *)block + used, sizeof block - used);
            if (r <= 0) {
                perror("FM read");
                return 2;
            }
            used += r;
        }
        double t = ms();
        if (t < next)
            continue;
        next = t + (fast ? 5 : 60);
        if (lseek64(mem, 0xf800a000LL, SEEK_SET) != 0xf800a000LL ||
            read(mem, rf, sizeof rf) != sizeof rf) {
            perror("RF slice");
            return 3;
        }
        if (fast) {
            print_configs(t, rf);
            continue;
        }
        double end = ms();
        if (write(out, rf, sizeof rf) != sizeof rf ||
            write(out, block, sizeof block) != sizeof block) {
            perror("trace");
            return 4;
        }
        printf("%u %.3f %.3f\n", n++, t, end);
    }
    return (!fast && close(out) != 0) || fflush(stdout) != 0;
}
