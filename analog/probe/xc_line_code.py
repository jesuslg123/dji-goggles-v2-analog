# SPDX-License-Identifier: GPL-2.0-only
"""Write XC4500 routines as operations on named values, for xc_line_draw.py.

A routine is a list of blocks, and a block may be a hardware loop. Registers and
issue order come from xc_native_short.schedule(). It uses only instruction forms,
and distances between them, that already gave right results on the goggles with
the FM kernel. Several loops in one routine have not run there.
"""
from dataclasses import dataclass, field, replace
import struct

import xc_native_dual as dual
from xc_native_dual import GATHER, HEADER, RET, between, fill, kind
from xc_native_reorder import lay, settle
from xc_native_short import Block, Item, check, distance, schedule
import xc_native_short as short
from xc_packets import NOP


def same(v):
    return (v & 0xffffffff,)*16


def halfwords(v):
    return same((v & 0xffff)*0x10001)


def lanes(test):
    """Mask row: all ones in the words where test(unit, word) holds."""
    return tuple(0xffffffff if test(u, k) else 0 for u in (0, 1) for k in range(8))


def eights(test):
    """The same for eight packed halfwords."""
    return tuple(sum(0xffff << 16*b for b in (0, 1) if k < 4 and test(u, 2*k + b)) for u in (0, 1) for k in range(8))


def selector(units):
    """Permute rows for both units. Each is 16 halfword numbers."""
    out = ()
    for halves in units:
        if len(halves) != 16 or any(not 0 <= h < 16 for h in halves):
            raise ValueError(f"halfword outside the row: {halves}")
        word = sum(h << 4*k for k, h in enumerate(halves))
        out += (word & 0xffffffff, word >> 32) + (0,)*6
    return out


def apart(a, b):
    """Packets from a to b where two blocks meet: never less than on silicon."""
    need = between(a, b)
    for use, shared in (("read", a.node.writes & b.node.reads), ("reuse", a.node.reads & b.node.writes),
                        ("rewrite", a.node.writes & b.node.writes)):
        for reg in shared:
            key = ("read", reg == "vi8" and kind(b.node) == "permute") if use == "read" else use
            need = max(need, distance(key, kind(a.node), kind(b.node)))
    if None not in (a.base, b.base) and 1 not in (a.base, b.base) and (a.write or b.write) and any(
            s < f and t < e for s, e in dual.touches(a) for t, f in dual.touches(b)):
        need = max(need, 2 if a.write and not b.write else 1)
    return need


@dataclass(frozen=True)
class Ready:
    value: int


