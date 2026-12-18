# SPDX-License-Identifier: GPL-2.0-only
"""Offline, straight-line Watch /4 postprocessing candidate, 64 samples."""
import argparse
from collections import Counter
from pathlib import Path
import struct

from xc_native_group import decode
from xc_native_phase import verify
from xc_pipeline import Step, encoded
from xc_route import lower

MASK = 0xffffffff


def graph():
    ops = []

    def op(name, *args, value=None):
        out = len(ops)
        ops.append(Step(name, args, (out,), value))
        return out

    def c(v):
        return op("literal", value=(v & MASK,)*8 if isinstance(v, int) else tuple(v))

    def read(base): return op("read", value=base)
    def write(base, x): op("write", x, value=base)
    def add(x, y): return op("vadd32", x, y)
    def sub(x, y): return op("vsub32", x, y)
    def band(x, y): return op("vand", x, y)
    def xor(x, y): return op("vxor", x, y)
    def shift(x, n): return op("vshift", x, value=n)
    def neg(x): return shift(x, -31)
    def choose(x, y, mask): return xor(x, band(xor(x, y), mask))
    def perm(x, indices): return op("permute", x, value=tuple(indices))
    def broadcast(x, lane): return perm(x, [lane]*8)
    def lag(x, prev, n):
        joined = choose(x, prev, c([0]*(8-n)+[MASK]*n))
        return perm(joined, [(i-n) % 8 for i in range(8)])

    prev = read(5)  # lanes 6 and 7 hold the last two raw angles
    last = read(5)  # replicated last valid angle
    env = c(0)
    for _ in range(8):
        x, m = read(0), read(0)
        cap = c(1 << 24)
        env = add(env, choose(m, cap, neg(sub(cap, m))))
        # Parallel prefix: a missing lane takes the closest earlier valid one.
        missing = neg(sub(m, c(8)))
        for n in (1, 2, 4):
            indices = [max(i-n, 0) for i in range(8)]
            x = choose(x, perm(x, indices), missing)
            missing = band(missing, perm(missing, indices))
        x = choose(x, last, missing)
        left = lag(x, prev, 2)
        center = lag(x, prev, 1)
        low = choose(left, x, neg(sub(x, left)))
        high = xor(xor(left, x), low)
        limit = c(6500)
        above = neg(sub(limit, sub(center, high)))
        below = neg(sub(limit, sub(low, center)))
        write(2, choose(choose(center, high, above), low, below))
        prev, last = x, broadcast(x, 7)
    write(6, prev)
    write(6, last)

    for bit in (1, 2, 4):
        env = add(env, perm(env, [i ^ bit for i in range(8)]))
    old_dead = read(5)
    threshold = add(c(1100), band(sub(c(0), old_dead), c(801)))
    dead_mask = neg(sub(env, threshold))
    write(6, band(dead_mask, c(1)))
    mute = choose(dead_mask, c(MASK), sub(c(0), old_dead))
    write(6, add(read(5), band(dead_mask, c(64))))
    # Bit length, with zero and one both mapping to 1.
    sh = c(1)
    for n in (16, 8, 4, 2, 1):
        mask = neg(sub(c((1 << n)-1), env))
        sh = add(sh, band(mask, c(n)))
        if n != 1:
            env = choose(env, shift(env, -n), mask)
    write(6, sh)
    old = read(5)
    diff = sub(sh, old)
    sign = neg(diff)
    jump = neg(sub(c(5), sub(xor(diff, sign), sign)))
    jump = band(jump, xor(neg(old), c(MASK)))

    def pack(v, bits):
        lo = perm(v, [i*2 % 8 for i in range(8)])
        hi = perm(v, [(i*2+1) % 8 for i in range(8)])
        return xor(band(lo, c((1 << bits)-1)), shift(hi, bits))

    for j in range(8):
        x = read(3)
        if j == 0:
            x = choose(x, broadcast(x, 3), band(jump, c([MASK]*3+[0]*5)))
        x = choose(x, c(-32768), mute)
        write(7, pack(x, 16))
        byte = band(shift(add(x, c(128)), -8), c(255))
        write(4, pack(pack(byte, 8), 16))
    return ops


def allocate(cache=False):
    ops = graph()
    uses = Counter(i for s in ops for i in s.inputs)
    regs = {}
    control = None
    literals = {}
    for s in ops:
        src = tuple(regs[i] for i in s.inputs)
        if s.op == "write":
            yield Step("vand", src*2, (8,))
            yield Step("write", (8,), (), s.value)
        else:
            free = [r for r in range(12) if r != 8 and r not in regs.values()]
            if not free:
                raise ValueError(f"register pressure at {s}")
            dst = free[0]
            if cache:
                # Reserve idle constant registers until pressure requires reuse.
                hit = [r for r in free if s.op == "literal" and literals.get(r) == s.value]
                vacant = [r for r in free if r not in literals]
                dst = (hit or vacant or free)[0]
                literals.pop(dst, None)
                if s.op == "literal":
                    literals[dst] = s.value
            regs[s.outputs[0]] = dst
            if s.op == "permute":
                cfg = lower(list(s.value))[0]
                yield Step("literal", (), (8,), (cfg & MASK, cfg >> 32) + (0,)*6)
                yield Step("permute", src+(8,), (dst,))
            else:
                if s.op == "vshift" and control != s.value:
                    control = s.value
                    yield Step("vmovi", (), (), control)
                yield Step(s.op, src, (dst,), s.value)
        for i in s.inputs:
            uses[i] -= 1
            if not uses[i]:
                del regs[i]
    if regs:
        raise ValueError(regs)


