/* SPDX-License-Identifier: GPL-2.0-only */
/* Standalone ARM test: exercise the private renderer against scalar equations. */
#include <stdio.h>
#include "../src/cvbs_decoder.c"

static cvbs_decoder_t d;
static uint32_t seed = 1;
static int16_t sample(void)
{
    seed = seed * 1664525u + 1013904223u;
    return (int16_t)(seed >> 16);
}

static int check_mix_filter(void)
{
    int16_t input[CVBS_UP_SRC_MAX + 11], u[CVBS_UP_SRC_MAX + 1], v[CVBS_UP_SRC_MAX + 1];
    for (unsigned i = 0; i < 1280; i++)
        if (k_qsin_q14[i] != lut_sin_q14((uint32_t)i << 22)) return 1;
    for (int n = 1; n <= CVBS_UP_SRC_MAX + 1; n++) {
        uint32_t phase = seed, step = 0x77555555u + (uint32_t)n * 77177u;
        for (int i = 0; i < n + 10; ++i) input[i] = sample();
        mix_filter_neon(input, u, v, n, phase, step);
        for (int x = 0; x < n; ++x) {
            int32_t su = 0, sv = 0;
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 8; ++k) {
                    int i = x+j+k;
                    uint32_t p = phase + step*(uint32_t)i;
                    su += (input[i]*lut_sin_q14(p)) >> 13;
                    sv += (input[i]*lut_cos_q14(p)) >> 13;
                }
            if (u[x] != (int16_t)((su+16)>>5) || v[x] != (int16_t)((sv+16)>>5))
                return 1;
        }
    }
    puts("PASS all phases and mix/filter lengths");
    return 0;
}

static int check_filter(void)
{
    int32_t src[CVBS_UP_SRC_MAX + 11];
    int16_t out[CVBS_UP_SRC_MAX + 2];
    unsigned rows = 0;
    for (int n = 1; n <= CVBS_UP_SRC_MAX + 1; ++n) {
        for (int mode = 0; mode < 4; ++mode) {
            for (int i = 0; i < n + 10; ++i) {
                if (mode == 0) src[i] = (i & 4) ? -65536 : 65536;
                else if (mode == 1) src[i] = (i == n + 9) ? -16 : 0;
                else src[i] = (int32_t)sample() * 2;
            }
            out[n] = 12345;
            filter_chroma_neon(src, out, n);
            if (out[n] != 12345) return 1;
            for (int i = 0; i < n; ++i) {
                int32_t sum = 0;
                for (int j = 0; j < 4; ++j)
                    for (int k = 0; k < 8; ++k)
                        sum += src[i+j+k];
                if (out[i] != (int16_t)((sum + 16) >> 5)) {
                    printf("Filter mismatch n=%d mode=%d i=%d\n", n, mode, i);
                    return 1;
                }
            }
            ++rows;
        }
    }
    printf("PASS %u filter rows\n", rows);
    return 0;
}

static int check_yc(void)
{
    int16_t input[CVBS_UP_SRC_MAX + 32], tmp[CVBS_UP_SRC_MAX + 16];
    int16_t c[CVBS_UP_SRC_MAX + 16], y[CVBS_UP_SRC_MAX + 16];
    const int16_t *raw = input + 10;
    unsigned rows = 0;
    for (int m = 1; m <= 4; ++m) {
        for (int n = CVBS_UP_SRC_MAX - 255; n <= CVBS_UP_SRC_MAX; ++n) {
            for (int mode = 0; mode < 4; ++mode) {
                int b = mode == 0 ? 8192 : mode == 1 ? 16384 : 8192 + ((uint16_t)sample() % 8193);
                int a = 32768 - 2*b;
                for (int k = 0; k < n + 24; ++k)
                    input[k] = mode < 2 ? (((k / m) & 1) ? INT16_MAX : INT16_MIN) : sample();
                separate_yc(raw, c, y, n, m, a, b);
                for (int i = -5; i <= n + 5; ++i) {
                    int lum = (a*raw[i] + b*(raw[i-m] + raw[i+m]) + 16384) >> 15;
                    if (c[i+5] != (int16_t)(raw[i] - lum))
                        return 1;
                    tmp[i+5] = (int16_t)lum;
                }
                for (int i = 0; i < n + 2; ++i) {
                    int detail = tmp[i+5] - ((tmp[i+4] + tmp[i+6]) >> 1);
                    if (y[i] != (int16_t)(tmp[i+5] + ((detail*3) >> 4)))
                        return 1;
                }
                ++rows;
            }
        }
    }
    printf("PASS %u Y/C rows\n", rows);
    return 0;
}

