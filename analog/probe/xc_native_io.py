# SPDX-License-Identifier: GPL-2.0-only
"""Offline XC4500 group fragment with relative IQ, selector and output cursors."""
import argparse
from pathlib import Path
import struct

from xc_native_group import decode, group
from xc_native_phase import verify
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
            packets.extend(load(0, r, 32) for r in s.outputs)
        elif s.op in ("config", "mask"):
            pos += 1
            packets.append(load(1, s.outputs[0], 32 if pos < len(table) else -32*(pos-1)))
        elif s.op == "magnitude":
            # Use aligned register groups for the two stores.
            for src, dst in ((1, 4), (5, 8)):
                packets.append(encoded(Step("vand", (src, src), (dst,))))
                packets.append(store(dst))
        else:
            packets.append(encoded(s))
    return packets, b"".join(struct.pack("<8I", *row) for row in table)


def replay(data, pool, plain=False):
    """Model byte post-increments and rebuild host operations from packet bytes."""
    packets, expected = assemble(plain)
    if pool != expected or data != b"".join(raw for raw, _ in packets):
        raise ValueError("fragment or selector table differs from schedule")
    seq = []
    control = None
    cursor = [0, 0, 0]
    outputs = []
    pos = 0
    while pos < len(data):
        size = 4 if data[pos:pos+2] == b"\xbf\xf4" else 6
        raw = data[pos:pos+size]
        pos += size
        word = int.from_bytes(raw[:4], "big")
        if raw[0] == 0xc7:
            base = (word >> 3) & 7
            imm = ((int.from_bytes(raw[4:], "big") & 1023) << 6) | ((word >> 13) & 32)
            stride = (imm ^ 32768) - 32768
            if base == 2:
                reg = (word >> 13) & 12
                if store(reg)[0] != raw or stride != 32:
                    raise ValueError("invalid output transfer")
                outputs.append(reg)
            else:
                reg = ((word >> 15) & 3) | ((word >> 17) & 12)
                if load(base, reg, stride)[0] != raw:
                    raise ValueError("invalid input transfer")
                if base == 0:
                    seq.append(Step("input", (), (reg,), cursor[0]//4))
                else:
                    if not 0 <= cursor[1] <= len(pool)-32:
                        raise ValueError("selector outside table")
                    words = struct.unpack_from("<8I", pool, cursor[1])
                    seq.append(Step("mask", (), (reg,), words))
            cursor[base] += stride
        else:
            step = decode(raw, control)
            if set(outputs).intersection(step.outputs):
                raise ValueError("stored register overwritten before host readback")
            if encoded(step)[0] != raw:
                raise ValueError("invalid arithmetic packet")
            if step.op == "vmovi":
                control = step.value
            seq.append(step)
    if cursor != [128, 0, 64] or outputs != [4, 8]:
        raise ValueError("unexpected cursor or output order")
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
