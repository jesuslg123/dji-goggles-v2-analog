/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline only. See phase1_verify.sh and phase2_iq_ring_probe.sh for geometry. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "analog_neon.h"

void xc_demod(const uint32_t *, int16_t *, struct fm_neon_state *, uint32_t, int);
void xc_packed(const uint32_t *, int8_t *, struct fm_neon_state *, uint32_t, int);

static double correlation(const int16_t *s, unsigned lag)
{
    double x = 0, y = 0, xx = 0, yy = 0, xy = 0, n = 0;
    for (unsigned j = lag; j < FM_SLOT_SAMPLES; ++j) {
        double a = s[j], b = s[j-lag];
        if (a == -32768 || b == -32768) continue;
        x += a; y += b; xx += a*a; yy += b*b; xy += a*b; ++n;
    }
    if (n < 4096 || n*xx <= x*x || n*yy <= y*y) return NAN;
    return (n*xy-x*y)/sqrt((n*xx-x*x)*(n*yy-y*y));
}

int main(int argc, char **argv)
{
    static uint32_t iq[IQ_SLOT_SAMPLES];
    static int16_t ref[FM_SLOT_SAMPLES], out[FM_SLOT_SAMPLES];
    static int8_t bytes[FM_SLOT_SAMPLES];
    unsigned slots = 0, gaps = 0;
    const uint16_t endian = 1;
    if (argc < 3 || *(const unsigned char *)&endian != 1 ||
        (strcmp(argv[1], "phase1") && strcmp(argv[1], "phase2"))) {
        fprintf(stderr, "usage on little-endian host: xc_capture phase1|phase2 FILE...\n");
        return 2;
    }
    int first = !strcmp(argv[1], "phase1");
    long size = (first ? 512L : 352L)*1024, offset = first ? 0x36780L : 0x6780L;
    for (int f = 2; f < argc; ++f) {
        FILE *file = fopen(argv[f], "rb");
        if (!file || fseek(file, 0, SEEK_END) || ftell(file) != size ||
            fseek(file, offset, SEEK_SET)) {
            fprintf(stderr, "missing or wrong-size dump: %s\n", argv[f]);
            return 2;
        }
        /* Only complete physical slots. Snapshot order and write head are unknown. */
        for (unsigned part = 0; part < 2; ++part) {
            if (fread(iq, sizeof(iq), 1, file) != 1) return 2;
            struct fm_neon_state a = {0}, b = {0}, c = {0};
            fm_neon_demod(iq, ref, &a, FM_SLOT_CHUNKS, 1);
            xc_demod(iq, out, &b, FM_SLOT_CHUNKS, 1);
            xc_packed(iq, bytes, &c, FM_SLOT_CHUNKS, 1);
            if (memcmp(&a, &b, sizeof(a)) || memcmp(&a, &c, sizeof(a))) {
                fprintf(stderr, "state mismatch %s slot %u\n", argv[f], part);
                return 1;
            }
            for (unsigned j = 0; j < FM_SLOT_SAMPLES; ++j) {
                if (ref[j] != out[j] || bytes[j] != (ref[j]+32896)/256-128) {
                    fprintf(stderr, "mismatch %s slot %u sample %u\n", argv[f], part, j);
                    return 1;
                }
                gaps += ref[j] == -32768;
            }
            ++slots;
            double best = -2;
            unsigned lag = 0;
            for (unsigned l = 460; l <= 520; ++l) {
                double r = correlation(out, l);
                if (r > best) { best = r; lag = l; }
            }
            printf("dump=%d slot=%u ", f-1, part);
            if (lag) printf("lag=%u correlation=%.4f\n", lag, best);
            else puts("correlation=unavailable");
        }
        fclose(file);
    }
    printf("%u slots, %u samples matched Q14 and packed, %u gap samples\n",
           slots, slots*FM_SLOT_SAMPLES, gaps);
    return 0;
}
