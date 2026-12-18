/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * video_ring.h: Lock-free single-producer / single-consumer ring buffer in shared DDR
 * (0x0B6E0000, avoiding the live 12 KB header measured at 0x0B6DA000..0x0B6DD000) for
 * carrying 7.68 Msps int8 demodulated FM baseband video (7.68 MB/s) from the radio
 * subsystem to Linux.
 *
 * Memory layout (placed at 0x0B6E0000, total 4,198,400 bytes = 4100 KB, fits inside
 * the 5096 KB static Non-Secure DDR window 0x0B6E0000..0x0BBDA000):
 *   +0x0000..0x0FFF:  video_ring_hdr_t (4 KB page, control & atomic indices)
 *   +0x1000..+4 MB:   int8_t data[VRING_DATA_BYTES] (4,194,304 samples = 546 ms at 7.68 Msps)
 *
 * Producer updates `write_pos` (monotonically increasing 32-bit sample counter) with a
 * release barrier after writing data. Consumer tracks its own `read_pos`; if
 * `(write_pos - read_pos) > VRING_DATA_BYTES`, the consumer detects an overrun (`overruns++`)
 * and jumps ahead to the freshest samples.
 */
#ifndef VIDEO_RING_H
#define VIDEO_RING_H

#include <stddef.h>
#include <stdint.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define VRING_MAGIC 0x5652494Eu /* "VRIN" */
#define VRING_VERSION 1u
#define VRING_HEADER_BYTES 4096u
#define VRING_DATA_BITS 22u
#define VRING_DATA_BYTES (1u << VRING_DATA_BITS) /* 4,194,304 bytes (546 ms @ 7.68 Msps) */
#define VRING_DATA_MASK (VRING_DATA_BYTES - 1u)
#define VRING_TOTAL_BYTES (VRING_HEADER_BYTES + VRING_DATA_BYTES)

#define VRING_DEFAULT_PHYS_ADDR 0x0B6E0000u
#define VRING_DDR_END 0x0BBDA000u /* exclusive */
#define VRING_GAP_SAMPLE ((int8_t)-128) /* unpacks to -32768 == CVBS_GAP_SAMPLE via << 8 */

#ifndef VRING_BARRIER
#if defined(__GNUC__) || defined(__clang__)
#define VRING_BARRIER() __sync_synchronize()
#else
#error "Define VRING_BARRIER() for the target shared memory before including video_ring.h"
#endif
#endif

typedef struct {
    uint32_t magic;        /* VRING_MAGIC */
    uint32_t version;      /* VRING_VERSION */
    uint32_t fs_hz;        /* output sample rate (7680000 Hz) */
    uint32_t data_bytes;   /* VRING_DATA_BYTES */
    volatile uint32_t write_pos;  /* monotonic sample count written by producer */
    volatile uint32_t heartbeat;  /* incremented per processed IQ block */
    volatile uint32_t stop_req;   /* set to 1 by Linux to request clean producer stop */
    volatile uint32_t state;      /* 0=idle, 1=running, 2=stopped */
    int32_t ddc_shift_hz;  /* active DDC shift (e.g. -2000000) */
    int32_t invert;        /* FM polarity (0 or 1) */
} video_ring_hdr_t;

typedef struct {
    video_ring_hdr_t *hdr;
    volatile int8_t *data;
    uint32_t read_pos;
    uint32_t overruns;
} video_ring_consumer_t;

static inline void vring_producer_init(void *base, uint32_t fs_hz, int32_t ddc_shift_hz,
                                       int32_t invert)
{
    video_ring_hdr_t *h = (video_ring_hdr_t *)base;
    h->magic = 0;
    VRING_BARRIER();
    h->version = VRING_VERSION;
    h->fs_hz = fs_hz;
    h->data_bytes = VRING_DATA_BYTES;
    h->write_pos = 0;
    h->heartbeat = 0;
    h->stop_req = 0;
    h->state = 1;
    h->ddc_shift_hz = ddc_shift_hz;
    h->invert = invert;
    VRING_BARRIER();
    h->magic = VRING_MAGIC;
    VRING_BARRIER();
}

static inline void vring_copy_bytes(int8_t *dst, const int8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
}

/* Single producer only. Publish once both sides of any wrap are complete. */
static inline void vring_producer_commit(video_ring_hdr_t *h, uint32_t wp, uint32_t count)
{
    VRING_BARRIER();
    h->write_pos = wp + count;
    h->heartbeat++;
}

