/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fpv_channels.h: Standard 5.8 GHz analog FPV frequency table (Bands A, B, E, F, R, L).
 *
 * All 48 channels (5362..5945 MHz) except E4 (5645) / E7 (5925) / E8 (5945):
 * Note that cp_RTOSa.bin accepts LO frequencies in 5270..5924 MHz.
 * With the default -2 MHz LO offset, even E7 (5925 -> LO 5923 MHz) fits inside the range.
 */
#ifndef FPV_CHANNELS_H
#define FPV_CHANNELS_H

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char band;
    const char *name;
    uint16_t mhz[8];
} fpv_band_t;

static const fpv_band_t FPV_BANDS[] = {
    {'A', "Boscam A", {5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725}},
    {'B', "Boscam B", {5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866}},
    {'E', "Boscam E", {5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945}},
    {'F', "Fatshark", {5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880}},
    {'R', "Raceband", {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917}},
    {'L', "Lowband",  {5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621}},
};

#define FPV_NUM_BANDS (sizeof(FPV_BANDS) / sizeof(FPV_BANDS[0]))

/*
 * Parse a channel name like "R1", "f4", "A7" (1 letter + digit '1'..'8').
 * Returns frequency in MHz, or 0 if not a valid channel name.
 */
static inline uint16_t fpv_channel_to_mhz(const char *s) {
    char b;
    int ch;
    size_t i;

    if (!s || !s[0] || !s[1] || s[2] != '\0')
        return 0;
    b = (char)toupper((unsigned char)s[0]);
    if (s[1] < '1' || s[1] > '8')
        return 0;
    ch = s[1] - '1';

    for (i = 0; i < FPV_NUM_BANDS; i++) {
        if (FPV_BANDS[i].band == b)
            return FPV_BANDS[i].mhz[ch];
    }
    return 0;
}

/*
 * MHz to tune beside a VTX when the records are 7.68 Msps: at 0 a clipped or slow carrier sticks and the picture gets
 * grain and false colours. +3 was measured best on the goggles; +4 brings the sync tips to the wrap at +-7.68 MHz.
 * The other side only where +3 would pass the highest LO the radio takes. Not for 5.12 Msps: that wraps at 2.56 MHz.
 */
static inline int fpv_side_offset(unsigned mhz, unsigned lo_max) {
    return mhz + 3u <= lo_max ? 3 : -3;
}

#endif /* FPV_CHANNELS_H */
