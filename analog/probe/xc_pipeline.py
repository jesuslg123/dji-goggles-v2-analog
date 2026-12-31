# SPDX-License-Identifier: GPL-2.0-only
"""Generate a standalone C99 Watch /4 receiver kernel from the logical schedules."""
import argparse
import json
from pathlib import Path
import re
import sys

from xc_phase import allocate_phase, encode_phase
from xc_packets import pad, phase_setup
from xc_products import verify_packets
from xc_route import NAMES, classify, lower, plan
from xc_schedule import Step, allocate, encode, graph

ROOT = Path(__file__).resolve().parents[1]


def bridge():
    """vi5 and vi1 hold four interleaved pairs each. Produce vi1=X and vi2=Y."""
    for parity, dst in ((1, 2), (0, 3)):
        cfg, mask, _, _ = lower(list(range(parity, 16, 2)))
        yield Step("config", (), (8,), cfg)
        if parity == 1:  # Both gathers take their upper four words from vi1.
            yield Step("mask", (), (9,), mask)
        yield Step("permute", (5, 8), (4,))
        yield Step("permute", (1, 8), (10,))
        yield Step("vxor", (4, 10), (11,))
        yield Step("vand", (11, 9), (10,))
        yield Step("vxor", (4, 10), (dst,))
    yield Step("vadd32", (3, 0), (1,))


def frontend(layout):
    """Yield physical register operations, including input and magnitude transfers."""
    for half in range(2):
        yield Step("input", (), (1, 2), 16*half)
        yield from allocate(graph(layout), reserved=(5,) if half else ())
        if not half:
            yield Step("vadd32", (1, 0), (5,))
    yield from bridge()


def program(layout):
    yield from frontend(layout)
    phase, result = allocate_phase()
    saved = False
    for step in phase:
        yield step
        if not saved and step.op == "vadd32":
            yield Step("magnitude", step.outputs, ())
            saved = True
    if not saved or result != 1:
        raise ValueError("unexpected phase interface")


def encoded(step):
    if step.op in ("input", "magnitude", "config", "mask", "constant"):
        return None
    if step.op == "phase_setup":
        return phase_setup(step.value)
    if step.op in ("vmovi", "vsub32", "vmpy"):
        raw, text = encode_phase(step)
    else:
        raw, text = encode(step)
    return pad(raw), text


def constant(step):
    if step.op == "config":
        return (step.value & 0xffffffff, step.value >> 32) + (0,)*6
    if step.op == "constant":
        return (step.value,)*8
    return step.value


def emit_group(layout, seq):
    """C backend. Each assignment is a logical vector operation over eight words."""
    times, _, masks = plan(layout)
    pool = {}
    body = []
    control = None
    def emit(line):
        body.append("    " + line)

    for step in seq:
        op = step.op
        if set(step.inputs) & set(step.outputs) or any(
                i < 0 or i > 11 for i in step.inputs + step.outputs):
            raise ValueError(step)
        if op == "phase_setup":
            continue
        if op == "input":
            for j, d in enumerate(step.outputs):
                emit(f"LANES r[{d}][k] = iq[{step.value + 8*j}+k];")
            continue
        if op == "magnitude":
            emit(f"LANES mag[k] = r[{step.inputs[0]}][k];")
            continue
        if op in ("config", "constant", "mask"):
            idx = pool.setdefault(constant(step), len(pool))
            emit(f"LANES r[{step.outputs[0]}][k] = constants[{idx}][k];")
            continue
        raw, line = encoded(step)
        emit(f"/* {line} */")
        if op == "vmovi":
            control = step.value
            continue
        d = step.outputs[0]
        a = step.inputs[0]
        if op == "permute":
            emit(f"xc_permute(r[{d}], r[{a}], r[8]);")
        elif op == "vmpyx":
            b = step.inputs[1]
            emit(f"xc_product(parts, r[{a}], r[{b}]);")
            for reg, indices in zip(step.outputs, masks[:2]):
                for k, i in enumerate(indices):
                    emit(f"r[{reg}][{k}] = parts[{i}];")
        elif op in ("vshift", "vshiftw"):
            if control != step.value:
                raise ValueError("shift control mismatch")
            if op == "vshiftw":
                if control != -1:
                    raise ValueError("unsupported halfword shift")
                expr = f"xc_half(r[{a}][k])"
            elif control > 0:
                expr = f"r[{a}][k] << {control}"
            else:
                expr = f"(uint32_t)((int32_t)r[{a}][k] >> {-control})"
            emit(f"LANES r[{d}][k] = {expr};")
        else:
            b = step.inputs[1]
            lhs, rhs = f"r[{a}][k]", f"r[{b}][k]"
            if op == "vadd16":
                expr = f"xc_add16({lhs}, {rhs})"
            elif op == "vmpy":
                expr = f"(uint32_t)((int32_t)(int16_t){lhs} * (int16_t){rhs})"
            else:
                symbol = {"vadd32": "+", "vsub32": "-", "vand": "&", "vxor": "^"}[op]
                expr = f"{lhs} {symbol} {rhs}"
            emit(f"LANES r[{d}][k] = {expr};")
    constants = ",\n".join("    {" + ", ".join(f"0x{v:08x}U" for v in row) + "}" for row in pool)
    return constants, "\n".join(body), times.index(7)


def generate(layout, native_replay=False):
    seq = frontend(layout) if native_replay else program(layout)
    return render(layout, seq, native_replay=native_replay)


def render(layout, seq, *, native_replay=False, vi0=0):
    constants, body, last = emit_group(layout, list(seq))
    if native_replay:
        body += """
    int32_t x[8], y[8], angles[8];
    LANES { x[k] = (int32_t)r[1][k]; y[k] = (int32_t)r[2][k]; }
    xc_angle8(x, y, angles, mag);
    LANES r[1][k] = (uint32_t)angles[k];"""
    header = (ROOT / "kmod/analog_neon.h").read_text()
    state = re.search(r"struct fm_neon_state \{.*?\n\};", header, re.S).group()
    template = (ROOT / "probe/xc_pipeline.c.in").read_text()
    if native_replay:
        template = template.replace("@STATE@", '#include "xc_angle.h"\n@STATE@')
    return (template.replace("@STATE@", state).replace("@POOL@", constants)
            .replace("@VI0@", str(vi0)).replace("@BODY@", body).replace("@LAST@", str(last)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--synthetic", action="store_true")
    source.add_argument("--worksheet", type=Path)
    parser.add_argument("--native-replay", action="store_true",
                        help="use the host header decoded from phase.packets")
    parser.add_argument("--verify", type=Path, help="check the logical packets in TRACE32 SIM")
    args = parser.parse_args()
    layout = NAMES
    if args.worksheet:
        try:
            matches = classify(json.loads(args.worksheet.read_text()))
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        if len(matches) != 1 or matches[0][:3] != ("wrap32", 1, False):
            parser.error("incompatible Watch /4 product layout")
        layout = matches[0][3]
    if args.verify and args.native_replay:
        parser.error("verify the native fragment with xc_native_phase.py")
    if args.verify:
        seq = list(program(layout))
        packets = [encoded(s) for s in seq if encoded(s) is not None]
        verify_packets(args.verify.resolve(strict=True), packets)
        print(f"{len(packets)} decoded, {len(seq)-len(packets)} C data transfers")
    else:
        sys.stdout.write(generate(layout, args.native_replay))
