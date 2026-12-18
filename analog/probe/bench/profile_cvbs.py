# SPDX-License-Identifier: GPL-2.0-only
"""Generate a benchmark-only decoder with sampled stage timings on stdout."""
from pathlib import Path

src = Path("src/cvbs_decoder.c").read_text()
names = []
def bracket(name, start, end=None, count=1):
    global src
    assert src.count(start) == count, start
    i = len(names)
    names.append(name)
    if end:
        assert src.count(end) == 1 and src.index(end) > src.index(start)
        src = src.replace(start, f'begin({i});\n    ' + start)
        src = src.replace(end, f'\n    finish({i});\n    ' + end)
    else:
        src = src.replace(start, f'{{ begin({i}); {start} finish({i}); }}')

bracket("levels", "update_levels(d, start_q8 >> 8);")
bracket("burst", "update_color_burst(d, start_q8);")
bracket("copy", "if (b_pad + (uint32_t)total <= RING_SIZE)", "if (d->color_locked && d->levels_valid && d->coast_cnt <= 2)")
bracket("yc", "separate_yc(raw,", "luma_in = y_src;")
bracket("mix_filter", "/* Chroma mixing and filtering */", "/* NV12 BT.601")
bracket("uv", "/* NV12 BT.601", "d->pal_comb_valid = 1;")
bracket("y", "#if defined(__ARM_NEON) || defined(__ARM_NEON__)\n        if (d->up_ok)", "\n    }\n\n    d->row_t[row] = start_q8")
bracket("field", "d->on_frame(d->frame, CVBS_OUT_WIDTH, d->height, d->user);", count=4)
print(r'''/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <time.h>
#include <stdint.h>
static const char *names[] = {''' + ','.join('"'+n+'"' for n in names) + r'''};
#define N (sizeof names / sizeof *names)
static unsigned calls[N], samples[N];
static int64_t stamp[N], elapsed[N];
static int64_t ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec*1000000000 + t.tv_nsec;
}
static void begin(unsigned i) {
    if (++calls[i] % 17 == 1) stamp[i] = ns();
}
static void finish(unsigned i) {
    if (calls[i] % 17 == 1) {
        elapsed[i] += ns() - stamp[i];
        samples[i]++;
    }
}
__attribute__((destructor)) static void report(void) {
    int64_t cost = 0;
    for (int j=0;j<10000;j++) {
        int64_t a = ns();
        cost += ns()-a;
    }
    printf("Clock %.1f ns; stage calls samples estimated_us_per_slot (6000 slots)\n",cost/10000.);
    for (unsigned i=0;i<N;i++) if (samples[i])
        printf("%s %u %u %.2f\n",names[i],calls[i],samples[i],
          (elapsed[i]/(double)samples[i]-cost/10000.)*calls[i]/6000000.);
}
''')
print(src)
