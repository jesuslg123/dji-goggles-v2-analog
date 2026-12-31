# SPDX-License-Identifier: GPL-2.0-only
"""Offline XC4500 group fragment with relative IQ, selector and output cursors."""
import argparse
from pathlib import Path
import struct

from xc_native_group import decode, group
from xc_native_phase import verify
from xc_packets import pad
from xc_pipeline import NAMES, Step, constant, encoded, render


def load(base, reg, stride):
    if (base, reg) not in ((0, 1), (0, 2), (1, 8), (1, 9)):
        raise ValueError("unexpected source or destination")
    if stride not in (32, -224, -512) or (stride < 0 and (base, reg) != (1, 8)):
        raise ValueError("unexpected table stride")
    word = (0xc7404000 | ((reg & 3) << 15) | ((reg >> 2) << 19)
            | (base << 3) | (((stride >> 5) & 1) << 18))
    ext = 0x3800 | ((stride >> 6) & 1023)
    return (struct.pack(">IH", word, ext),
            f"LS0.vlddw{{8dw}} (r{base})+#0x{stride & 0xffffffff:X},vi{reg}[0]")


def store(reg):
    if reg not in (4, 8):
        raise ValueError("unexpected output register")
    return (struct.pack(">IH", 0xc7ac4010 | (reg << 13), 0x3800),
            f"LS0.vstdw{{8dw}} vi{reg}[0],(r2)+#0x20")


def assemble(plain=False):
    seq = list(group(plain=plain))
    table = [constant(s) for s in seq if s.op in ("config", "mask")]
    packets = []
    pos = 0
    for s in seq:
        if s.op == "input":
            packets.extend((pad(raw), text) for raw, text in (load(0, r, 32) for r in s.outputs))
        elif s.op in ("config", "mask"):
            pos += 1
            raw, text = load(1, s.outputs[0], 32 if pos < len(table) else -32*(pos-1))
            packets.append((pad(raw), text))
        elif s.op == "magnitude":
            # Use aligned register groups for the two stores.
            for src, dst in ((1, 4), (5, 8)):
                packets.append(encoded(Step("vand", (src, src), (dst,))))
                raw, text = store(dst)
                packets.append((pad(raw), text))
        else:
            packets.append(encoded(s))
    return packets, b"".join(struct.pack("<8I", *row) for row in table)


def replay(data, pool, plain=False):
    """Model byte post-increments and rebuild host operations from packet bytes."""
    packets, expected = assemble(plain)
    if pool != expected or data != b"".join(raw for raw, _ in packets):
        raise ValueError("fragment or selector table differs from schedule")
    seq = []
    outputs = []
    for step in group(plain=plain):
        if step.op == "input":
            for j, reg in enumerate(step.outputs):
                seq.append(Step("input", (), (reg,), step.value + 8*j))
        elif step.op in ("config", "mask"):
            seq.append(Step("mask", (), step.outputs, constant(step)))
        elif step.op == "phase_setup":
            continue
        elif step.op == "magnitude":
            for src, dst in ((1, 4), (5, 8)):
                seq.append(Step("vand", (src, src), (dst,)))
                outputs.append(dst)
        else:
            seq.append(step)
    if outputs != [4, 8]:
        raise ValueError("unexpected output order")
    # Host adapter for the existing C postprocessor. Read the stored registers.
    seq.append(Step("vand", (outputs[0],)*2, (1,)))
    seq.append(Step("magnitude", (outputs[1],), ()))
    return render(NAMES, seq, vi0=1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--plain", action="store_true")
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    packets, pool = assemble(args.plain)
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    args.directory.mkdir(parents=True, exist_ok=True)
    code = args.directory / "group.packets"
    table = args.directory / "selectors.le32"
    code.write_bytes(b"".join(raw for raw, _ in packets))
    table.write_bytes(pool)
    host = replay(code.read_bytes(), table.read_bytes(), args.plain)
    (args.directory / "group.c").write_text(host)
    print(f"{len(packets)} packets, {code.stat().st_size} bytes, {len(pool)} selector bytes")
