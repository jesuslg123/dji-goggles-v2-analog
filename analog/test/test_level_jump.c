/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The whole signal jumps up, as after a sudden change of light: the sync is then above the old threshold. The picture must be
 * back soon. And a pause of the radio of 3 ms must not cost the levels.
 */
#define main fast_render_main
#include "test_fast_render.c"
#undef main

enum { FS = 7680000, STEP = 384 }; /* 50 us */

int main(void)
{
    static const double jumps[] = {0.6, 1.0, 1.5};
    static int16_t chunk[STEP];
    for (int z = 0; z < 4; z++) {
        int pause = z == 3, unlocked = 0, wrong = 0, relearned = 0;
        int32_t depth = 0;
        interlaced = 1;
        srand(1);
        cvbs_decoder_init(&fast, FS, CVBS_NTSC, NULL, NULL);
        cvbs_decoder_set_low_latency(&fast, 1, NULL);
        for (long i = 0; i < FS / 4 / STEP; i++) {
            const int after = i >= FS / 8 / STEP;
            if (i == FS / 8 / STEP)
                depth = fast.blank - fast.tip;
            for (int k = 0; k < STEP; k++) {
                int v = signal_at((double)(i * STEP + k) / (double)FS, 1, 0.5) + (after && !pause ? (int)(jumps[z % 3] * depth) : 0);
                chunk[k] = pause && after && i < FS / 8 / STEP + 60 ? CVBS_GAP_SAMPLE : (int16_t)(v > 32767 ? 32767 : v);
            }
            cvbs_decoder_process(&fast, chunk, STEP);
            if (after) {
                unlocked += !fast.locked;
                relearned += !fast.levels_valid;
                wrong += !pause && abs(fast.blank - (int)(jumps[z] * depth) - 250) > depth / 4;
            }
        }
        printf("%s %.1f of the sync: no lock %.1f ms, wrong levels %.1f ms", pause ? "pause," : "jump up,", pause ? 0 : jumps[z],
               unlocked * 0.05, wrong * 0.05);
        if (!fast.locked || !fast.levels_valid || (pause ? relearned > 0 : unlocked * 0.05 > 8 || wrong * 0.05 > 16)) {
            printf(" FAIL");
            fails++;
        }
        puts("");
    }
    puts(fails ? "level_jump: FAILED" : "level_jump: ok");
    return fails != 0;
}
