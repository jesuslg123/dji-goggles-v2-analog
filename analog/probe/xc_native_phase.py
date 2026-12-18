# SPDX-License-Identifier: GPL-2.0-only
"""Straight-line XC4500 phase fragment. No entry, return, memory or timing."""
import argparse
from collections import Counter
from pathlib import Path
import re

from ceva_sim import simulate
from xc_phase import phase, encode_phase, generate
from xc_schedule import Step


def lower():
    """SSA expansion with a single live-in constant (eight ones in vi0)."""
    ops = []
    def emit(name, *args, value=None):
        out = len(ops) + 10
        ops.append(Step(name, args, (out,), value))
        return out

    def power(n):
        return emit("vshift", 0, value=n)

    original, result = phase()
    ids = {1: 1, 2: 2}
    magnitude = None
    small = None
    for s in original:
        v = s.value
        if s.op != "constant":
            dst = emit(s.op, *(ids[i] for i in s.inputs), value=v)
            if s.op == "vadd32" and magnitude is None:
                magnitude = dst
        elif v == 1:
            dst = 0
        elif v == 11003:
            # 2811 = 11 * 256 - 5. Reuse it for both polynomial coefficients.
            five = emit("vadd32", power(2), 0)
            eleven = emit("vadd32", emit("vadd32", five, five), 0)
            small = emit("vsub32", emit("vshift", eleven, value=8), five)
            dst = emit("vadd32", power(13), small)
        elif v == 2811 and small is not None:
            dst = small
        elif v > 1 and (v & (v+1)) == 0:
            dst = emit("vsub32", power(v.bit_length()), 0)
        elif v > 1 and (v & (v-1)) == 0:
            dst = power(v.bit_length()-1)
        else:
            raise ValueError(f"unhandled constant {v}")
        ids[s.outputs[0]] = dst
    return ops, ids[result], magnitude


def allocate():
    ops, angle, mag = lower()
    uses = Counter(i for op in ops for i in op.inputs)
    uses.update([angle, mag, 0])
    regs = {0: 0, 1: 1, 2: 2}
    seq = []
    control = None
    for op in ops:
        if op.op == "vshift" and control != op.value:
            control = op.value
            seq.append(Step("vmovi", (), (), control))
        free = [r for r in range(1, 12) if r not in (6, 7) and r not in regs.values()]
        if not free:
            raise ValueError(f"no register at {op}")
        dst = free[0]
        seq.append(Step(op.op, tuple(regs[i] for i in op.inputs), (dst,), op.value))
        regs[op.outputs[0]] = dst
        for i in op.inputs:
            uses[i] -= 1
            if not uses[i]:
                del regs[i]
    return seq, regs[angle], regs[mag]


def unpack(data):
    """Parse only this kernel's packet subset and check the register contract."""
    seq, angle, mag = allocate()
    packets = []
    pos = 0
    for step in seq:
        expected, text = encode_phase(step)
        size = 4 if data[pos:pos+2] == b"\xbf\xf4" else 6
        raw = data[pos:pos+size]
        if raw != expected:
            raise ValueError(f"unexpected packet at byte {pos}")
        packets.append((raw, text))
        pos += size
    if pos != len(data):
        raise ValueError("trailing bytes")
    return packets, angle, mag


def verify(root, packets):
    data = b"".join(raw for raw, _ in packets)
    commands = []
    for j in range(0, len(data), 32):
        values = " ".join(f"0x{v:02x}" for v in data[j:j+32])
        commands.append(f"Data.Set P:0x{0x100+j:x} %Byte {values}")
    commands.append(f"WinPrint.Data.List P:0x100--0x{0x100+len(data)-2:x}")
    _, listing = simulate(root, "CEVA-XC4500", "\n".join(commands))
    rows = re.findall(r"^\s*P:([\dA-F]+) +\*([\dA-F]+) +(.+)$", listing, re.M)
    if len(rows) != len(packets):
        raise ValueError(f"{len(rows)} rows, expected {len(packets)}")
    pc = 0x100
    for (addr, code, name), (raw, text) in zip(rows, packets):
        actual = (int(addr, 16), bytes.fromhex(code), " ".join(name.partition(";")[0].split()))
        # TRACE32 may omit a leading zero for small immediates.
        text = re.sub(r"#0x0([0-9]),", r"#0x\1,", text)
        if actual != (pc, raw, text):
            raise ValueError((actual, (pc, raw, text)))
        pc += len(raw)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--replay", type=Path, help="read existing packets and emit host header")
    args = parser.parse_args()
    if args.replay:
        parsed = unpack(args.output.read_bytes())
        args.replay.write_text(generate(parsed) + "\n")
        raise SystemExit(0)
    seq, angle, mag = allocate()
    packets = [encode_phase(s) for s in seq]
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    data = b"".join(raw for raw, _ in packets)
    args.output.write_bytes(data)
    print(f"{len(seq)} packets, {len(data)} bytes, angle vi{angle}, magnitude vi{mag}")
