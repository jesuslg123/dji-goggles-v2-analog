# SPDX-License-Identifier: GPL-2.0-only
"""Offline XC4500 Watch /4 kernel that uses both vector units.

Unit 0 demodulates the first 128 IQ samples of a chunk and unit 1 the last 128,
so the loop needs four passes instead of eight. Postprocessing also runs in two
halves. Only instructions that already ran on the goggles are used, with new
registers, selectors and post-increments. See docs/xc4500-hook-surface.md.

Unit 1 always loads and stores 32 bytes after unit 0. Values cross between the
units through memory: two 64-byte stores 32 bytes apart, then one load.
"""
import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
import struct

from xc_native_group import group
from xc_native_image import hw_image
from xc_native_reorder import assemble, lay, order, settle
from xc_native_schedule import Node, describe, required
from xc_packets import NOP, load_raw, packets
from xc_pipeline import Step, constant, encoded
from xc_route import lower

ONES = 0xffffffff
PASSES = 4
HEADER = bytes.fromhex("d80000033800")
RET = bytes.fromhex("3c1f")
GATHER = (0xeca86420, 0, 0, 0, 0, 0, 0, 0)      # vo0: low halfword of each word

# Pointers: IQ, table, scratch writes, scratch reads, packed video, state in,
# state out, q14. State in and out may be the same buffer.
SPACE = {0: "iq", 1: "table", 2: "work", 3: "work", 4: "packed",
         5: "state", 6: "state", 7: "q14"}
# Rows are 64 bytes. A store can only advance by 0 or 32 bytes modulo 256: the
# other increments share bits with the source register.
STATE = dict(iq=0, pair=288, dead=64, silent=352, level=128, angles=416, last=192)
STATE_SIZE = 512
ROWS = 0            # IQ rows, unit 1's half interleaved with unit 0's
ANGLE = 1024        # per pass, +64
MAGNITUDE = ANGLE + 288
FILLED = ANGLE + 256
MISSING = FILLED + 288
LAST = 2016
ENERGY = 2272
PREVIOUS = 2528
WORK_SIZE = 2624
# q14 order, in vectors of eight samples: 0 1 4 5 2 3 6 7, because unit 1
# always writes 32 bytes after unit 0. See q14_order().
Q14 = (0, 16, 64, 80)


@dataclass(eq=False)
class Op:
    """One instruction. Memory operations get their encoding once ordered."""
    node: Node
    base: int = None
    offset: int = 0
    width: int = 32
    write: bool = False


def pair(value):
    """Table row for both units. A row of 16 words differs per unit."""
    value = tuple(v & ONES for v in value)
    return value*2 if len(value) == 8 else value


class Table:
    def __init__(self):
        self.rows = {}

    def load(self, reg, value):
        offset = 64*self.rows.setdefault(pair(value), len(self.rows))
        return load(reg, 1, offset)

    def data(self):
        return b"".join(struct.pack("<16I", *row) for row in self.rows)


def kind(node):
    return "logic" if node.op in ("vand", "vxor") else node.kind


def name(reg):
    return f"vi{reg}" if reg < 12 else f"vo{reg-12}"


def load(reg, base, offset):
    return Op(Node(b"", "load", "load", frozenset(), frozenset((name(reg),))), base, offset)


def store(reg, base, offset, width=32):
    if reg != 8 and (reg, width) != (4, 32):
        raise ValueError("stores read vi8, or vi4 for whole rows")
    return Op(Node(b"", "store", "store", frozenset((name(reg),)), frozenset()),
              base, offset, width, True)


def compute(step):
    out = []
    for raw in _instructions(encoded(step)[0]):
        node = describe(raw)
        if node.kind == "permute" and raw[2] & 2:
            # cfgo0 form: the selector is in vo0, not in vi8.
            source = (int.from_bytes(raw[2:4], "big") >> 11) & 15
            node = Node(raw, node.kind, node.op, frozenset((name(source), "vo0")), node.writes)
        out.append(Op(node))
    return out


