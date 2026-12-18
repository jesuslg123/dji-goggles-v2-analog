/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_fm_abi.h: user-space ABI of /dev/analog_fm (analog/kmod/analog_dma.c).
 *
 * Shared by the kernel module, analog_view and the probe tools so the sentinel offsets cannot
 * drift apart. Freestanding: only <stdint.h>.
 *
 * The device is a continuous int16 FM stream. A pread64() at one of the sentinel offsets below
 * returns a single uint32_t instead of stream data. A module older than a sentinel treats the
 * offset as a stream position and returns FM samples, so callers must range-check the value.
 */
#ifndef ANALOG_FM_ABI_H
#define ANALOG_FM_ABI_H

#include <stdint.h>

#define ANALOG_FM_DEV_PATH "/dev/analog_fm"

/* uint32_t FM output sample rate in Hz (e.g. 5120000, 7680000, 10240000). */
#define ANALOG_FM_INFO_OFFSET 0x7FFF0000LL

/*
 * uint32_t IQ ring sample rate in Hz the module was built for:
 *   30720000 = watch / SET_VT_CONFIG_INFO ring (20 MHz channel, 3 x 122,880 B slots)
 *   15360000 = scan 0x09/0x66 ring with bw=10 MHz (3 x 61,440 B slots)
 * Added with the scan build; any other value means an older module (assume 30720000).
 */
#define ANALOG_FM_RING_OFFSET 0x7FFF0004LL

/*
 * uint32_t microseconds since the producer last saw the radio start a new IQ slot, saturated at
 * 0xFFFFFFFF. Reading it does not keep the producer awake. Used by the viewer to re-send the
 * radio's scan command when the ring stops (one scan keeps the ring running for ~2 s [I]).
 */
#define ANALOG_FM_IDLE_OFFSET 0x7FFF0008LL

#define ANALOG_RING_HZ_WATCH 30720000u
#define ANALOG_RING_HZ_SCAN  15360000u

#endif
