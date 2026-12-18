/* SPDX-License-Identifier: GPL-2.0-only */
/* Model the viewer's rotating handoff, not the HAL. Alternating fields
 * replace one Y parity and all UV rows. Compare each result outside timing. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { W = 720, H = 480, Y = W*H, UV = Y/2, FIELDS = 120 };
static uint8_t src[Y+UV], dst[3][Y+UV];

static int64_t ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec*1000000000 + t.tv_nsec;
}

static int run(int buffers, int partial)
{
    int64_t elapsed = 0;
    unsigned long bytes = 0;
    memset(src, 0, sizeof(src));
    memset(dst, 0, sizeof(dst));
    for (int f = 0; f < FIELDS; ++f) {
        uint8_t *p = dst[f % buffers];
        for (int y = f % 2; y < H; y += 2)
            memset(src + y*W, f+1, W);
        memset(src + Y, 128+f, UV);
        int64_t t = ns();
        /* With two or more fields since last use, both parities changed. */
        if (partial && buffers == 1) {
            for (int y = f % 2; y < H; y += 2)
                memcpy(p + y*W, src + y*W, W);
            bytes += Y/2;
        } else {
            memcpy(p, src, Y);
            bytes += Y;
        }
        memcpy(p + Y, src + Y, UV);
        elapsed += ns() - t;
        bytes += UV;
        if (memcmp(src, p, sizeof(src))) return 1;
    }
    printf("buffers=%d partial=%d bytes/field=%lu us/field=%.1f\n",
           buffers, partial, bytes/FIELDS, elapsed/(1000.0*FIELDS));
    return 0;
}

int main(void)
{
    return run(1, 0) || run(1, 1) || run(3, 0) || run(3, 1);
}