def _instructions(data):
    return [raw for _, raw in packets(data) if raw != NOP]


def logic(op, a, b, d):
    return compute(Step(op, (a, b), (d,)))


def encode(op, stride):
    if op.base is None:
        return op.node.raw
    if stride % 8 or not -32768 <= stride < 32768:
        raise ValueError(f"stride {stride} cannot be encoded")
    low = ((stride >> 5) & 1) << 18
    if not op.write:
        if stride % 32:
            raise ValueError(f"load stride {stride} cannot be encoded")
        reg = int(next(iter(op.node.writes))[2:]) + 12*("vo0" in op.node.writes)
        return load_raw(op.base, reg, stride)
    if (stride >> 6) & 3:
        raise ValueError(f"store stride {stride} would change the source register")
    size = {8: 0x1000, 16: 0x2000, 32: 0x4000}[op.width]
    if op.width == 32 and stride % 32:
        raise ValueError(f"row store stride {stride} is untested")
    source = 0x10000 if "vi8" in op.node.reads else 0x8000
    word = (0xc7a80000 | low | ((stride >> 4) & 1) << 17 | source | size
            | ((stride >> 3) & 1) << 9 | op.base << 3)
    return struct.pack(">IH", word, 0x3800 | ((stride >> 6) & 1023))


def touches(op):
    """Byte ranges of both units."""
    return ((op.offset, op.offset + op.width), (op.offset + 32, op.offset + 32 + op.width))


# The latency table allows less, but no image that ran on the goggles did.
SHORTEST = {("read", "load", "store"): 2, ("reuse", "store", "logic"): 2,
            ("rewrite", "load", "load"): 3, ("rewrite", "load", "logic"): 6,
            ("rewrite", "shift", "load"): 5}


def between(a, b):
    """Minimum packet distance from a to a later b, or 0 if independent."""
    x, y = a.node, b.node
    need = required(x, y)
    if "vo0" in x.writes & y.reads:
        need = 7
    if x.reads & y.writes:
        need = max(need, 1)
    if x.writes & y.writes:
        need = max(need, settle(x))
    for use, shared in (("read", x.writes & y.reads), ("reuse", x.reads & y.writes),
                        ("rewrite", x.writes & y.writes)):
        if shared:
            need = max(need, SHORTEST.get((use, kind(x), kind(y)), 0))
    if a.base is not None and b.base is not None:
        if a.base == b.base and (a.write or b.write):
            need = max(need, 1)     # store strides are limited, keep the order
        if SPACE[a.base] == SPACE[b.base] and (a.write or b.write) and any(
                s < f and t < e for s, e in touches(a) for t, f in touches(b)):
            need = max(need, 2 if a.write and not b.write else 1)
    return need


