# SPDX-License-Identifier: GPL-2.0-only
"""Allocate XC4500 logical arithmetic across a complete Watch /4 filter group."""
import argparse
from collections import Counter
from pathlib import Path
from dataclasses import dataclass

from xc_filter_ops import packet
from xc_products import packet as multiply, verify_packets
from xc_observe import NAMES
from xc_route import lower, permute, plan, routes


@dataclass(frozen=True)
class Step:
    op: str
    inputs: tuple
    outputs: tuple
    value: object = None


def graph(layout):
    times, _, _ = plan(layout)
    selectors = routes(layout)
    # vi6 and vi7 retain whole vectors. Select the trailing word/pair in place.
    selectors["previous_iq"] = [times.index(7) if i == 0 else i
                                for i in selectors["previous_iq"]]
    selectors["fir_left"][:2] = [6, 7]
    steps = []

    def op(name, *args, dst=None, value=None):
        output = dst or f"t{len(steps)}"
        steps.append(Step(name, args, (output,), value))
        return output

    def gather(key, a, b, dst=None):
        cfg, mask, ops, result = lower(selectors[key])
        names = {1: a, 2: b}
        if any(raw[:2] == b'\xaf\x77' for raw, _ in ops):
            config = op("config", value=cfg)
        if any(mask) and not all(mask):
            names[9] = op("mask", value=mask)
        for raw, _ in ops:
            first = int.from_bytes(raw[:2], "big")
            second = int.from_bytes(raw[2:4], "big")
            if first == 0xaf77:
                names[second & 15] = op("permute", names[(second >> 11) & 15], config)
            else:
                low = first & 0xff
                code = {0xe6: "vxor", 0xe5: "vand"}[low]
                d = (second >> 9) & 15
                b = (((first >> 14) & 1) << 3) | (((second >> 13) & 1) << 2) | (second & 3)
                names[d] = op(code, names[(second >> 5) & 15], names[b],
                              dst=dst if d == result else None)
        return names[result]

    a = gather("raw_even", "lo", "hi")
    b = gather("raw_odd", "lo", "hi")
    common = op("vand", a, b)
    delta = op("vxor", a, b)
    half = op("vshiftw", delta, value=-1)
    z = op("vadd16", common, half, dst="current")
    lag = gather("previous_iq", "prev", z, dst="lag")
    op("vadd32", z, "zero", dst="next_iq")
    steps.append(Step("vmpyx", (z, lag), ("product0", "product1")))
    # Free both product registers before the next selector overwrites vi8/vi9.
    first = op("vshift", "product0", value=-3)
    second = op("vshift", "product1", value=-3)
    even = gather("product_even", first, second)
    odd = gather("product_odd", first, second)
    left = gather("fir_left", "carry", odd)
    op("vadd32", odd, "zero", dst="next_pair")
    outer = op("vadd32", left, odd)
    double = op("vadd32", even, even)
    op("vadd32", outer, double, dst="result")
    return steps


INITIAL = {"zero": 0, "lo": 1, "hi": 2, "prev": 6, "carry": 7}
FIXED = {"current": 10, "lag": 11, "next_iq": 6, "next_pair": 7,
         "product0": 8, "product1": 9, "result": 1}


def allocate(steps, *, reserved=()):
    """Last-use allocation. No output may alias an input in the same step."""
    live = INITIAL.copy()
    uses = Counter(name for step in steps for name in step.inputs)
    uses.update(("next_iq", "next_pair", "result"))
    control = None
    for step in steps:
        if step.op in ("vshift", "vshiftw") and control != step.value:
            control = step.value
            yield Step("vmovi", (), (), control)
        inputs = tuple(live[name] for name in step.inputs)
        for name in step.outputs:
            reg = {"config": 8, "mask": 9}.get(step.op, FIXED.get(name))
            if reg is None:
                reg = next((r for r in (2, 3, 4, 5, 1, 10, 11) if r not in live.values() and r not in reserved), None)
            if reg is None or reg in reserved or reg in live.values() or name in live:
                raise ValueError(f"register conflict for {step} with {live}")
            live[name] = reg
        yield Step(step.op, inputs, tuple(live[name] for name in step.outputs), step.value)
        for name in step.inputs:
            uses[name] -= 1
            if not uses[name]:
                del live[name]
    if live != {"next_iq": 6, "next_pair": 7, "result": 1}:
        raise ValueError(f"unexpected final state {live}")


def encode(step):
    if step.op == "vmovi":
        if step.value not in (-1, -3):
            raise ValueError("unexpected control value")
        raw = (0xbff40000 | (step.value & 63)).to_bytes(4, "big")
        return raw, f"VB.vmovi #0x{step.value & 0xffffffff:08X},vc0"
    if step.op in ("config", "mask"):
        return None   # constant provisioning is an explicit host assumption
    if step.op == "permute":
        return permute(step.inputs[0], step.outputs[0])
    if step.op == "vmpyx":
        return multiply(*step.inputs, *step.outputs)
    a, *b = step.inputs
    return packet(step.op, a, b[0] if b else None, step.outputs[0])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", type=Path, help="TRACE32 SIM files directory")
    args = parser.parse_args()
    for title, layout in (("paired", NAMES), ("split", NAMES[::2]+NAMES[1::2])):
        seq = list(allocate(graph(layout)))
        packets = []
        print(f"Synthetic {title} layout")
        for step in seq:
            encoded = encode(step)
            if encoded is None:
                print(f"  assume vi{step.outputs[0]} = {step.value}")
            else:
                print(" ", encoded[1])
                packets.append(encoded)
        if args.verify:
            verify_packets(args.verify.resolve(strict=True), packets)
        print(f"{title}: {len(packets)} operations, {len(seq)-len(packets)} constant assignments")
