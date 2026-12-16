# SPDX-License-Identifier: GPL-2.0-only
"""Host-only Watch /4 packet segments with explicit unresolved vector transfers."""
import argparse
import json
from pathlib import Path

from xc_native_phase import allocate, verify
from xc_pipeline import NAMES, Step, constant, encoded, frontend, render


def group():
    # Keep vi0 = 1 for the entire loop. Copies use x & x.
    known = {}
    for step in frontend(NAMES):
        if step.op == "vadd32" and step.inputs[1] == 0:
            step = Step("vand", (step.inputs[0],)*2, step.outputs)
        if 0 in step.inputs or 0 in step.outputs:
            raise ValueError("unexpected vi0 dependency in FIR")
        if step.op in ("config", "mask") and known.get(step.outputs[0]) == constant(step):
            continue
        for reg in step.outputs:
            known.pop(reg, None)
        if step.op in ("config", "mask"):
            known[step.outputs[0]] = constant(step)
        yield step
    phase, angle, magnitude = allocate()
    if (angle, magnitude) != (1, 5):
        raise ValueError("unexpected phase outputs")
    yield from phase
    yield Step("magnitude", (5,), ())


def bundle():
    blocks = []
    loads = []
    for step in group():
        packet = encoded(step)
        if packet is None:
            if step.op == "magnitude":
                continue
            if step.op == "input":
                loads.extend(dict(reg=r, iq_word=step.value + i*8)
                             for i, r in enumerate(step.outputs))
            else:
                loads.append(dict(reg=step.outputs[0], words=list(constant(step))))
        else:
            if loads:
                blocks.append(dict(loads=loads, packets=""))
                loads = []
            blocks[-1]["packets"] += packet[0].hex()
    return dict(layout=list(NAMES), vi0=1, blocks=blocks, angle=1, magnitude=5)


def decode(raw, control):
    """Extract register operands from the subset used in this schedule."""
    word = int.from_bytes(raw[:4], "big")
    a, b, d = (word >> 5) & 15, raw[-1] & 15, (word >> 9) & 15
    if len(raw) == 4:
        return Step("vmovi", (), (), ((word & 63) ^ 32)-32)
    if word >> 16 == 0xef77:
        return Step("permute", ((word >> 11) & 15, 8), (word & 15,))
    if word >> 20 == 0xd6a:
        return Step("vmpyx", ((word >> 15) & 15, (word >> 8) & 15), (word & 15, b))
    if word >> 18 == 0xee04 >> 2:
        return Step("vmpy", ((word >> 14) & 15, (word >> 6) & 15), (b,))
    code = word & 0xffffe000
    if code in (0xfecc0000, 0xfeda0000):
        op = "vshift" if code == 0xfecc0000 else "vshiftw"
        return Step(op, (a,), (d,), control)
    op = {0xfee40000: "vadd32", 0xfee44000: "vadd16", 0xfee48000: "vsub32",
          0xfee64000: "vxor", 0xfee58000: "vand"}[code]
    return Step(op, (a, b), (d,))


def replay(doc):
    # Reject altered transfer boundaries or bytes before producing host C.
    if doc != bundle():
        raise ValueError("bundle differs from current Watch /4 schedule")
    seq = []
    control = None
    for block in doc["blocks"]:
        for load in block["loads"]:
            reg = (load["reg"],)
            if "iq_word" in load:
                seq.append(Step("input", (), reg, load["iq_word"]))
            else:
                seq.append(Step("mask", (), reg, tuple(load["words"])))
        data = bytes.fromhex(block["packets"])
        pos = 0
        while pos < len(data):
            size = 4 if data[pos:pos+2] == b"\xbf\xf4" else 6
            raw = data[pos:pos+size]
            step = decode(raw, control)
            if encoded(step)[0] != raw:
                raise ValueError(f"packet round trip failed at {pos}")
            if step.op == "vmovi":
                control = step.value
            seq.append(step)
            pos += size
    seq.append(Step("magnitude", (doc["magnitude"],), ()))
    return render(NAMES, seq, vi0=doc["vi0"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", type=Path)
    mode.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if args.replay:
        args.replay.write_text(replay(json.loads(args.bundle.read_text())))
    else:
        doc = bundle()
        packets = [encoded(s) for s in group() if encoded(s)]
        if args.verify:
            verify(args.verify.resolve(strict=True), packets)
        args.bundle.write_text(json.dumps(doc, indent=2) + "\n")
        print(len(packets), "packets,", sum(len(p[0]) for p in packets), "bytes,",
              len(doc["blocks"]), "segments,", sum(len(b["loads"]) for b in doc["blocks"]),
              "unresolved vector loads")
