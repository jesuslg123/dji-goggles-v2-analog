/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ANALOG_BIG_VIEW_H
#define ANALOG_BIG_VIEW_H
/* The size of the bigger picture and the text above it. No file with the size: the picture is as always. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cvbs_big.h"

/* A size of 50, 60 ... 100 %, or `otherwise` if the file has none. */
static inline int big_read(const char *path, int otherwise)
{
    int percent = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d", &percent) != 1)
            percent = 0;
        fclose(f);
    }
    return percent >= 50 && percent <= 100 ? percent / 10 * 10 : otherwise;
}

/* A button: one step more or less. Only if the file is there, so it does nothing with the picture as always. */
static inline void big_step(const char *path, int step)
{
    int percent = big_read(path, 0) + step;
    FILE *f;
    if (percent - step == 0 || percent < 50 || percent > 100 || !(f = fopen(path, "w")))
        return;
    fprintf(f, "%d\n", percent);
    fclose(f);
}

static inline int big_size(int percent) { return (percent - 50) / 10; }

/* 0 to 5, from the lines without a sync pulse of their own among `lines`. The radio's pauses are 15 % of them. */
static inline int big_signal(uint32_t without, uint32_t lines, int locked)
{
    uint32_t good = lines && without < lines ? 100u - without * 100u / lines : 0;
    return !locked ? 0 : good >= 80 ? 5 : good >= 65 ? 4 : good >= 50 ? 3 : good >= 30 ? 2 : 1;
}

static inline void big_text(char *to, size_t bytes, const char *channel, int pal, int signal, int percent)
{
    if (strncmp(channel, "ANALOG ", 7) == 0)
        channel += 7;
    snprintf(to, bytes, "%s  %s  SIGNAL %d/5  SCALE %d%%", channel, pal ? "PAL" : "NTSC", signal, percent);
}
#endif
