# SPDX-License-Identifier: GPL-2.0-only
"""Generate a host vector model with explicit two-source word shuffles."""
import argparse
import json
from pathlib import Path

from xc_observe import NAMES, classify


def routing(layout):
    if sorted(layout) != sorted(NAMES):
        raise ValueError("need a permutation of all 16 product components")
    # Simulated vmpyx outputs, indexing [re0..7, im0..7].
    dest = [NAMES.index(name)//2 + (8 if name.startswith("im") else 0)
            for name in layout]
    # FIR consumes four complex pairs per register, even and odd separately.
    even = [layout.index(name) for j in range(0, 8, 2) for name in NAMES[2*j:2*j+2]]
    odd = [layout.index(name) for j in range(1, 8, 2) for name in NAMES[2*j:2*j+2]]
    return dest[:8], dest[8:], even, odd


def plan(layout):
    """Fold FIR reordering into the two input gathers when pairs stay together."""
    a, b, even, odd = routing(layout)
    # Position of the real component determines the product lane. Sorting
    # these positions by FIR order assigns each lane its chronological time.
    times = list(range(8))
    if all(layout[j].startswith("re") and layout[j+1] == "im"+layout[j][2:]
           for j in range(0, 16, 2)):
        for lane, time in zip((a+b)[::2], (0, 2, 4, 6, 1, 3, 5, 7)):
            times[lane] = time
        even, odd = list(range(8)), list(range(8, 16))
    lag = [0 if t == 0 else 8 + times.index(t-1) for t in times]
    return times, lag, (a, b, even, odd)


def generate(layout):
    times, lag, masks = plan(layout)

    def select(a, b, indices):
        ids = ", ".join(map(str, indices))
        if list(indices) == list(range(8)):
            return a
        if list(indices) == list(range(8, 16)):
            return b
        return f"__builtin_shufflevector({a}, {b}, {ids})"

    return f"""/* SPDX-License-Identifier: GPL-2.0-only */
/* Host vector model only. Assumed vmpyx order: {' '.join(layout)} */
#include <stdint.h>
#if FM_RAW_PER_OUT != 4U || FM_CHUNK_OUT % 4U
#error "Watch /4 only"
#endif
typedef int16_t xc_h16 __attribute__((vector_size(32)));
typedef int32_t xc_w8 __attribute__((vector_size(32)));
typedef uint32_t xc_u8 __attribute__((vector_size(32)));

static inline void xc_filter8(const uint32_t *s, uint32_t *prev,
                             int32_t *px, int32_t *py, int32_t *fx, int32_t *fy)
{{
    xc_u8 lo, hi;
    __builtin_memcpy(&lo, s, sizeof(lo));
    __builtin_memcpy(&hi, s+8, sizeof(hi));
    xc_h16 a = (xc_h16){select('lo','hi',[2*t for t in times])};
    xc_h16 b = (xc_h16){select('lo','hi',[2*t+1 for t in times])};
    xc_u8 z = (xc_u8)((a & b) + ((a ^ b) >> 1));
    xc_u8 history = {{*prev}};
    xc_u8 lag = {select('history','z',lag)};
    *prev = z[{times.index(7)}];

    /* Stand-in for the unverified two-destination conjugate product. */
    xc_w8 i = (xc_w8)(z << 16) >> 16, q = (xc_w8)z >> 16;
    xc_w8 u = (xc_w8)(lag << 16) >> 16, v = (xc_w8)lag >> 16;
    xc_w8 re = (xc_w8)((xc_u8)(i*u) + (xc_u8)(q*v));
    xc_w8 im = q*u - i*v;
    xc_w8 vi8 = {select('re','im',masks[0])};
    xc_w8 vi9 = {select('re','im',masks[1])};

    /* Shift each product once. Both carry words are already shifted. */
    xc_w8 even = {select('vi8','vi9',masks[2])} >> 3;
    xc_w8 odd = {select('vi8','vi9',masks[3])} >> 3;
    xc_w8 carry = {{*px, *py}};
    xc_w8 left = {select('carry','odd',[0,1,*range(8,14)])};
    xc_w8 result = (left + odd) + (even + even);
    *px = odd[6];
    *py = odd[7];
    for (unsigned j = 0; j < 4; ++j) {{
        fx[j] = result[2*j];
        fy[j] = result[2*j+1];
    }}
}}"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--worksheet", type=Path)
    source.add_argument("--synthetic", action="store_true", help="assume chronological pairs")
    args = parser.parse_args()
    layout = NAMES
    if args.worksheet:
        try:
            results = classify(json.loads(args.worksheet.read_text()))
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        if len(results) != 1 or results[0][:3] != ("wrap32", 1, False):
            parser.error("worksheet does not match Watch /4 arithmetic")
        layout = results[0][3]
    print(generate(layout))