static inline void vring_producer_push(void *base, const int8_t *samples, uint32_t count)
{
    video_ring_hdr_t *h = (video_ring_hdr_t *)base;
    int8_t *dst = (int8_t *)base + VRING_HEADER_BYTES;
    uint32_t wp = h->write_pos;
    uint32_t idx = wp & VRING_DATA_MASK;
    uint32_t first = VRING_DATA_BYTES - idx;

    if (count <= first) {
        vring_copy_bytes(dst + idx, samples, count);
    } else {
        vring_copy_bytes(dst + idx, samples, first);
        vring_copy_bytes(dst, samples + first, count - first);
    }
    vring_producer_commit(h, wp, count);
}

static inline void vring_fill_bytes(int8_t *dst, int8_t val, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = val;
}

/* Fill `count` time-continuous gap samples (VRING_GAP_SAMPLE = -128 -> -32768 on unpack). */
static inline void vring_producer_push_gap(void *base, uint32_t count)
{
    video_ring_hdr_t *h = (video_ring_hdr_t *)base;
    int8_t *dst = (int8_t *)base + VRING_HEADER_BYTES;
    uint32_t wp = h->write_pos;
    uint32_t idx = wp & VRING_DATA_MASK;
    uint32_t first = VRING_DATA_BYTES - idx;

    if (count <= first) {
        vring_fill_bytes(dst + idx, VRING_GAP_SAMPLE, count);
    } else {
        vring_fill_bytes(dst + idx, VRING_GAP_SAMPLE, first);
        vring_fill_bytes(dst, VRING_GAP_SAMPLE, count - first);
    }
    vring_producer_commit(h, wp, count);
}

static inline int vring_consumer_attach(video_ring_consumer_t *c, void *base)
{
    video_ring_hdr_t *h = (video_ring_hdr_t *)base;
    VRING_BARRIER();
    if (h->magic != VRING_MAGIC || h->version != VRING_VERSION ||
        h->data_bytes != VRING_DATA_BYTES)
        return -1;
    c->hdr = h;
    c->data = (volatile int8_t *)((uint8_t *)base + VRING_HEADER_BYTES);
    c->read_pos = h->write_pos;
    c->overruns = 0;
    return 0;
}

/*
 * Pull up to `max_samples` into `out_q15` (sign-extended int8 << 8 so it feeds
 * cvbs_decoder_process() directly). Returns number of samples read.
 */
static inline uint32_t vring_consumer_pull_i16(video_ring_consumer_t *c, int16_t *out_q15,
                                               uint32_t max_samples)
{
    uint32_t wp = c->hdr->write_pos;
    uint32_t avail;
    uint32_t take, i;

    VRING_BARRIER();
    avail = wp - c->read_pos;
    if (avail == 0)
        return 0;

    if (avail > VRING_DATA_BYTES) {
        /* Overrun: jump to latest quarter-ring so we stay low-latency */
        c->overruns++;
        c->read_pos = wp - (VRING_DATA_BYTES >> 4);
        avail = wp - c->read_pos;
    }

    take = avail < max_samples ? avail : max_samples;
    {
        uint32_t idx = c->read_pos & VRING_DATA_MASK;
        uint32_t first = VRING_DATA_BYTES - idx;
        uint32_t n1 = take < first ? take : first;
        uint32_t n2 = take - n1;
        const int8_t *src1 = (const int8_t *)(c->data + idx);
        const int8_t *src2 = (const int8_t *)c->data;

        i = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        for (; i + 8u <= n1; i += 8u) {
            int8x8_t s8 = vld1_s8(src1 + i);
            vst1q_s16(out_q15 + i, vshll_n_s8(s8, 8));
        }
#endif
        for (; i < n1; i++)
            out_q15[i] = (int16_t)((int16_t)src1[i] * 256);

        if (n2 > 0) {
            uint32_t j = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            for (; j + 8u <= n2; j += 8u) {
                int8x8_t s8 = vld1_s8(src2 + j);
                vst1q_s16(out_q15 + n1 + j, vshll_n_s8(s8, 8));
            }
#endif
            for (; j < n2; j++)
                out_q15[n1 + j] = (int16_t)((int16_t)src2[j] * 256);
        }
    }
    c->read_pos += take;
    return take;
}

#endif /* VIDEO_RING_H */
