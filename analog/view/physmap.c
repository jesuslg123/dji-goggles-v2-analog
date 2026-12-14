/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * physmap: read-only check that Linux can mmap a physical region of the modem DDR.
 * Usage: physmap /dev/mem|/dev/fmem HEXADDR LEN [bench] [nosync]
 *   bench: time 10 memcpy copies of the region into RAM; nosync: open without O_SYNC (cached).
 * Prints a checksum and the first 32 bytes; compare with `busybox dd if=/dev/fmem ...`.
 * Only use addresses known to be safe to read (the sdrs_log dump regions).
 */
#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int fd, i;
    unsigned long long addr;
    unsigned long len;
    uint8_t *p;
    uint32_t sum = 0;

    int bench = 0, nosync = 0;
    for (i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "bench"))
            bench = 1;
        if (!strcmp(argv[i], "nosync"))
            nosync = 1;
    }
    if (argc < 4) {
        fprintf(stderr, "usage: %s DEV HEXADDR LEN\n", argv[0]);
        return 2;
    }
    addr = strtoull(argv[2], NULL, 16);
    len = strtoul(argv[3], NULL, 0);
    if (addr & 0xfff) {
        fprintf(stderr, "address must be 4 KB aligned\n");
        return 2;
    }
    fd = open(argv[1], nosync ? O_RDONLY : (O_RDONLY | O_SYNC));
    if (fd < 0) {
        perror(argv[1]);
        return 1;
    }
    p = mmap64(NULL, len, PROT_READ, MAP_SHARED, fd, (off64_t)addr);
    if (p == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    if (bench) {
        struct timespec a, b;
        uint8_t *dst = malloc(len);
        int r;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (r = 0; r < 10; r++) {
            memcpy(dst, p, len);
            __asm__ volatile("" : : "r"(dst) : "memory"); /* keep the copy */
            sum += dst[r * 4093 % len];
        }
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("memcpy %s: %.1f MB/s\n", nosync ? "cached" : "O_SYNC",
               10.0 * len / 1e6 / ((b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9));
        free(dst);
    }
    for (i = 0; i < (int)len; i++)
        sum = sum * 31 + p[i];
    printf("%s 0x%llx len %lu checksum %08x first:", argv[1], addr, len, sum);
    for (i = 0; i < 32 && i < (int)len; i++)
        printf(" %02x", p[i]);
    printf("\n");
    munmap(p, len);
    close(fd);
    return 0;
}