def schedule(cache=False):
    # Keep a selector in vi8 across consecutive permutations. Stores also
    # use vi8, so invalidate the cached value on every register write.
    known = {}
    for step in allocate(cache):
        if step.op == "literal" and known.get(step.outputs[0]) == step.value:
            continue
        for reg in step.outputs:
            known.pop(reg, None)
        if step.op == "literal":
            known[step.outputs[0]] = step.value
        yield step


def packet(s, stride=32):
    if s.op in ("read", "literal"):
        base = 1 if s.op == "literal" else s.value
        reg = s.outputs[0]
        if stride % 32 or not -32768 <= stride < 32768:
            raise ValueError("invalid vector stride")
        word = (0xc7404000 | ((reg & 3) << 15) | ((reg >> 2) << 19)
                | (base << 3) | ((stride & 32) << 13))
        ext = 0x3800 | ((stride >> 6) & 1023)
        return (struct.pack(">IH", word, ext),
                f"LS0.vlddw{{8dw}} (r{base})+#0x{stride & MASK:X},vi{reg}[0]")
    if s.op == "write":
        base = s.value
        width = {2: 8, 4: 2, 6: 8, 7: 4}[base]
        word = {2: 0xc7a91200, 4: 0xc7ab2000, 8: 0xc7ad4000}[width] | (base << 3)
        return (struct.pack(">IH", word, 0x3800),
                f"LS0.vstdw{{{width}dw}} vi8[0],(r{base})+#0x{4*width:X}")
    return encoded(s)


def assemble(cache=False):
    seq = list(schedule(cache))
    pool = {}
    offsets = [pool.setdefault(s.value, 32*len(pool)) for s in seq if s.op == "literal"]
    strides = iter(b-a for a, b in zip(offsets, offsets[1:]+[0]))
    packets = [packet(s, next(strides)) if s.op == "literal" else packet(s) for s in seq]
    table = b"".join(struct.pack("<8I", *row) for row in pool)
    return packets + [(bytes.fromhex("3c1f"), "SQ.ret")], table


def instructions(data, table, cache=False):
    """Decode packet operands into a small host interpreter table."""
    packets, expected = assemble(cache)
    if data != b"".join(raw for raw, _ in packets) or table != expected:
        raise ValueError("unexpected postprocessing image")
    offsets = [0]*8
    pos = 0
    control = None
    while pos < len(data)-2:
        size = 4 if data[pos:pos+2] == b"\xbf\xf4" else 6
        raw = data[pos:pos+size]
        pos += size
        word = int.from_bytes(raw[:4], "big")
        if raw[0] == 0xc7:
            base = (word >> 3) & 7
            index = offsets[base]
            if base in (0, 1, 3, 5):
                reg = ((word >> 15) & 3) | ((word >> 17) & 12)
                imm = ((int.from_bytes(raw[4:], "big") & 1023) << 6) | ((word >> 13) & 32)
                stride = (imm ^ 32768)-32768
                if base == 1 and not 0 <= index <= len(table)-32:
                    raise ValueError("literal outside table")
                yield "read", reg, base, index
            else:
                stride = ((word >> 13) & 48) | ((word >> 6) & 8)
                if stride != {2: 32, 4: 8, 6: 32, 7: 16}[base]:
                    raise ValueError("incorrect store increment")
                yield "write", 8, base, index
            offsets[base] += stride
            if offsets[3] > offsets[2]:
                raise ValueError("scratch read before write")
        else:
            s = decode(raw, control)
            if encoded(s)[0] != raw:
                raise ValueError("packet round trip")
            if s.op == "vmovi":
                control = s.value
                continue
            yield s.op, s.outputs[0], s.inputs[0], s.value if s.op == "vshift" else s.inputs[1]
    if offsets != [512, 0, 256, 256, 64, 160, 160, 128]:
        raise ValueError(offsets)


def host_header(data, table, cache=False):
    template = Path(__file__).with_suffix(".c.in").read_text()
    rows = ",\n".join(f"    {{XC_{op}, {d}, {a}, {b}}}" for op, d, a, b in instructions(data, table, cache))
    pool = ",\n".join("    {" + ", ".join(f"0x{x:08x}U" for x in row) + "}"
                       for row in struct.iter_unpack("<8I", table))
    return template.replace("@OPS@", rows).replace("@POOL@", pool)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--verify", type=Path)
    args = parser.parse_args()
    packets, table = assemble()
    if args.verify:
        verify(args.verify.resolve(strict=True), packets)
    data = b"".join(raw for raw, _ in packets)
    host = host_header(data, table)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "post.packets").write_bytes(data)
    (args.directory / "post.le32").write_bytes(table)
    (args.directory / "xc_post_replay.h").write_text(host)
    print(f"{len(packets)} packets, {len(data)} code bytes, {len(table)} table bytes")
