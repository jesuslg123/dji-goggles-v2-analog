# SPDX-License-Identifier: GPL-2.0-only
"""Logical XC4500 phase operations and host replay. No native timing model."""
import argparse
from collections import Counter
from pathlib import Path
import struct

from xc_filter_ops import packet
from xc_packets import PAD
from xc_products import verify_packets
from xc_schedule import Step


def phase(ratio_only=False):
    steps = []

    def op(name, *args, value=None):
        out = len(steps) + 10
        steps.append(Step(name, args, (out,), value))
        return out

    def c(v): return op("constant", value=v)
    def add(a, b): return op("vadd32", a, b)
    def sub(a, b): return op("vsub32", a, b)
    def mul(a, b): return op("vmpy", a, b)
    def xor(a, b): return op("vxor", a, b)
    def band(a, b): return op("vand", a, b)
    def shift(a, bits): return op("vshift", a, value=bits)
    def sign(a): return shift(a, -31)
    def flip(a, s): return sub(xor(a, s), s)
    def select(a, b, mask): return xor(a, band(xor(a, b), mask))

    if ratio_only:
        delta, den = 1, 2
    else:
        sx, sy = sign(1), sign(2)
        x, y = flip(1, sx), flip(2, sy)
        total = add(x, y)
        # Keep the original sum for decisions. Rounding x and y separately
        # can lose a carry and change the next threshold comparison.
        for bits in (16, 8, 4, 2, 1):
            mask = sign(total) if bits == 16 else sign(sub(c((1 << (15+bits))-1), total))
            x = select(x, shift(x, -bits), mask)
            y = select(y, shift(y, -bits), mask)
            if bits == 16:
                # The only high-bit sum in the FIR range is 2^31.
                total = add(x, y)
            elif bits != 1:
                total = select(total, shift(total, -bits), mask)
        delta, den = sub(x, y), add(add(x, y), c(1))

    # Non-restoring division. High bits hold the signed remainder and
    # low bits collect *inverted* quotient digits from the previous sign.
    neg = sign(delta)
    n = flip(delta, neg)
    w, d = shift(n, 14), shift(den, 14)
    for _ in range(13):
        w = sub(add(w, w), xor(d, sign(w)))
    digits = sub(add(w, w), sign(w))
    mask = c(8191)
    q = xor(band(digits, mask), mask)
    r = flip(q, neg)
    if ratio_only:
        return steps, r

    # Only these two products require multiply. Both operands fit int16.
    slope = sub(c(11003), shift(mul(q, c(2811)), -13))
    angle = sub(c(4096), shift(mul(r, slope), -14))
    angle = select(angle, sub(c(16384), angle), sx)
    return steps, flip(angle, sy)


def allocate_phase(ratio_only=False):
    steps, output = phase(ratio_only)
    uses = Counter(i for s in steps for i in s.inputs)
    regs = {1: 1, 2: 2}
    schedule = []
    control = None
    for s in steps:
        if s.op == "vshift" and control != s.value:
            control = s.value
            schedule.append(Step("vmovi", (), (), control))
        # Avoid vi0 and leave both persistent filter histories untouched.
        free = [i for i in (1, 2, 3, 4, 5, 8, 9, 10, 11) if i not in regs.values()]
        if not free:
            raise ValueError(f"register pressure at {s}")
        dst = free[0]
        regs[s.outputs[0]] = dst
        schedule.append(Step(s.op, tuple(regs[i] for i in s.inputs), (dst,), s.value))
        for i in s.inputs:
            uses[i] -= 1
            if uses[i] == 0:
                del regs[i]
    return schedule, regs[output]


def encode_phase(s):
    if s.op == "constant":
        return None
    if s.op == "vmovi":
        v = s.value
        if not -32 <= v < 32:
            raise ValueError(v)
        raw = (0xbff40000 | (v & 63)).to_bytes(4, "big")
        return raw, f"VB.vmovi #0x{v & 0xffffffff:02X},vc0"
    a, d = s.inputs[0], s.outputs[0]
    b = s.inputs[1] if len(s.inputs) == 2 else None
    if s.op == "vmpy":
        # Hardware-valid workaround [C]: self-permute each operand with
        # cfgi8 before the multiply, with pipeline spacing between packets.
        pa = struct.pack(">HH", 0xaf77, (a << 11) | 0x0600 | a)
        pb = struct.pack(">HH", 0xaf77, (b << 11) | 0x0600 | b)
        vm = (0xee040000 | (a << 14) | (b << 6)).to_bytes(4, "big") + bytes((0x38, 0xe0 | d))
        return (pa + PAD + pb + PAD + vm,
                f"VA.vmpy{{8op}} vi{a}[0]l,vi{b}[0]l,vi{d}[0]")
    if s.op == "vsub32":
        return packet(s.op, a, b, d)
    return packet(s.op, a, b, d)