def front(table):
    """Everything before the loop: IQ rows, filter history, constants."""
    ops = []
    # Interleave the halves with overlapping stores: each store's second row
    # is overwritten by the next one.
    for k in range(32):
        reg = 8 if k & 1 else 4
        ops += [load(reg, 0, 32*(k//2 + 16*(k & 1))), store(reg, 2, ROWS + 32*k)]
    # Unit 1 has no history yet. Filter the 16 samples before its half.
    ops += [load(1, 0, 32*13), load(2, 0, 32*14), load(6, 5, STATE["iq"] + 32)]
    steps = list(group(plain=True))
    first = next(k for k, s in enumerate(steps) if s.op == "vand" and s.outputs == (7,))
    needed, keep = {6, 7}, []
    for step in reversed(steps[1:first+1]):
        if step.op == "vmovi":
            keep.append(step)
        elif set(step.outputs) & needed:
            needed = needed - set(step.outputs) | set(step.inputs)
            keep.append(step)
    if needed != {1, 2, 6}:
        raise ValueError(f"unexpected warm-up inputs {needed}")
    for step in reversed(keep):
        ops += translate(step, table)
    # Unit 0 continues from the previous chunk.
    ops.append(table.load(3, (0,)*8 + (ONES,)*8))
    for reg, row in ((6, "iq"), (7, "pair")):
        ops.append(load(1, 5, STATE[row] + 32))
        ops += logic("vxor", 1, reg, 4) + logic("vand", 4, 3, 5) + logic("vxor", 1, 5, reg)
    return ops + [table.load(0, (1,)*8), table.load(12, GATHER)]


def translate(step, table):
    if step.op in ("config", "mask"):
        return [table.load(step.outputs[0], constant(step))]
    return compute(step)


def body(table):
    """One 32-sample group per unit. Offsets are those of the first pass."""
    ops = []
    rows = 0
    for step in group(plain=True):
        if step.op == "phase_setup":
            continue        # vo0 is loaded once, before the loop
        if step.op == "input":
            for reg in step.outputs:
                ops.append(load(reg, 3, ROWS + 64*rows))
                rows += 1
        elif step.op == "magnitude":
            ops += logic("vand", 1, 1, 4) + [store(4, 2, ANGLE)]
            ops += logic("vand", 5, 5, 8) + [store(8, 2, MAGNITUDE)]
        else:
            ops += translate(step, table)
    return ops


def tail_graph(q14):
    """Virtual-register program after the loop. Same arithmetic as
    xc_native_post.graph(), with unit 0 on vectors 0-3 and unit 1 on 4-7."""
    ops = []

    def op(kind, *args, value=None):
        ops.append(Step(kind, args, (len(ops),), value))
        return len(ops) - 1

    def c(v): return op("literal", value=pair((v,)*8 if isinstance(v, int) else v))
    def read(base, offset): return op("read", value=(base, offset))
    def write(base, offset, x, width=32): op("write", x, value=(base, offset, width))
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
        joined = choose(x, prev, c([0]*(8-n) + [ONES]*n))
        return perm(joined, [(i-n) % 8 for i in range(8)])

    # The loop's filter history, for the next chunk.
    op("keep", value=(6, STATE["iq"]))
    op("keep", value=(7, STATE["pair"]))

    # A missing lane takes the closest earlier valid one. Unit 1 marks the
    # lanes that still wait for the last value of unit 0.
    last = read(5, STATE["last"] + 32)
    waiting = c([0]*8 + [ONES]*8)
    env = c(0)
    for k in range(PASSES):
        x, m = read(3, ANGLE + 64*k), read(3, MAGNITUDE + 64*k)
        cap = c(1 << 24)
        env = add(env, choose(m, cap, neg(sub(cap, m))))
        missing = neg(sub(m, c(8)))
        for n in (1, 2, 4):
            indices = [max(i-n, 0) for i in range(8)]
            x = choose(x, perm(x, indices), missing)
            missing = band(missing, perm(missing, indices))
        x = choose(x, last, missing)
        missing = band(missing, waiting)
        write(2, FILLED + 64*k, x)
        write(2, MISSING + 64*k, missing)
        last = broadcast(x, 7)
        if k < PASSES - 1:
            waiting = broadcast(missing, 7)
    write(2, LAST + 32, last)
    for bit in (1, 2, 4):
        env = add(env, perm(env, [i ^ bit for i in range(8)]))
    write(2, ENERGY + 32, env)
    last = read(3, LAST)            # unit 1: last value of unit 0
    op("move", value=(2, FILLED))   # no store can step back 64 bytes
    write(2, ENERGY - 32, env)
    env = add(env, read(3, ENERGY))     # the other unit's sum
    write(2, PREVIOUS, read(5, STATE["angles"] + 32))
    write(2, PREVIOUS + 32, x)      # unit 0 has no waiting lanes

    old_dead = read(5, STATE["dead"])
    threshold = add(c(1100), band(sub(c(0), old_dead), c(801)))
    dead_mask = neg(sub(env, threshold))
    write(6, STATE["dead"], band(dead_mask, c(1)))
    mute = choose(dead_mask, c(ONES), sub(c(0), old_dead))
    write(6, STATE["silent"], add(read(5, STATE["silent"]), band(dead_mask, c(64))))
    level = c(1)
    for n in (16, 8, 4, 2, 1):
        mask = neg(sub(c((1 << n)-1), env))
        level = add(level, band(mask, c(n)))
        if n != 1:
            env = choose(env, shift(env, -n), mask)
    old = read(5, STATE["level"])   # before the write: state is updated in place
    write(6, STATE["level"], level)
    diff = sub(level, old)
    sign = neg(diff)
    jump = neg(sub(c(5), sub(xor(diff, sign), sign)))
    jump = band(jump, xor(neg(old), c(ONES)))

    def pack(v, bits):
        lo = perm(v, [i*2 % 8 for i in range(8)])
        hi = perm(v, [(i*2+1) % 8 for i in range(8)])
        return xor(band(lo, c((1 << bits)-1)), shift(hi, bits))

    prev = read(3, PREVIOUS)        # unit 1: final vector of unit 0
    for k in range(PASSES):
        x = read(3, FILLED + 64*k)
        x = choose(x, last, read(3, MISSING + 64*k))
        left, center = lag(x, prev, 2), lag(x, prev, 1)
        low = choose(left, x, neg(sub(x, left)))
        high = xor(xor(left, x), low)
        limit = c(6500)
        above = neg(sub(limit, sub(center, high)))
        below = neg(sub(limit, sub(low, center)))
        y = choose(choose(center, high, above), low, below)
        if k == 0:
            y = choose(y, broadcast(y, 3), band(jump, c([ONES]*3 + [0]*13)))
        y = choose(y, c(-32768), mute)
        if q14:
            write(7, Q14[k], pack(y, 16), 16)
        byte = band(shift(add(y, c(128)), -8), c(255))
        write(4, 8*k, pack(pack(byte, 8), 16), 8)
        prev = x
    write(6, STATE["angles"], prev)
    write(6, STATE["last"], broadcast(prev, 7))
    return ops


def allocate(ops, table):
    """Physical registers by last use. Idle constants stay until needed."""
    uses = Counter(i for s in ops for i in s.inputs)
    regs, cached = {}, {}
    held = {6, 7}           # loop history until it is stored
    control = selector = None
    for s in ops:
        src = tuple(regs[i] for i in s.inputs)
        if s.op == "keep":
            reg, offset = s.value
            yield from logic("vand", reg, reg, 8)
            yield store(8, 6, offset)
            held.discard(reg)
            selector = None
        elif s.op == "move":
            yield load(8, *s.value)
            selector = None
        elif s.op == "write":
            yield from logic("vand", src[0], src[0], 8)
            yield store(8, *s.value)
            selector = None
        else:
            taken = held | set(regs.values())
            free = [r for r in range(12) if r != 8 and r not in taken]
            if not free:
                raise ValueError(f"register pressure at {s}")
            hit = [r for r in free if s.op == "literal" and cached.get(r) == s.value]
            dst = (hit or [r for r in free if r not in cached] or free)[0]
            cached.pop(dst, None)
            regs[s.outputs[0]] = dst
            if s.op == "literal":
                if not hit:
                    yield table.load(dst, s.value)
                cached[dst] = s.value
            elif s.op == "read":
                yield load(dst, *s.value)
            elif s.op == "permute":
                cfg = lower(list(s.value))[0]
                cfg = (cfg & ONES, cfg >> 32) + (0,)*6
                if selector != cfg:
                    yield table.load(8, cfg)
                    selector = cfg
                yield from compute(Step("permute", src + (8,), (dst,)))
            else:
                if s.op == "vshift" and control != s.value:
                    control = s.value
                    yield from compute(Step("vmovi", (), (), control))
                yield from compute(Step(s.op, src, (dst,), s.value))
        for i in s.inputs:
            uses[i] -= 1
            if not uses[i]:
                del regs[i]
        for i in s.outputs:
            if s.op not in ("write", "keep", "move") and not uses[i]:
                raise ValueError(f"unused result {s}")
    if regs:
        raise ValueError(f"registers never freed: {regs}")


def place(block, enter, leave):
    """Schedule one block and give every pointer its post-increments.

    enter: offset each pointer already has, or missing if the caller sets it.
    leave: offset each pointer must have afterwards.
    Returns ([(time, op)], cells, first offsets).
    """
    first = {}
    edges = []
    for k, op in enumerate(block):
        if op.base in first:
            edges.append((first[op.base], k))
        elif op.base is not None:
            first[op.base] = k
            if enter.get(op.base, op.offset) != op.offset:
                raise ValueError(f"r{op.base} enters at {enter[op.base]}, not {op.offset}")
    plan = [(t, block[k]) for t, k in order(block, between, edges)]
    return plan, fill([op for _, op in plan], leave), {
        b: block[k].offset for b, k in first.items()}


def fill(ops, leave):
    """Encode ops in issue order, with the post-increments that order needs."""
    after = dict(leave)
    cells = []
    for op in reversed(ops):
        if op.base is None:
            cells.append(op.node.raw)
            continue
        target = after.get(op.base)
        if target is None:      # last use: any proven increment will do
            target = op.offset + op.width
        cells.append(encode(op, target - op.offset))
        after[op.base] = op.offset
    return cells[::-1]


def build(q14=False):
    """Return (code, table, first offset of r0 to r7)."""
    table = Table()
    start, loop = front(table), body(table)
    # The loop must enter r1 on its own first row, wherever that is.
    tail = list(allocate(tail_graph(q14), table))
    enter = {op.base: op.offset for op in reversed(loop) if op.base is not None}
    step = {1: 0, 2: 64, 3: 256}
    leave = {b: enter[b] + step[b] for b in enter}
    done = {b: enter[b] + PASSES*step[b] for b in enter}
    # A discarded load moves r1 and r2 from the loop to the tail's first rows.
    tail = [load(8, 1, done[1]), load(8, 2, done[2])] + tail
    # Pointers the loop does not use must already fit the tail.
    ahead = {op.base: op.offset for op in reversed(tail) if op.base is not None}
    ahead = {b: offset for b, offset in ahead.items() if b not in enter}
    pre, pre_cells, first = place(start, {}, {**ahead, **enter})
    mid, mid_cells, _ = place(loop, enter, leave)
    post, post_cells, _ = place(tail, {**ahead, **done}, {})
    first = {**ahead, **enter, **first}
    blocks = [[(t, op) for t, op in part] for part in (pre, mid, post)]
    text = [lay([t for t, _ in part], cells)
            for part, cells in zip(blocks, (pre_cells, mid_cells, post_cells))]
    code = assemble(blocks, text, HEADER, RET, between, PASSES)
    return code, table.data(), tuple(first.get(b, 0) for b in range(8))


def state_in(iq, pair_history, angles, last, dead=0, silent=0, level=-100):
    """State buffer for the next chunk. Vectors have eight words."""
    out = bytearray(STATE_SIZE)
    for key, value in dict(iq=iq, pair=pair_history, angles=angles, last=last,
                           dead=(dead,)*8, silent=(silent,)*8, level=(level,)*8).items():
        struct.pack_into("<16I", out, STATE[key], *pair(value))
    return bytes(out)


def q14_order(raw):
    """Put the 128-byte q14 output in time order."""
    v = [raw[16*k:16*k+16] for k in range(8)]
    return b"".join(v[k] for k in (0, 1, 4, 5, 2, 3, 6, 7))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--q14", action="store_true", help="also write 16-bit samples")
    args = parser.parse_args()
    code, table, first = build(args.q14)
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "dual_hw.bin").write_bytes(hw_image(code))
    (args.directory / "dual.le32").write_bytes(table)
    print(f"{len(code)} code bytes, {len(table)} table bytes, pointers {first}")
