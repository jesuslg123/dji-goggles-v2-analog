/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mini_osd.h: Tiny 5x7 bitmap font renderer for drawing channel / status text
 * (e.g. "R1 5658MHz 60fps") directly onto an 8-bit NV12 luma plane with a 1px dark box.
 */
#ifndef MINI_OSD_H
#define MINI_OSD_H

#include <ctype.h>
#include <stdint.h>

/* 5x7 glyphs (5 columns, bit 0 = top row .. bit 6 = bottom row) for digits, A-Z, '.', ':', '-', '/', '%', '?', ' ' */
static inline const uint8_t *mini_osd_glyph(char ch)
{
    static const uint8_t g_space[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t g_dash[5]  = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t g_dot[5]   = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t g_colon[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t g_slash[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t g_percent[5] = {0x23, 0x13, 0x08, 0x64, 0x62};
    static const uint8_t g_question[5] = {0x02, 0x01, 0x51, 0x09, 0x06};
    static const uint8_t g_digits[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
        {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
        {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
        {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
        {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
        {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
        {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
        {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
        {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    };
    static const uint8_t g_alpha[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
        {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
        {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
        {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
        {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
        {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
        {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
        {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
        {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
        {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
        {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
        {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
        {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
        {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
        {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
        {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
        {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
        {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
        {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
        {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
    };
    unsigned char u = (unsigned char)toupper((unsigned char)ch);
    if (u >= '0' && u <= '9')
        return g_digits[u - '0'];
    if (u >= 'A' && u <= 'Z')
        return g_alpha[u - 'A'];
    if (u == '-')
        return g_dash;
    if (u == '.')
        return g_dot;
    if (u == ':')
        return g_colon;
    if (u == '/')
        return g_slash;
    if (u == '%')
        return g_percent;
    if (u == '?')
        return g_question;
    return g_space;
}

/* Draw `text` at (x0, y0) with integer scale `s` (e.g. 2 -> 10x14 px) onto an 8-bit luma buffer. */
static inline void mini_osd_draw(uint8_t *luma, int stride, int max_w, int max_h, int x0, int y0,
                                 int scale, const char *text)
{
    int len = 0;
    int bx0, by0, bx1, by1, x, y, i;
    if (!luma || !text || scale < 1)
        return;
    while (text[len])
        len++;
    if (len == 0)
        return;

    /* Dark background box for contrast */
    bx0 = x0 - 4;
    by0 = y0 - 3;
    bx1 = x0 + len * 6 * scale + 3;
    by1 = y0 + 7 * scale + 3;
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > max_w) bx1 = max_w;
    if (by1 > max_h) by1 = max_h;
    for (y = by0; y < by1; y++)
        for (x = bx0; x < bx1; x++)
            luma[y * stride + x] = (uint8_t)(luma[y * stride + x] >> 2);

    for (i = 0; i < len; i++) {
        const uint8_t *g = mini_osd_glyph(text[i]);
        int gx = x0 + i * 6 * scale;
        int col, row, sx, sy;
        for (col = 0; col < 5; col++) {
            uint8_t bits = g[col];
            for (row = 0; row < 7; row++) {
                if ((bits >> row) & 1u) {
                    for (sy = 0; sy < scale; sy++) {
                        int py = y0 + row * scale + sy;
                        if (py < 0 || py >= max_h)
                            continue;
                        for (sx = 0; sx < scale; sx++) {
                            int px = gx + col * scale + sx;
                            if (px >= 0 && px < max_w)
                                luma[py * stride + px] = 245;
                        }
                    }
                }
            }
        }
    }
}

#endif /* MINI_OSD_H */
