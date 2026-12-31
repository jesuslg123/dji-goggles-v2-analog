/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * venc_look: reads ONE word of the goggles' video encoder, the picture size at 0xFD208400. Never writes.
 *
 * It may restart the goggles: nobody has read this block from Linux before. Needs the person's go-ahead for
 * exactly this. Use it through venc_look.sh; the steps are in docs/dvr.md.
 */
#define _FILE_OFFSET_BITS 64 /* the address is above 2 GB */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef VENC_MEM /* the test puts a file here */
#define VENC_MEM "/dev/mem"
#define VENC_PAGE 0xFD208000u
#endif
#define VENC_SIZE 0x400u

_Static_assert(sizeof(off_t) == 8, "the address would become negative");

int main(int argc, char **argv)
{
    const volatile uint32_t *page;
    uint32_t v;
    int fd;

    if (argc != 2 || strcmp(argv[1], "--read-once") != 0) {
        fprintf(stderr, "Reads one word of the video encoder. MAY RESTART THE GOGGLES.\nusage: venc_look --read-once\n");
        return 2;
    }
    fd = open(VENC_MEM, O_RDONLY | O_SYNC);
    if (fd < 0) {
        perror(VENC_MEM);
        return 1;
    }
    page = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, (off_t)VENC_PAGE);
    if (page == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    printf("reading 0x%08x\n", VENC_PAGE + VENC_SIZE); /* the last line if it hangs here */
    fflush(stdout);
    sync();
    v = page[VENC_SIZE / 4];
    printf("value 0x%08x: ", v);
    if (v == 0x02c801e0u || v == 0x02c80240u)
        printf("712x%u, the size DJI records AV IN with. Linux can read the encoder\n", v & 0xffffu);
    else if (v == 0 || v == 0xffffffffu)
        printf("no answer to use: the block may be off, or closed to Linux\n");
    else
        printf("%ux%u if it is a picture size\n", v >> 16, v & 0xffffu);
    return 0;
}
