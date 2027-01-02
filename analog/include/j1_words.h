/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * j1_words.h: what the goggles' H.264 encoder must be told for each picture: 128 words, for its registers at
 * 0xFD208400. Only computes them. Nothing here touches the hardware.
 *
 * Where the numbers come from: DJI's own driver (cp_RTOSa.bin V01.07) was run in an emulator, for 720x480
 * at 30 pictures/s (NTSC) and 720x576 at 25 (PAL), NV12 with 768 bytes per line, a key picture each second, 4 Mbit/s.
 * Of the 128 words 11 change from picture to picture, and 7 more with the size. Never tried on the hardware.
 */
#ifndef J1_WORDS_H
#define J1_WORDS_H

#include <stdint.h>

#define J1_WORDS 128
#define J1_W 720
/* h: 480 or 576 */
#define J1_KEY_EVERY(h) ((h) == 576 ? 25u : 30u)
#define J1_QP_MIN 14
#define J1_QP_MAX 42

/* Its memory: work, then two pictures it keeps, in turns the last one and the new one. */
#define J1_KEPT_BYTES(h) ((h) == 576 ? 0x9d800u : 0x83400u)
#define J1_WORK_BYTES(h) (0x2000u + 2u * J1_KEPT_BYTES(h))
#define J1_KEPT(h, k) (0x2000u + ((k) & 1u) * J1_KEPT_BYTES(h))
#define J1_KEPT_COLOUR(h) ((h) == 576 ? 0x67800u : 0x56400u)

/* What comes before the first picture: the stream's description (SPS and PPS). */
static const uint8_t j1_head[] = {
    0, 0, 0, 1, 0x67, 0x64, 0x00, 0x32, 0xac, 0x4d, 0x01, 0x68, 0x7b, 0x4d, 0x40, 0x40, 0x40, 0x50, 0, 0, 0x03,
    0, 0x10, 0, 0, 0x03, 0x03, 0xc0, 0xf1, 0xc3, 0x2a, 0, 0, 0, 1, 0x68, 0xee, 0x3c, 0xb0};
static const uint8_t j1_head_pal[] = {
    0, 0, 0, 1, 0x67, 0x64, 0x00, 0x32, 0xac, 0x4d, 0x01, 0x68, 0x24, 0xd3, 0x50, 0x10, 0x10, 0x14, 0, 0, 0x03,
    0, 0x04, 0, 0, 0x03, 0, 0xc8, 0x3c, 0x70, 0xca, 0x80, 0, 0, 0, 1, 0x68, 0xee, 0x3c, 0xb0};

/* Addresses are physical. luma and colour: the picture. qp: 14 (best) to 42 (smallest).
 * work: J1_WORK_BYTES(h). out: room for one compressed picture. */
static inline void j1_words_for(int h, uint32_t w[J1_WORDS], uint32_t picture, int qp, uint32_t luma, uint32_t colour,
                            uint32_t work, uint32_t out, uint32_t out_bytes)
{
    static const uint32_t head[] = {
        0x02d001e0, 0, 0, 0, 0, 0, 0, 0, 0x00003035, 0, 0x00000258, 0x000001f4, 0x00000020, 0, 0, 0x00008080,
        0x00001454, 0x80244148, 0x015500ab, 0x00008c09, 0x00000010, 0x00000039, 0, 0, 0, 0, 0x00000008, 0x0000ffff,
        0x00004573, 0x24252010, 0x0fff1001, 0x07fc30bf, 0x07d9e8c8, 0x03e99fe0, 0x00016ed9, 0x00018451, 0x00000031,
        0x00000206, 0x00005c84, 0, 0x0003aa0a, 0, 0x1fffffff};
    static const uint32_t tail[] = { /* from word 91 */
        0x00000720, 0x00000720, 0x03000700, 0, 0x03000701, 0, 0x0b800702, 0, 0x06000703, 0, 0x00000004, 0,
        0x00000005, 0, 0x0b800000, 0, 0x06000000, 0, 0x0b800001, 0, 0x06000000, 0, 0x00000002, 0,
        0x00000003, 0, 0x00000004, 0, 0x00000005, 0, 0x00000006, 0, 0, 0, 0, 0, 0};
    uint32_t in_group = picture % J1_KEY_EVERY(h), key = in_group == 0, i;
    uint32_t last = picture ? work + J1_KEPT(h, picture - 1) : work, now = work + J1_KEPT(h, picture);

    for (i = 0; i < 43; i++)
        w[i] = head[i];
    for (; i < 71; i++) /* two groups of weights */
        w[i] = i < 49 || i == 61 || i == 62 || i == 67 || i == 68 ? 0x01550155 : 0x00ab00ab;
    w[71] = 0x0000ffff;
    w[72] = 0x00000106;
    w[73] = 0x023c3460;
    w[74] = 0;
    for (i = 75; i < 91; i++)
        w[i] = 1;
    for (i = 0; i < 37; i++)
        w[91 + i] = tail[i];

    if (h == 576) {
        w[0] = 0x02d00240;
        w[28] = 0x00006403;
        w[35] = 0x0001d451;
        w[36] = 0x0000003b;
        w[37] = 0x0000026b;
        w[38] = 0x00006e84;
        w[73] = 0x02aea540;
    }
    w[1] = 0x01000000u | (uint32_t)qp << 16 | !key;
    w[6] = in_group << 16 | 0x200u | key;
    w[7] = (picture & 15u) << 16 | 1u;
    w[94] = luma;
    w[96] = colour;
    w[98] = last;
    w[100] = last + J1_KEPT_COLOUR(h);
    w[106] = now;
    w[108] = now + J1_KEPT_COLOUR(h);
    w[112] = J1_KEPT_COLOUR(h);
    w[114] = w[116] = out;
    w[122] = work + 0x1000u;
    w[124] = w[125] = out_bytes;
}

/* The same for NTSC. */
static inline void j1_words(uint32_t w[J1_WORDS], uint32_t picture, int qp, uint32_t luma, uint32_t colour,
                            uint32_t work, uint32_t out, uint32_t out_bytes)
{
    j1_words_for(480, w, picture, qp, luma, colour, work, out, out_bytes);
}

/*
 * The next picture's qp, from how large the last ones were. beyond: bytes used beyond the plan, 0 at the start.
 * Slow on purpose: one step per picture, unless a picture was far too large.
 */
static inline int j1_next_qp(int qp, int32_t *beyond, uint32_t bytes, uint32_t plan)
{
    int32_t limit = (int32_t)plan * 15; /* half a second */
    *beyond += (int32_t)bytes - (int32_t)plan;
    if (*beyond < -limit)
        *beyond = -limit;
    if (*beyond > 2 * limit)
        *beyond = 2 * limit;
    if (*beyond > 0 && bytes > plan)
        qp += *beyond > limit ? 2 : 1;
    else if (*beyond < 0 && bytes < plan)
        qp--;
    return qp < J1_QP_MIN ? J1_QP_MIN : qp > J1_QP_MAX ? J1_QP_MAX : qp;
}

#endif /* J1_WORDS_H */