class Code(Block):
    # One buffer for all, and offsets count from its start. r1 only reads constants.
    space = {b: "table" if b == 1 else "buffer" for b in range(8)}

    def emit(self, kind, op, args, **more):
        item = Item(kind, op, list(args), [self.value()], **more)
        self.items.append(item)
        return item.out[0]

    def add(self, a, b): return self.emit("alu", "vadd32", (a, b))
    def sub(self, a, b): return self.emit("alu", "vsub32", (a, b))
    def add16(self, a, b): return self.emit("alu", "vadd16", (a, b))
    def band(self, a, b): return self.emit("logic", "vand", (a, b))
    def xor(self, a, b): return self.emit("logic", "vxor", (a, b))
    def shift(self, a, n): return self.emit("shift", "vshift", (a,), control=n)
    def half16(self, a): return self.emit("shift", "vshiftw", (a,), control=-1)
    def choose(self, a, b, mask): return self.xor(a, self.band(self.xor(a, b), mask))
    def load(self, base, at): return self.emit("load", "load", (), base=base, offset=at)

    def perm(self, a, halves, other=None):
        """Permute halfwords. other: different ones for unit 1."""
        return self.emit("permute", "permute", (a,), selector=selector((halves, other or halves)))

    def store(self, base, at, x, width):
        # Stores read vi8. A permute cannot write there: it needs its selector in it.
        if any(x in i.out and i.kind == "permute" for i in self.items):
            x = self.band(x, x)
        self.items.append(Item("store", "store", [x], [], None, None, base, at, width, True))

    def store_row(self, base, at, x):
        """A whole row. A store cannot move its pointer by 64, so a load that does nothing helps."""
        self.store(base, at, x, 32)
        self.load(base, at + 32)

    def param(self, base, at):
        """A parameter for mul(). The copy keeps the gather from following a load into its own
        register at once, which never ran on the goggles."""
        x = self.load(base, at)
        return self.band(x, x)

    def ready(self, x):
        """An operand of mul(). Worth keeping when several products need it."""
        return Ready(self.emit("permute", "gather", (x,)))

    def factor(self, base, at):
        """A parameter for mul() that is in memory as halfwords."""
        return Ready(self.load(base, at))

    def eight(self, row, first, other=None):
        """Eight halfwords of a row, packed as mul() takes them."""
        a, b = ([f + k for k in range(8)] + [0]*8 for f in (first, first if other is None else other))
        return self.perm(row, a, b)

    def mul(self, a, b):
        a, b = ((x if isinstance(x, Ready) else self.ready(x)).value for x in (a, b))
        return self.emit("vmpy", "vmpy", (a, b))

    def mulr(self, a, b):
        """Q15 product, rounded."""
        return self.shift(self.add(self.mul(a, b), same(16384)), -15)

    def floor(self, x):
        """max(x, 0)"""
        return self.sub(x, self.band(x, self.shift(x, -31)))

    def ceiling(self, x, most):
        """min(x, most)"""
        room = self.sub(same(most), x)
        return self.add(x, self.band(room, self.shift(room, -31)))

    def sat16(self, x):
        """Both limits at once: ~x is what x is on the other side of zero."""
        sign = self.shift(x, -31)
        return self.xor(self.ceiling(self.xor(x, sign), 32767), sign)

    def sample(self, row, first, other=None):
        """Eight halfwords of a row as signed words."""
        a, b = ([h for k in range(8) for h in (f+k, f+k)] for f in (first, first if other is None else other))
        return self.shift(self.perm(row, a, b), -16)

    def put_half_rows(self, base, at, x):
        """Eight halfwords: second half of the row before, first half of this one."""
        self.store(base, at - 48, x, 16)
        self.store(base, at, x, 16)

    def pack(self, x):
        """Low halfword of each word, packed."""
        return self.perm(x, [2*k for k in range(8)] + [0]*8)


def finish(code):
    short.finish(code)
    # The gather in front of a multiply never ran on vi8, the register of the other selectors.
    for item in code.items:
        if item.op in ("gather", "vmpy"):
            for a in item.args:
                if isinstance(a, int):
                    code.where[a] = code.where.get(a) or set(range(12)) - {8}


@dataclass
class Part:
    """A block, or a loop: passes, and how far each pointer moves in a pass. With `varies`, a
    constant holds one row after another, one per pass, and r1 moves too."""
    name: str
    code: Code
    seed: int = None
    passes: int = 1
    step: dict = field(default_factory=dict)
    varies: bool = False

    def __post_init__(self):
        if self.varies:
            wide = lambda x: x*self.passes if isinstance(x, tuple) and len(x) == 16 else x
            for item in self.code.items:
                item.args = [wide(a) for a in item.args]
                item.selector = wide(item.selector)


class Table:
    def __init__(self):
        self.data = []

    def place(self, row):
        """Number of a row, added if it is new."""
        if row not in self.data:
            self.data.append(row)
        return self.data.index(row)

    def bytes(self):
        return b"".join(struct.pack("<16I", *row) for row in self.data)


def plan(part):
    out = schedule(part.code, part.seed)
    if out is None:
        raise ValueError(f"{part.name}: the seed does not give a schedule")
    return out


def aligned(op):
    """Where a pointer can rest after its last use: on a row, by a stride that a store has."""
    if not op.write:
        return op.offset
    at = (op.offset + op.width + 31) & ~31
    return at if (at - op.offset) % 256 < 64 else op.offset + op.width


