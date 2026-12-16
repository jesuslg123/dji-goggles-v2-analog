# SPDX-License-Identifier: GPL-2.0-only
"""Generate a host vector model with explicit two-source word shuffles."""
import argparse
import json
from pathlib import Path

from xc_route import NAMES, classify, lower, plan


def replay(a, b, indices):
    """Emit host expressions from the actual isolated logical packets."""
    cfg, mask, ops, result = lower(indices)
    regs = {1: a, 2: b, 9: "((xc_u8){" + ",".join(f"{m}U" for m in mask) + "})"}
    for raw, _ in ops:
        word = int.from_bytes(raw[:4], "big")
        if word >> 16 == 0xef77:
            src = regs[(word >> 11) & 15]
            halves = ", ".join(str((cfg >> (4*j)) & 15) for j in range(16))
            regs[word & 15] = (f"((xc_u8)__builtin_shufflevector((xc_h16){src}, "
                               f"(xc_h16){src}, {halves}))")
        else:
            op = {0xfee64000: "^", 0xfee58000: "&"}[word & 0xffffe000]
            left, right = regs[(word >> 5) & 15], regs[raw[-1] & 15]
            regs[(word >> 9) & 15] = f"((xc_u8){left} {op} (xc_u8){right})"
    return regs[result]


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
    xc_h16 a = (xc_h16){replay('lo','hi',[2*t for t in times])};
    xc_h16 b = (xc_h16){replay('lo','hi',[2*t+1 for t in times])};
    xc_u8 z = (xc_u8)((a & b) + ((a ^ b) >> 1));
    xc_u8 history = {{*prev}};
    xc_u8 lag = {replay('history','z',lag)};
    *prev = z[{times.index(7)}];

    /* Stand-in for the unverified two-destination conjugate product. */
    xc_w8 i = (xc_w8)(z << 16) >> 16, q = (xc_w8)z >> 16;
    xc_w8 u = (xc_w8)(lag << 16) >> 16, v = (xc_w8)lag >> 16;
    xc_w8 re = (xc_w8)((xc_u8)(i*u) + (xc_u8)(q*v));
    xc_w8 im = q*u - i*v;
    xc_w8 vi8 = {select('re','im',masks[0])};
    xc_w8 vi9 = {select('re','im',masks[1])};

    /* Shift each product once. Both carry words are already shifted. */
    xc_w8 even = (xc_w8){replay('vi8','vi9',masks[2])} >> 3;
    xc_w8 odd = (xc_w8){replay('vi8','vi9',masks[3])} >> 3;
    xc_w8 carry = {{*px, *py}};
    xc_w8 left = {replay('carry','odd',[0,1,*range(8,14)])};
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
