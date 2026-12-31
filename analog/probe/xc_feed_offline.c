/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xc_feed_offline: turn records saved from the XC4500 live loop into the int16 stream that
 * fm_offline reads.
 *
 *   xc_feed_offline RECORDS OUT.raw [q14|video]
 *
 * q14 records have 128 bytes of 16-bit samples, video records 64 bytes of 8-bit samples.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xc_feed.h"

int main(int argc, char **argv)
{
    /* The kernel writes q14 in this order of eight-sample vectors. */
    static const int order[8] = {0, 1, 4, 5, 2, 3, 6, 7};
    xc_feed_clock_t clock = {0};
    unsigned long n = 0, out_chunks = 0;
    int q14 = argc < 4 || !strcmp(argv[3], "q14");
    size_t head = q14 ? 128 : 64, size = head + 32;
    unsigned char rec[160];
    uint32_t first = 0;
    FILE *in, *out;

    if (argc < 3 || !(in = fopen(argv[1], "rb")) || !(out = fopen(argv[2], "wb"))) {
        fprintf(stderr, "usage: xc_feed_offline RECORDS OUT.raw [q14|video]\n");
        return 1;
    }
    while (fread(rec, 1, size, in) == size) {
        xc_feed_header_t h;
        int16_t v[64], gap[64];
        uint32_t missing, i;

        memcpy(&h, rec + head, sizeof(h));
        if (n == 0)
            first = h.count; /* a stream may have started long before */
        if (h.count != first + (uint32_t)n) {
            fprintf(stderr, "record %lu has number %u\n", n, h.count);
            return 1;
        }
        missing = xc_feed_missing(&clock, &h);
        for (i = 0; i < 64; i++)
            gap[i] = XC_FEED_GAP;
        for (i = 0; i < missing; i++)
            fwrite(gap, 2, 64, out);
        for (i = 0; i < 64; i++) {
            if (q14)
                memcpy(&v[i], rec + 2 * (8 * (uint32_t)order[i / 8] + i % 8), 2);
            else
                v[i] = (int16_t)((int8_t)rec[i] * 256);
            if (v[i] == XC_FEED_GAP)
                v[i]++;
        }
        fwrite(v, 2, 64, out);
        out_chunks += missing + 1;
        n++;
    }
    printf("records=%lu chunks=%lu (%.1f ms) missing=%u (%.1f %%) pauses=%u laps=%u\n", n,
           out_chunks, (double)out_chunks / 120.0, clock.missing,
           out_chunks ? 100.0 * clock.missing / (double)out_chunks : 0, clock.pauses, clock.laps);
    return fclose(out) != 0;
}
