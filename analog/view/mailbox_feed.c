/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mailbox_feed: stand-in for the radio, to test the live display path without a DSP.
 *
 *   mailbox_feed FILE [seconds=60] [fps=25]
 *
 * Creates FILE as a frame mailbox (include/frame_mailbox.h) and publishes test frames into it: a grey
 * ramp and checkerboard with a bright bar moving across, plus a frame counter in the top-left corner.
 * With /blackbox/analog_view.mailbox = "file:FILE", analog_view shows them live.
 * Builds for the Mac (cc) and for the goggles (build.sh does both).
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "frame_mailbox.h"

static const uint8_t digits[10][5] = { /* 3x5 font */
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
    {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}};

static void put_number(uint8_t *f, unsigned n)
{
    char s[12];
    int i, x, y, len = snprintf(s, sizeof(s), "%u", n);
    for (i = 0; i < len; i++)
        for (y = 0; y < 5; y++)
            for (x = 0; x < 3; x++) {
                int on = (digits[s[i] - '0'][y] >> (2 - x)) & 1, dy, dx;
                for (dy = 0; dy < 6; dy++)
                    for (dx = 0; dx < 6; dx++)
                        f[(size_t)(10 + y * 6 + dy) * FM_WIDTH + 10 + (i * 4 + x) * 6 + dx] = on ? 255 : 0;
            }
}

int main(int argc, char **argv)
{
    static uint8_t frame[FM_WIDTH * FM_HEIGHT];
    int seconds = argc > 2 ? atoi(argv[2]) : 60, fps = argc > 3 ? atoi(argv[3]) : 25;
    unsigned n = 0, total;
    void *box;
    int fd, x, y;
    struct timespec ts = {0, 1000000000L / (fps > 0 ? fps : 25)};

    if (argc < 2) {
        fprintf(stderr, "usage: %s FILE [seconds] [fps]\n", argv[0]);
        return 2;
    }
    fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (fd < 0 || ftruncate(fd, FM_TOTAL_BYTES) != 0) {
        perror(argv[1]);
        return 1;
    }
    box = mmap(NULL, FM_TOTAL_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (box == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    fm_init(box);
    fm_log(box, "mailbox_feed started");
    total = (unsigned)(seconds * (fps > 0 ? fps : 25));
    for (n = 0; n < total; n++) {
        int bar = (int)(n * 12u % FM_WIDTH);
        for (y = 0; y < FM_HEIGHT; y++)
            for (x = 0; x < FM_WIDTH; x++)
                frame[y * FM_WIDTH + x] = y < 192 ? (uint8_t)(x * 255 / (FM_WIDTH - 1))
                                                  : (((x / 48 + y / 48) & 1) ? 200 : 40);
        for (y = 0; y < FM_HEIGHT; y++)
            for (x = bar; x < bar + 24 && x < FM_WIDTH; x++)
                frame[y * FM_WIDTH + x] = 255;
        put_number(frame, n);
        fm_publish(box, frame, FM_WIDTH, FM_HEIGHT);
        fm_beat(box);
        fm_stats(box, n, 0, 0, 0);
        nanosleep(&ts, NULL);
    }
    fm_log(box, "mailbox_feed done");
    return 0;
}
