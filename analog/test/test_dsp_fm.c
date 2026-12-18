/* SPDX-License-Identifier: GPL-2.0-only */
/* Deterministic Watch /4 vectors. No libm, dynamic allocation or device I/O. */
#include "dsp_fm.h"
#include "video_ring.h"
#include <stdio.h>

static dsp_fm_t worker;
static uint32_t iq[IQ_SLOT_SAMPLES];
static uint32_t ring[VRING_TOTAL_BYTES / 4];

int main(void)
{
    video_ring_consumer_t c;
    int16_t block[256];
    uint32_t seed = 1, i, k, n, hash = 2166136261U, count = 0;
    if (dsp_fm_init(&worker, ring, sizeof(ring)))
        return 1;
    ((video_ring_hdr_t *)ring)->write_pos = UINT32_MAX - 1000U;
    if (vring_consumer_attach(&c, ring))
        return 1;
    for (k = 0; k < 6; k++) {
        for (i = 0; i < IQ_SLOT_SAMPLES; i++) {
            seed = seed * 1664525U + 1013904223U;
            iq[i] = k == 2 ? 0 : k == 4 ? 0x80008000U : seed;
        }
        if (dsp_fm_process(&worker, iq, k == 1) ||
            (k == 1 && dsp_fm_resume(&worker, 4000000U)))
            return 1;
        while ((n = vring_consumer_pull_i16(&c, block, 256)) != 0) {
            for (i = 0; i < n; i++) {
                hash ^= (uint8_t)(block[i] / 256);
                hash *= 16777619U;
            }
            count += n;
        }
    }
    printf("Watch /4 vector %lu bytes, FNV-1a %08lx, worker %lu bytes\n",
           (unsigned long)count, (unsigned long)hash, (unsigned long)sizeof(worker));
    return count != 9 * FM_SLOT_SAMPLES || c.overruns || hash != 0xc0d4a7e2U;
}