static int check_image_notch(void)
{
    int16_t in[CVBS_UP_SRC_MAX + 1], out[CVBS_UP_SRC_MAX + 1];
    for (int m = 5; m <= 8; m++) {
        for (int n = 2*m; n <= CVBS_UP_SRC_MAX + 1; n++) {
            int32_t b = 8192 + (int32_t)(seed >> 23), a = 32768 - 2*b;
            for (int i = 0; i < n; i++) in[i] = sample();
            image_notch(in, out, n, m, a, b);
            for (int i = 0; i < n; i++) {
                int l = in[i < m ? i + m : i - m], r = in[i + m < n ? i + m : i - m];
                if (out[i] != (int16_t)((a*in[i] + b*(l + r) + 16384) >> 15)) return 1;
            }
        }
    }
    printf("PASS image notch\n");
    return 0;
}

int main(void)
{
    if (check_image_notch()) return 6;
    if (check_mix_filter()) return 5;
    if (check_filter()) return 4;
    if (check_yc()) return 3;
    const int rates[] = {7680000, 9600000, 10240000};
    int16_t in[2][CVBS_UP_SRC_MAX + 8], prev[2][CVBS_OUT_WIDTH / 2];
    uint8_t uv[CVBS_OUT_WIDTH];
    unsigned rows = 0;
    for (int std = 0; std <= 1; std++) {
        for (int r = 0; r < 3; r++) {
            if (cvbs_decoder_init(&d, rates[r], (cvbs_standard_t)std, NULL, NULL) || !d.up_ok)
                return 2;
            for (int line = 0; line < 512; line++) {
                int sub = line < 2 ? line * 65535 : (uint16_t)sample();
                int scale[2] = {sample(), sample()};
                d.pal_comb_valid = line & 1;
                for (int c = 0; c < 2; c++) {
                    for (int i = 0; i < d.up_src_n + 8; i++)
                        in[c][i] = sample();
                    for (int i = 0; i < CVBS_OUT_WIDTH / 2; i++)
                        prev[c][i] = sample();
                }
                memcpy(d.pal_prev_u, prev[0], sizeof(prev[0]));
                memcpy(d.pal_prev_v, prev[1], sizeof(prev[1]));
                render_uv_neon(&d, in[0], in[1], sub, scale[0], scale[1], uv);
                for (int x = 0; x < CVBS_OUT_WIDTH / 2; x++) {
                    int pos = sub + 2*x*d.step_q16, i = pos >> 16, f = (pos >> 8) & 255;
                    for (int c = 0; c < 2; c++) {
                        int a = in[c][i], b = in[c][i+1];
                        int val = ((a + (((b-a)*f) >> 8))*scale[c]) >> 14;
                        int y = 128 + (d.pal_comb_valid ? ((val + prev[c][x]) >> 1) : val);
                        int16_t history = c ? d.pal_prev_v[x] : d.pal_prev_u[x];
                        if (history != (int16_t)val || uv[2*x+c] != (y < 16 ? 16 : y > 240 ? 240 : y)) {
                            printf("Mismatch row %u pixel %d channel %d\n", rows, x, c);
                            return 1;
                        }
                    }
                }
                rows++;
            }
        }
    }
    printf("PASS %u rows, %u UV bytes and history values\n", rows, rows * CVBS_OUT_WIDTH);
    return 0;
}
