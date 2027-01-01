/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Runs hal/dsp_main.c itself (the program that goes on the DSP) on the host, with hal/pigeon_hal.c and a
 * fake radio: IQ comes from the NTSC test generator through test_wait_block(), and frames come out through
 * the frame mailbox. After 0.3 s of signal the mailbox is read the way the viewer does and compared with
 * the reference picture.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_mailbox.h"
#include "gen_signal.h"

uint8_t test_mailbox[FM_TOTAL_BYTES] __attribute__((aligned(4096)));
int16_t test_iq[2 * 4096];

#define main dsp_main
#include "../hal/dsp_main.c"
#undef main

static gen_t g;
static int blocks;

int test_wait_block(uint32_t *off, uint32_t *len)
{
    static uint8_t got[FM_WIDTH * FM_HEIGHT];
    uint32_t seq = 0;
    if (blocks == 0) {
        gen_init(&g, 30.72e6);
        g.ntsc = 1;
        g.snr_db = 30;
        g.offset_hz = -5e6; /* like the VTX on F1: 5 MHz below the LO */
    }
    if (blocks++ >= 2300) { /* 0.3 s */
        double se = 0;
        int x, y, rows = 480, n = 0;
        const fm_header_t *h = (const fm_header_t *)test_mailbox;
        int ok = fm_valid(test_mailbox) && fm_read_latest(test_mailbox, got, &seq);
        printf("dsp loop: mailbox valid %d, frames published %u, heartbeat %u, lines %u, relocks %u\n",
               fm_valid(test_mailbox), (unsigned)h->seq, (unsigned)h->heartbeat,
               (unsigned)h->lines_rendered, (unsigned)h->relocks);
        if (!ok || h->seq < 3) {
            printf("dsp loop FAILED: fewer than 3 frames through the mailbox\n");
            exit(1);
        }
        for (y = 0; y < rows; y++)
            for (x = 0; x < FM_WIDTH; x++) {
                double ref = 255.0 * gen_shown((double)x / FM_WIDTH, (double)y / rows, (int)rows), e = got[y * FM_WIDTH + x] - ref;
                se += e * e;
                n++;
            }
        {
            double psnr = 10 * log10(255.0 * 255.0 / (se / n));
            printf("dsp loop: PSNR of the newest mailbox frame %.1f dB (min 25)\n", psnr);
            if (psnr < 25) {
                printf("dsp loop FAILED\n");
                exit(1);
            }
        }
        printf("dsp loop ok\n");
        exit(0);
    }
    gen_iq(&g, test_iq, 4096);
    *off = 0;
    *len = 4096u * 4u;
    return 0;
}

int main(void)
{
    return dsp_main();
}
