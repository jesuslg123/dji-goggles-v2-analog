# SPDX-License-Identifier: GPL-2.0-only
"""Host-only Watch /4 packet segments with explicit unresolved vector transfers."""
import argparse
import json
from pathlib import Path

from xc_native_phase import allocate, verify
from xc_pipeline import NAMES, Step, constant, encoded, frontend, render


def selectors():
    """Pack masks and the FIR selector into unused selector words."""
    steps = list(frontend(NAMES))
    cursor = 0
    reverse = False
    saved = None
    while cursor < len(steps):
        step = steps[cursor]
        cursor += 1
        if step.op != "config":
            yield step
            continue
        words = list(constant(step))
        if steps[cursor].op == "mask":
            mask = steps[cursor].value
            cursor += 1
            if mask[0] != 0:
                raise ValueError("unexpected gather polarity")
            if saved is not None:
                if tuple(words[:2]) != saved[:2]:
                    raise ValueError("unexpected FIR selector")
                words = saved
                saved = None
                yield Step("vand", (1, 1), (8,))
                bit = 30
            elif mask[1]:
                # Previous-IQ selector [7,4,5,6,0,1,2,3]. vi1 is dead
                # until FIR. Preserve its next selector across vmpyx.
                nxt = next(s for s in steps[cursor:] if s.op == "config")
                fir = constant(nxt)
                words[2:] = [0x60000000]*6
                words[7], words[4] = fir[:2]
                saved = tuple(words[(step.value >> (8*k+1)) & 7] for k in range(8))
                if saved[:2] != fir[:2]:
                    raise ValueError("FIR selector packing changed")
                yield Step("mask", (), (8,), tuple(words))
                yield Step("vand", (8, 8), (11,))
                yield Step("permute", (11, 8), (1,))
                bit = 29
            else:
                # Raw IQ and bridge selectors have both top bits set.
                # Reverse gather sources to use the complement of the mask.
                words[2:] = [v ^ 0xffffffff for v in mask[2:]]
                yield Step("mask", (), (8,), tuple(words))
                bit = 31
            reverse = bool(words[0] >> bit & 1)
            if any((((v >> bit) & 1) ^ reverse) != (m & 1) for v, m in zip(words, mask)):
                raise ValueError("packed selector cannot reproduce gather mask")
            src = 8
            if bit != 31:
                yield Step("vmovi", (), (), 31-bit)
                yield Step("vshift", (8,), (11,), 31-bit)
                src = 11
            yield Step("vmovi", (), (), -31)
            yield Step("vshift", (src,), (9,), -31)
        else:
            yield step
        a, b = steps[cursor:cursor+2]
        if a.op != "permute" or b.op != "permute":
            raise ValueError("expected two gather sources")
        cursor += 2
        if reverse:
            yield Step("permute", b.inputs, a.outputs)
            yield Step("permute", a.inputs, b.outputs)
        else:
            yield a
            yield b
    if saved is not None:
        raise ValueError("unused FIR selector")


def plain_selectors():
    known = {}
    for step in frontend(NAMES):
        if step.op in ("config", "mask") and known.get(step.outputs[0]) == constant(step):
            continue
        for reg in step.outputs:
            known.pop(reg, None)
        if step.op in ("config", "mask"):
            known[step.outputs[0]] = constant(step)
        yield step


def group(*, plain=False):
    # Keep vi0 = 1 for the entire loop. Copies use x & x.
    for step in (plain_selectors() if plain else selectors()):
        if step.op == "vadd32" and step.inputs[1] == 0:
            step = Step("vand", (step.inputs[0],)*2, step.outputs)
        if 0 in step.inputs or 0 in step.outputs:
            raise ValueError("unexpected vi0 dependency in FIR")
        yield step
    phase, angle, magnitude = allocate()
    if (angle, magnitude) != (1, 5):
        raise ValueError("unexpected phase outputs")
    yield from phase
    yield Step("magnitude", (5,), ())


def bundle(*, plain=False):
    blocks = []
    loads = []
    for step in group(plain=plain):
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
    if doc != bundle() and doc != bundle(plain=True):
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
    parser.add_argument("--plain", action="store_true", help="keep separate mask loads")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", type=Path)
    mode.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if args.replay:
        args.replay.write_text(replay(json.loads(args.bundle.read_text())))
    else:
        doc = bundle(plain=args.plain)
        packets = [encoded(s) for s in group(plain=args.plain) if encoded(s)]
        if args.verify:
            verify(args.verify.resolve(strict=True), packets)
        args.bundle.write_text(json.dumps(doc, indent=2) + "\n")
        print(len(packets), "packets,", sum(len(p[0]) for p in packets), "bytes,",
              len(doc["blocks"]), "segments,", sum(len(b["loads"]) for b in doc["blocks"]),
              "unresolved vector loads")