def replay(ratio_only, native=None):
    """Replay the quotient test in four lanes and the integrated angle in eight."""
    if native is None:
        seq, result = allocate_phase(ratio_only)
        mag = None
    else:
        seq, result, mag = native
    if ratio_only:
        out = ["static inline xc_s4 xc_ratio4(xc_s4 x, xc_u4 y)", "{",
               "    typedef xc_u4 vu;", "    typedef xc_s4 vs;",
               "    vu r[12];", "    r[1] = (vu)x;", "    r[2] = y;"]
    else:
        out = ["static inline void xc_angle8(const int32_t *fx, const int32_t *fy,",
               "                             int32_t *angles, uint32_t *magnitudes)", "{",
               "    typedef uint32_t vu __attribute__((vector_size(32)));",
               "    typedef int32_t vs __attribute__((vector_size(32)));",
               "    vu r[12];",
               "    __builtin_memcpy(&r[1], fx, sizeof(vu));",
               "    __builtin_memcpy(&r[2], fy, sizeof(vu));"]
    if native is not None:
        out.append("    r[0] = (vu){0} + 1U;")
    magnitude_stored = False
    control = None
    for s in seq:
        if s.op == "constant":
            out.append(f"    r[{s.outputs[0]}] = (vu){{0}} + {s.value}U;")
            continue
        if s.op == "vmovi":
            control = s.value
            continue
        d, a = s.outputs[0], s.inputs[0]
        if s.op == "vmpy":
            b = s.inputs[1]
            expr = (f"(vu)((((vs)(r[{a}] << 16)) >> 16) * "
                    f"(((vs)(r[{b}] << 16)) >> 16))")
            mnemonic = f"VA.vmpy{{8op}} vi{a}[0]l,vi{b}[0]l,vi{d}[0]"
        elif s.op == "vshift":
            if control > 0:
                expr = f"r[{a}] << {control}"
            else:
                expr = f"(vu)((vs)r[{a}] >> {-control})"
            mnemonic = f"VB.vshift{{8op,ar}} vi{a}[0],vc0,vi{d}[0]"
        else:
            b = s.inputs[1]
            op = {"vadd32": "+", "vsub32": "-", "vxor": "^", "vand": "&"}[s.op]
            expr = f"r[{a}] {op} r[{b}]"
            mnemonic = s.op
        out.append(f"    r[{d}] = {expr}; /* {mnemonic} */")
        # First sum is the unscaled L1 magnitude. Save before normalization.
        if native is None and not ratio_only and not magnitude_stored and s.op == "vadd32":
            out.append(f"    __builtin_memcpy(magnitudes, &r[{d}], sizeof(vu));")
            magnitude_stored = True
    if ratio_only:
        out.append(f"    return (vs)r[{result}];")
    else:
        if native is not None:
            out.append(f"    __builtin_memcpy(magnitudes, &r[{mag}], sizeof(vu));")
        else:
            assert magnitude_stored
        out.append(f"    __builtin_memcpy(angles, &r[{result}], sizeof(vu));")
    out.append("}")
    return "\n".join(out)


def generate(native=None):
    return """/* SPDX-License-Identifier: GPL-2.0-only */
/* Generated host replay only. Assume wrapping 32-bit arithmetic,
 * signed low-half products, immediate constants and no pipeline stalls. */
#ifndef XC_PHASE_REPLAY_H
#define XC_PHASE_REPLAY_H
#include <stdint.h>
typedef uint32_t xc_u4 __attribute__((vector_size(16)));
typedef int32_t xc_s4 __attribute__((vector_size(16)));
""" + replay(True) + "\n" + replay(False, native) + """
#define XC_ANGLE_LANES 8U
#define xc_angle_batch xc_angle8
#endif"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path, help="verify isolated forms with TRACE32 SIM")
    args = parser.parse_args()
    if args.verify:
        for only in (False, True):
            operations, dst = allocate_phase(only)
            packets = [encode_phase(s) for s in operations if s.op != "constant"]
            verify_packets(args.verify.resolve(strict=True), packets)
            print("quotient" if only else "phase", len(packets), "decoded,",
                  len(operations)-len(packets), "constant assignments, output vi%d" % dst)
    else:
        print(generate())
