/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fmem_page: read one 4 KB page from /dev/fmem.
 * Usage: fmem_page HEX_PAGE_ADDR -> hex dump to stdout.
 * The driver serves 4 KB pages; byte reads fail, and DSP DTCM addresses
 * reboot the goggles [C, 2026-12-27]: never point this at 0xF9xxxxxx.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    uint8_t page[4096];
    uint32_t base;
    char *end = NULL;
    int fd, i;
    ssize_t r;

    if (argc != 2) {
        fprintf(stderr, "usage: %s HEX_PAGE_ADDR\n", argv[0]);
        return 2;
    }
    errno = 0;
    base = (uint32_t)strtoul(argv[1], &end, 16);
    if (errno != 0 || end == NULL || *end != 0 || (base & 4095u) != 0u) {
        fprintf(stderr, "address must be 4 KB aligned hex\n");
        return 2;
    }
    fd = open("/dev/fmem", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open: %s\n", strerror(errno));
        return 1;
    }
    if (lseek(fd, (off_t)base, SEEK_SET) == (off_t)-1) {
        fprintf(stderr, "lseek: %s\n", strerror(errno));
        return 1;
    }
    r = read(fd, page, sizeof(page));
    close(fd);
    if (r != (ssize_t)sizeof(page)) {
        fprintf(stderr, "short read %zd\n", r);
        return 1;
    }
    for (i = 0; i < (int)sizeof(page); i += 16) {
        int j;
        printf("%08x ", base + (uint32_t)i);
        for (j = 0; j < 16; j++)
            printf("%02x ", page[i + j]);
        printf("\n");
    }
    return 0;
}
