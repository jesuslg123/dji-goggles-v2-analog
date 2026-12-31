# SPDX-License-Identifier: GPL-2.0-only
"""Generate a host vector model with explicit two-source word shuffles."""
import argparse
import json
from pathlib import Path

from xc_route import NAMES, classify, plan
from xc_schedule import allocate, encode, graph


def generate(layout):
    """Emit a host register machine from the allocated schedule."""
    times, _, masks = plan(layout)
    lines = ["""/* SPDX-License-Identifier: GPL-2.0-only */
/* Host model only. Configuration loads and writeback latency are assumed. */
#include <stdint.h>
#if FM_RAW_PER_OUT != 4U || FM_CHUNK_OUT % 4U
#error "Watch /4 only"
#endif
typedef int16_t xc_h16 __attribute__((vector_size(32)));
typedef int32_t xc_w8 __attribute__((vector_size(32)));
typedef uint32_t xc_u8 __attribute__((vector_size(32)));

static inline void xc_filter8(const uint32_t *s, uint32_t *prev,
                             int32_t *px, int32_t *py, int32_t *fx, int32_t *fy)
{
    xc_u8 r[12];
    r[0] = (xc_u8){0};
    __builtin_memcpy(&r[1], s, sizeof(r[1]));
    __builtin_memcpy(&r[2], s+8, sizeof(r[2]));
    r[6] = (xc_u8){0};
    r[7] = (xc_u8){0};
    r[7][6] = (uint32_t)*px;
    r[7][7] = (uint32_t)*py;"""]
    last = times.index(7)
    lines.append(f"    r[6][{last}] = *prev;")
    cfg = control = None
    for step in allocate(graph(layout)):
        if step.op == "vmovi":
            raw, mnemonic = encode(step)
            control = (raw[-1] & 63) - 64
            lines.append(f"    /* {mnemonic} */")
            continue
        if step.op in ("vshift", "vshiftw") and control != step.value:
            raise ValueError("wrong vc0 for shift")
        dst = f"r[{step.outputs[0]}]"
        if step.op == "config":
            cfg = step.value
            continue
        if step.op == "mask":
            values = ", ".join(f"{m}U" for m in step.value)
            lines.append(f"    {dst} = (xc_u8){{{values}}};")
            continue
        raw, mnemonic = encode(step)
        lines.append(f"    /* {mnemonic} */")
        word = int.from_bytes(raw[:4], "big")
        if step.op == "permute":
            second = int.from_bytes(raw[2:4], "big")
            a = (second >> 11) & 15
            halves = ", ".join(str((cfg >> (4*j)) & 15) for j in range(16))
            lines.append(f"    r[{second & 15}] = (xc_u8)__builtin_shufflevector("
                         f"(xc_h16)r[{a}], (xc_h16)r[{a}], {halves});")
        elif step.op == "vmpyx":
            cfg = None
            a, b = (word >> 15) & 15, (word >> 8) & 15
            lines.extend([f"    xc_u8 z = r[{a}], lag = r[{b}];",
                          "    xc_w8 i = (xc_w8)(z << 16) >> 16, q = (xc_w8)z >> 16;",
                          "    xc_w8 u = (xc_w8)(lag << 16) >> 16, v = (xc_w8)lag >> 16;",
                          "    xc_u8 re = (xc_u8)(i*u) + (xc_u8)(q*v);",
                          "    xc_u8 im = (xc_u8)(q*u - i*v);"])
            for reg, indices in zip((word & 15, raw[-1] & 15), masks[:2]):
                ids = ", ".join(map(str, indices))
                lines.append(f"    r[{reg}] = __builtin_shufflevector(re, im, {ids});")
        else:
            first = int.from_bytes(raw[:2], "big")
            second = int.from_bytes(raw[2:4], "big")
            if step.op in ("vshift", "vshiftw"):
                a = f"r[{(second >> 5) & 15}]"
                d = (second >> 9) & 15
                b = None
            else:
                a = f"r[{(second >> 5) & 15}]"
                breg = (((first >> 14) & 1) << 3) | (((second >> 13) & 1) << 2) | (second & 3)
                b = f"r[{breg}]"
                d = (second >> 9) & 15
            expr = {"vand": f"{a} & {b}", "vxor": f"{a} ^ {b}",
                    "vadd16": f"(xc_u8)((xc_h16){a} + (xc_h16){b})",
                    "vadd32": f"{a} + {b}",
                    "vshift": f"(xc_u8)((xc_w8){a} >> {-control if control else 0})",
                    "vshiftw": f"(xc_u8)((xc_h16){a} >> {-control if control else 0})"}[step.op]
            lines.append(f"    r[{d}] = {expr};")
    lines.append(f"    *prev = r[6][{last}];")
    lines.append("""    *px = (int32_t)r[7][6];
    *py = (int32_t)r[7][7];
    for (unsigned j = 0; j < 4; ++j) {
        fx[j] = (int32_t)r[1][2*j];
        fy[j] = (int32_t)r[1][2*j+1];
    }
}""")
    return "\n".join(lines)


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
