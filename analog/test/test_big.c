/* SPDX-License-Identifier: GPL-2.0-only */
/* The rows of the bigger picture: each is written once per field, near its place, and all numbers fit the slot. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvbs_big.h"

static int failed;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

/* Where a row of the picture is in the lines, times 2 * height: as the middle of its pixels. */
static int place(int r, int uv, int lines, int height) { return (uv ? 4 * r + 2 : 2 * r + 1) * lines - height; }

static void field(int size, int lines, int parity, int gap_from, int gap_to)
{
    int height = CVBS_BIG_HEIGHT(size), seen[2][720] = {{0}}, row, k, uv, drawn = 0, worst = 0;
    for (row = parity; row < lines; row += 2) {
        cvbs_big_rows_t r;
        int alone = row < 2 || (row - 2 >= gap_from && row - 2 < gap_to);
        if (row >= gap_from && row < gap_to)
            continue;
        cvbs_big_rows(&r, size, lines, row, alone);
        CHECK(r.luma <= CVBS_BIG_LUMA_ROWS && r.uv <= CVBS_BIG_UV_ROWS);
        for (uv = 0; uv < 2; uv++)
            for (k = 0; k < (uv ? r.uv : r.luma); k++) {
                int at = uv ? r.uv_row[k] : r.luma_row[k], part = uv ? r.uv_part[k] : r.luma_part[k];
                int y = place(at, uv, lines, height), shown = row * 2 * height - (4 - part) * height;
                CHECK(at < (uv ? height / 2 : height) && part <= 4 && (!alone || part == 4));
                seen[uv][at]++;
                drawn++;
                if (abs(y - shown) > worst && !alone && y <= row * 2 * height)
                    worst = abs(y - shown);
            }
    }
    CHECK(worst <= (height + 1) / 2);       /* an eighth of the way between two lines of the field */
    for (uv = 0; uv < 2; uv++)
        for (k = 0; k < (uv ? height / 2 : height); k++) {
            int y = place(k, uv, lines, height), in_gap = gap_to > gap_from && y > (gap_from - 2) * 2 * height && y <= (gap_to + 1) * 2 * height;
            CHECK(seen[uv][k] == 1 || (in_gap && seen[uv][k] == 0));
        }
    CHECK(gap_to > gap_from || drawn == height * 3 / 2);
}

int main(void)
{
    int size, lines, parity;
    for (size = 0; size < CVBS_BIG_SIZES; size++) {
        CHECK(CVBS_BIG_PIXELS(size) * 2 == CVBS_BIG_HEIGHT(size) * 3);
        CHECK(CVBS_BIG_PIXELS(size) == CVBS_BIG_WIDTH * CVBS_BIG_PERCENT(size) / 100);
        CHECK(CVBS_BIG_HEIGHT(size) % 4 == 0 && cvbs_big_split[size] % 8 == 0);
        for (lines = 480; lines <= 576; lines += 96)
            for (parity = 0; parity < 2; parity++) {
                field(size, lines, parity, 0, 0);
                field(size, lines, parity, 100, 130);
                field(size, lines, parity, 100 + parity, 102 + parity);
                field(size, lines, parity, 0, 40);
            }
    }
    puts(failed ? "big picture rows FAILED" : "big picture rows passed");
    return failed;
}