def reaches(op, at):
    return not op.write or (at - op.offset) % 256 < 64


def wait(head, tail, extra=0):
    """NOPs between two plans, each a list of (time, op)."""
    end = head[-1][0]
    return max([0] + [need - (end - t + 1 + u) for t, a in head for u, b in tail
                      if (need := apart(a, b))])


def build(parts, rows):
    """Return (code, first offset of r0 to r7). rows: the constant Table, which routines can
    share."""
    todo = []
    for part in parts:
        steps = plan(part)
        if part.varies:
            wide = list(dict.fromkeys(row for _, _, row in steps if row is not None))
            start = len(rows.data)
            for p in range(part.passes):
                rows.data += [row[16*p:16*p+16] for row in wide]
            part.step = {**part.step, 1: 64*len(wide)}
            place = lambda row: start + wide.index(row)
        else:
            place = rows.place
        for _, op, row in steps:
            if row is not None:
                op.offset = 64*place(row)
        todo.append((part, [(t, op) for t, op, _ in steps]))
    start = [(0, dual.load(12, 1, 64*rows.place(GATHER*2)))]
    todo.insert(0, (Part("start", None), start))
    # Backwards: each block leaves the pointers where the next one takes them.
    ahead, done = {}, []
    for part, ops in reversed(todo):
        check(ops)
        first = {op.base: op.offset for _, op in reversed(ops) if op.base is not None}
        last = {op.base: op for _, op in ops if op.base is not None}
        if part.passes > 1:
            leave = {b: first[b] + part.step.get(b, 0) for b in first}
            rest = {b: first[b] + part.passes*part.step.get(b, 0) for b in first}
        else:
            leave = rest = {b: ahead[b] if b in ahead and reaches(last[b], ahead[b]) else aligned(last[b])
                            for b in first}
        # A load that does nothing moves a pointer to where it is needed next.
        fix = [(b, at) for b, at in rest.items() if b in ahead and ahead[b] != at]
        if any(at % 32 for _, at in fix):
            raise ValueError(f"{part.name}: a pointer rests between rows: {fix}")
        move = [(3*k, dual.load(5, b, at)) for k, (b, at) in enumerate(fix)]
        done.append((part, ops, fill([op for _, op in ops], leave), move,
                     fill([op for _, op in move], ahead)))
        ahead = {**ahead, **first}
    code, before = b"", None
    for part, ops, cells, move, move_cells in reversed(done):
        text = lay([t for t, _ in ops], cells)
        gap = wait(before, ops) if before else 0
        if part.passes > 1:
            again = [(t, op if op.base is None else replace(op, offset=op.offset + part.step.get(op.base, 0)))
                     for t, op in ops]
            close = max(1, wait(ops, again) - 1)
            end = 6 + len(text) + close*len(NOP)
            if end >= 0x4000 or not 1 < part.passes <= 128:
                raise ValueError(f"{part.name}: loop too long")
            word = (int.from_bytes(HEADER[:4], "big") & ~0xfffff) | (end >> 1) << 7 | (part.passes - 1)
            # The two packets after the endpoint also run on every pass.
            code += NOP*max(0, gap - 1) + struct.pack(">I", word) + HEADER[4:6] + text + NOP*(close + 3)
        else:
            code += NOP*gap + text
        before = ops
        if move:
            gap = wait(ops, move)
            code += NOP*gap + lay([t for t, _ in move], move_cells)
            late = ops[-1][0] + 1 + gap
            before = ops + [(t + late, op) for t, op in move]
    code += NOP*max(settle(op.node) - (before[-1][0] - t + 1) for t, op in before) + RET
    return code, tuple(ahead.get(b, 0) for b in range(8))


__all__ = ["Code", "Part", "Ready", "Table", "build", "eights", "finish", "halfwords", "lanes", "same", "schedule", "selector"]
