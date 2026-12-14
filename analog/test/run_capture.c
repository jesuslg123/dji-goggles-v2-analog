/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * run_capture: feed a real IQ capture (int16 LE interleaved, from probe/captures/) through
 * the analog_rx pipeline and report horizontal lock and line statistics.
 *
 *   run_capture FILE [byte_offset] [invert 0|1] [pal|ntsc] [out.pgm]
 *
 * Short captures (tens of lines) contain no vertical sync, so the decoder never learns
 * the field and would render nothing. For inspection only, once the horizontal flywheel
 * is locked this tool forces "field 1, line 0" so the following lines are rendered into
 * the frame buffer (rows 0, 2, 4, ...). That override is test-only, not decoder logic.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "analog_rx.h"

static analog_rx_t rx;

int main(int argc, char **argv)
{
    analog_rx_config_t cfg;
    FILE *f;
    long size, off;
    int16_t *iq;
    int n, k, forced = 0, invert;
    const char *out = argc > 5 ? argv[5] : NULL;

    if (argc < 2) {
        fprintf(stderr, "usage: %s FILE [byte_offset] [invert] [pal|ntsc] [out.pgm]\n", argv[0]);
        return 2;
    }
    off = argc > 2 ? strtol(argv[2], NULL, 0) : 0;
    invert = argc > 3 ? atoi(argv[3]) : 0;

    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f) - off;
    fseek(f, off, SEEK_SET);
    if (size < 4096) {
        fprintf(stderr, "capture too short\n");
        return 1;
    }
    iq = malloc((size_t)size);
    if (!iq || fread(iq, 1, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "read failed\n");
        return 1;
    }
    fclose(f);
    n = (int)(size / 4);

    analog_rx_default_config(&cfg);
    cfg.invert = invert;
    cfg.auto_polarity = 0; /* report the polarity asked for */
    if (getenv("NONOTCH"))
        cfg.chroma_notch = 0;
    if (getenv("DDC_HZ"))
        cfg.ddc_shift_hz = atoi(getenv("DDC_HZ"));
    if (getenv("IQ_DECIM")) {
        cfg.iq_decim = atoi(getenv("IQ_DECIM"));
        if (cfg.iq_decim == 2)
            cfg.decim = 1;
    }
    cfg.standard = (argc > 4 && !strcmp(argv[4], "pal")) ? CVBS_PAL : CVBS_NTSC;
    if (analog_rx_init(&rx, &cfg) != 0) {
        fprintf(stderr, "init failed\n");
        return 1;
    }
    memset(rx.cvbs.frame, 0, sizeof(rx.cvbs.frame));

    for (k = 0; k < n; k += 1024) {
        int m = n - k < 1024 ? n - k : 1024;
        analog_rx_process(&rx, iq + 2 * k, m);
        if (rx.cvbs.locked && rx.cvbs.field == 0 && !forced) {
            rx.cvbs.field = 1;      /* test-only override, see header */
            rx.cvbs.first_k[0] = 0;
            rx.cvbs.cur_k = 0;
            forced = 1;
        }
    }

    {
        double line_samples_in = rx.cvbs.line_len_q8 / 256.0 * cfg.decim;
        printf("samples %d, invert %d, %s\n", n, invert, cfg.standard == CVBS_PAL ? "PAL" : "NTSC");
        printf("locked %d, lines rendered %u, coasted %u, lock losses %u\n", rx.cvbs.locked,
               rx.cvbs.lines_rendered, rx.cvbs.coasted_lines, rx.cvbs.lock_losses);
        printf("relocks %u\n", rx.cvbs.relocks);
        printf("levels: tip %d blank %d (valid %d)\n", rx.cvbs.tip, rx.cvbs.blank,
               rx.cvbs.levels_valid);
        printf("tracked line length %.2f input samples -> fs %.3f MHz if NTSC, %.3f MHz if PAL\n",
               line_samples_in, line_samples_in / 63.5556, line_samples_in / 64.0);
    }

    if (out && rx.cvbs.lines_rendered > 0) {
        int rows = 2 * (int)rx.cvbs.lines_rendered, y;
        FILE *o = fopen(out, "wb");
        if (rows > rx.cvbs.height)
            rows = rx.cvbs.height;
        /* only even rows were written (field 1): write them, each twice */
        fprintf(o, "P5\n%d %d\n255\n", CVBS_OUT_WIDTH, rows);
        for (y = 0; y < rows; y++)
            fwrite(&rx.cvbs.frame[(y & ~1) * CVBS_OUT_WIDTH], 1, CVBS_OUT_WIDTH, o);
        fclose(o);
        printf("wrote %s (%d rows)\n", out, rows);
    }
    free(iq);
    return 0;
}
