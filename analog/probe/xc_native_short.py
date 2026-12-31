# SPDX-License-Identifier: GPL-2.0-only
"""Shorter two-unit XC4500 Watch /4 kernel.

Same arithmetic, buffers and instruction forms as xc_native_dual.py. That one
picks registers first and then schedules, so 1,100 of its packets are NOPs that
wait for a register. Here each block is rewritten with one name per result, and
one pass picks the issue order and the registers together. Constants are table
loads that can be dropped and loaded again.

No distance between two instructions is shorter than one that already gave
right results on the goggles: proven() measures them in those images.
"""
import argparse
from collections import Counter
from dataclasses import dataclass, field
from functools import lru_cache
from pathlib import Path
import random
import struct

import xc_native_dual as dual
from xc_budget import images
from xc_native_dual import (ANGLE, GATHER, HEADER, ONES, PASSES, RET, ROWS, Table, between,
                            compute, fill, kind, touches)
from xc_native_image import hw_image
from xc_native_reorder import _inputs, _outputs, assemble, lay
from xc_native_schedule import describe
from xc_packets import NOP, flow
from xc_pipeline import Step
from xc_simulate import both

VC0 = 12                # index of the shift control register
FAR = 7                 # spacing of the first, padded kernel: always enough
COMMUTE = ("vand", "vxor", "vadd32", "vadd16")
# Search results, one seed per block. --search looks for better ones.
SEEDS = {"front": 15001389, "loop": 13000462, "tail": 23000269, "tail_q14": 20000443}


def timeline(image):
    """(packet number, instruction) for a whole call."""
    for now, raw in enumerate(flow(image)):
        if raw != NOP and raw[0] != 0xd8 and describe(raw).kind != "ret":
            yield now, describe(raw)


def shortest(image):
    """Shortest distance per kind of dependency and instruction pair."""
    found, writer, readers = {}, {}, {}
    for now, node in timeline(image):
        reads = [] if node.kind == "load" else list(_inputs(node))
        if node.kind == "permute" and node.raw[2] & 2:
            reads[1] = "vo0"
        pairs = [(("read", reg == "vi8" and node.kind == "permute"), writer.get(reg))
                 for reg in reads]
        for reg in reads:
            readers.setdefault(reg, []).append((now, node))
        for reg in () if node.kind == "store" else _outputs(node):
            pairs += [("reuse", x) for x in readers.pop(reg, []) if x[1] is not node]
            pairs.append(("rewrite", writer.get(reg)))
            writer[reg] = now, node
        for use, item in pairs:
            if item:
                key = use, kind(item[1]), kind(node)
                found[key] = min(found.get(key, 99), now - item[0])
    return found


@lru_cache(None)
def proven():
    """Distances from the three images that were exact on the goggles."""
    ran = images()
    out = {}
    for image in (ran["scheduled"], ran["reordered"], dual.build(True)[0]):
        for key, value in shortest(image).items():
            out[key] = min(out.get(key, FAR), value)
    return out


def distance(use, a, b):
    if use == "reuse" and b not in ("load", "logic"):
        return 1        # a slow result lands packets after issue
    return proven().get((use, a, b), FAR)


@dataclass(eq=False)
class Item:
    """An instruction on named values. Operands are value numbers or constant
    rows (tuples of 16 words)."""
    kind: str
    op: str
    args: list
    out: list
    control: int = None         # shift amount
    selector: tuple = None      # permute configuration row, needed in vi8
    base: int = None
    offset: int = 0
    width: int = 32
    write: bool = False
    before: dict = field(default_factory=dict)      # memory order: item -> packets


class Block:
    space = dual.SPACE      # pointers with the same name may point to the same bytes

    def __init__(self):
        self.items = []
        self.where = {}         # value -> registers it may live in
        self.count = 0
        self.enter = {}         # register -> value on entry
        self.leave = {}         # register -> value on exit
        self.move = False       # start with a load into vi5 that only moves r1

    def value(self):
        self.count += 1
        return self.count - 1


def rename(ops, table, enter=(), leave=()):
    """Turn a list of dual.Op on registers into a Block."""
    rows = {64*k: row for row, k in table.rows.items()}
    block, regs, control = Block(), {}, None
    known = {}
    regs["vi0"] = (1,)*16
    for r in enter:
        block.enter[r] = regs[f"vi{r}"] = block.value()
        block.where[block.enter[r]] = {r}
    for op in ops:
        node = op.node
        if op.base == 1:
            regs[next(iter(node.writes))] = rows[op.offset]
        elif op.base is not None:
            item = Item(node.kind, node.kind, [], [], None, None,
                        op.base, op.offset, op.width, op.write)
            if op.write:
                item.args = [regs[next(iter(node.reads))]]
            else:
                item.out = [block.value()]
                regs[next(iter(node.writes))] = item.out[0]
            block.items.append(item)
        elif node.kind == "vmovi":
            control = ((node.raw[3] & 63) ^ 32) - 32
        else:
            gather = node.kind == "permute" and node.raw[2] & 2
            reads = _inputs(node)
            args = [regs[r] for r in reads if r not in ("vc0",)]
            selector = None
            if node.kind == "permute":
                selector = None if gather else regs["vi8"]
                args = args[:1]
            name = "gather" if gather else node.op
            amount = control if node.kind == "shift" else None
            if name == "vand" and args[0] == args[1]:
                regs[_outputs(node)[0]] = args[0]       # a copy
                continue
            if all(isinstance(a, tuple) for a in args) and not gather:
                feed = [list(a) for a in args]
                feed += [amount] if amount is not None else []
                feed += [list(selector)] if selector else []
                regs[_outputs(node)[0]] = tuple(both(node, feed)[0])
                continue
            key = name, tuple(args), amount, selector
            if key not in known:
                known[key] = [block.value() for _ in _outputs(node)]
                block.items.append(Item(kind(node), name, args, known[key], amount, selector))
            for reg, value in zip(_outputs(node), known[key]):
                regs[reg] = value
    for r in leave:
        block.leave[r] = regs[f"vi{r}"]
    finish(block)
    return block


def finish(block):
    """Drop unused work, then add copies where a register is prescribed."""
    needed = set(block.leave.values())
    kept = []
    for item in reversed(block.items):
        if item.base is not None or set(item.out) & needed:
            needed |= {a for a in item.args if isinstance(a, int)}
            kept.append(item)
    items = kept[::-1]
    uses = Counter(a for i in items for a in i.args if isinstance(a, int))
    uses.update(block.leave.values())
    block.items = []

    def copy(value, where):
        new = block.value()
        block.items.append(Item("logic", "vand", [value, value], [new]))
        block.where[new] = where
        return new

    for item in items:
        if item.write:
            where = {4, 8} if item.width == 32 else {8}
            value = item.args[0]
            old = block.where.get(value)
            if uses[value] == 1 and old is None:
                block.where[value] = where
            elif not (uses[value] == 1 and old <= where):
                item.args = [copy(value, where)]
        elif item.op == "gather" and (uses[item.args[0]] > 1 or isinstance(item.args[0], tuple)):
            # This form only ran with the same source and destination.
            item.args = [copy(item.args[0], None)]
        block.items.append(item)
    for r, value in block.leave.items():
        if uses[value] == 1 and value not in block.where:
            block.where[value] = {r}
        else:
            block.leave[r] = copy(value, {r})
    order_memory(block.items, block.space)


def order_memory(items, space=dual.SPACE):
    seen, first = [], {}
    for b in items:
        if b.base is None:
            continue
        if b.base == 3 and 3 in first:
            b.before[first[3]] = 1      # the loop and the tail enter at row 0
        first.setdefault(b.base, b)
        for a in seen:
            need = 0
            if a.base == b.base and (a.write or b.write):
                need = 1                # store strides are limited, keep the order
            if space[a.base] == space[b.base] and (a.write or b.write) and any(
                    s < f and t < e for s, e in touches(a) for t, f in touches(b)):
                need = 2 if a.write and not b.write else 1
            if need:
                b.before[a] = max(b.before.get(a, 0), need)
        seen.append(b)


def schedule(block, seed, limit=None):
    """List schedule with register allocation. Returns [(packet, op, row)] or
    None. row is the constant a table load needs. A seed may be a tuple: the
    numbers after the first each change some priorities a little."""
    seed, *changes = seed if isinstance(seed, tuple) else (seed,)
    rng = random.Random(seed)
    items = block.items
    limit = limit or 3*len(items)       # some seeds reload constants forever
    index = {item: k for k, item in enumerate(items)}
    maker = {v: i for i in items for v in i.out}
    after = {i: [] for i in items}
    for b in items:
        for a in {maker[v] for v in b.args if v in maker}:
            after[a].append((b, distance(("read", False), a.kind, b.kind)))
        for a, need in b.before.items():
            after[a].append((b, need))
    height = {}
    for item in reversed(items):
        height[item] = max((n + height[b] for b, n in after[item]), default=0)
    w_height, w_index = rng.uniform(0.2, 1.5), rng.uniform(0.0, 1.5)
    w_free, w_same = rng.uniform(0, 30), rng.uniform(0, 40)
    window, noise = rng.choice((10, 16, 25, 40, 60, 90, 140)), rng.uniform(0, 8)
    reserve, urgent = rng.randint(0, 5), rng.randint(1, 6)
    general = set(range(12)) - ({8} if rng.random() < 0.7 else set())
    # A value made for a store waits in vi4 or vi8, which others need too.
    stored = {i.args[0]: i for i in items if i.write}
    jitter = {i: rng.uniform(0, noise) for i in items}
    for change in changes:
        other = random.Random(change)
        for item in other.sample(items, min(len(items), other.choice((1, 2, 4, 8)))):
            jitter[item] += other.gauss(0, other.choice((3, 10, 30)))
    left = Counter(a for i in items for a in i.args if isinstance(a, int))
    wants = Counter(a for i in items for a in set(i.args) if isinstance(a, tuple))
    wants.update(i.selector for i in items if i.selector)
    pinned = set(block.leave.values())
    held = [None]*13                    # value, constant row or shift amount
    wrote = [(-99, "load")]*13
    readers = [[] for _ in range(13)]
    place = {}
    for r, v in block.enter.items():
        held[r], place[v] = v, r
    issued, todo, out = {}, list(items), []
    now = idle = 0
    if block.move:
        now, wrote[5] = 1, (0, "load")

    def writable(r, producer):
        t, k = wrote[r]
        if r == 8 and k == "load" and now < t + 5:
            return False        # a selector lands late, see settle()
        return (now >= t + distance("rewrite", k, producer)
                and all(now >= t + distance("reuse", k, producer) for t, k in readers[r]))

    def spare(r, keep):
        x = held[r]
        if x is None:
            return True
        if isinstance(x, tuple):
            return x not in keep
        return not left[x] and x not in pinned

    def choose(where, producer, keep, skip=()):
        best = None
        for r in where or general:
            if r in skip or not spare(r, keep) or not writable(r, producer):
                continue
            cost = (100*(isinstance(held[r], tuple) and wants[held[r]] > 0)
                    + (wants[held[r]] if isinstance(held[r], tuple) else 0)
                    + (0 if where else {8: 60, 4: 6, 6: 3, 7: 3}.get(r, 0)))
            if best is None or cost < best[0]:
                best = cost, r
        return None if best is None else best[1]

    def put(r, x, producer):
        held[r], wrote[r], readers[r] = x, (now, producer), []

    def ready(r, use, consumer):
        t, k = wrote[r]
        return now >= t + distance(use, k, consumer)

    def step(item, keep):
        """Issue item, or something it needs. None if nothing is possible yet."""
        need = {a for a in item.args if isinstance(a, tuple)}
        keep = keep | need | ({item.selector} if item.selector else set())
        if item.selector and held[8] != item.selector:
            if spare(8, keep - {held[8]} if held[8] not in keep else keep) and writable(8, "load"):
                put(8, item.selector, "load")
                return dual.load(8, 1, 0), item.selector
            return None
        if item.control is not None and held[VC0] != item.control:
            if ("vc0", held[VC0]) not in keep and writable(VC0, "vmovi"):
                put(VC0, item.control, "vmovi")
                return compute(Step("vmovi", (), (), item.control))[0], None
            return None
        for row in need:
            if row not in held[:12]:
                r = choose(None, "load", keep)
                if r is None:
                    return None
                put(r, row, "load")
                return dual.load(r, 1, 0), row
        regs = [held.index(a) if isinstance(a, tuple) else place[a] for a in item.args]
        plain = ("read", False)
        if any(not ready(r, plain, item.kind) for r in regs):
            return None
        if item.selector and not ready(8, ("read", True), "permute"):
            return None
        if item.control is not None and not ready(VC0, plain, "shift"):
            return None
        dst = []
        if item.op == "gather":
            if left[item.args[0]] != 1:
                return None
            dst = [regs[0]]
        else:
            for v in item.out:
                r = choose(block.where.get(v), item.kind, keep, set(dst) | set(regs))
                if r is None:
                    return None
                dst.append(r)
        return emit(item, regs, dst), None

    def emit(item, regs, dst):
        for r in set(regs):
            readers[r].append((now, item.kind))
        if item.selector:
            readers[8].append((now, "permute"))
        if item.control is not None:
            readers[VC0].append((now, "shift"))
        for a in item.args:
            if isinstance(a, int):
                left[a] -= 1
        for a in set(x for x in item.args if isinstance(x, tuple)):
            wants[a] -= 1
        if item.selector:
            wants[item.selector] -= 1
        for r, v in zip(dst, item.out):
            put(r, v, item.kind)
            place[v] = r
        issued[item] = now
        todo.remove(item)
        if item.base is not None:
            return (dual.store(regs[0], item.base, item.offset, item.width) if item.write
                    else dual.load(dst[0], item.base, item.offset))
        if item.op == "gather":
            return compute(Step("vmpy", (regs[0], (regs[0]+1) % 8), (11,)))[0]
        if item.op == "vmpy":
            return compute(Step("vmpy", tuple(regs), tuple(dst)))[-1]
        if item.kind == "permute":
            return compute(Step("permute", (regs[0], 8), tuple(dst)))[0]
        if item.op in COMMUTE and regs[1] > 7:
            regs = regs[::-1]           # a high second register needs a longer form
        return compute(Step(item.op, tuple(regs), tuple(dst), item.control))[0]

    while todo:
        if now >= limit or idle > 14:
            return None
        ranked = []
        head = index[todo[0]]
        room = sum(x is None or isinstance(x, tuple) or not left[x] and x not in pinned
                   for x in held[:12])
        for item in todo:
            if index[item] > head + window:
                break
            if any(a in maker and maker[a] not in issued for a in item.args):
                continue
            if any(a not in issued or issued[a] + n > now for a, n in item.before.items()):
                continue
            if any(v in block.where and v in stored and any(
                    a not in issued for a in stored[v].before) for v in item.out):
                continue
            frees = sum(isinstance(a, int) and left[a] == item.args.count(a)
                        and a not in pinned for a in set(item.args))
            if item is not todo[0] and len(item.out) > frees and room <= reserve:
                continue        # keep registers for the oldest work
            same = ((item.selector is not None and held[8] == item.selector)
                    + (item.control is not None and held[VC0] == item.control))
            ranked.append((w_height*height[item] - w_index*index[item] + jitter[item]
                           + w_free*(frees - len(item.out)) + w_same*same, -index[item], item))
        ranked.sort(key=lambda x: x[:2], reverse=True)
        keep = set()
        for rank, (_, _, item) in enumerate(ranked):
            done = step(item, keep)
            if done:
                out.append((now, *done))
                break
            if rank >= urgent:
                continue
            # Do not take away what a more urgent instruction waits for.
            keep |= {a for a in item.args if isinstance(a, tuple)}
            if item.selector:
                keep.add(item.selector)
            if item.control is not None and held[VC0] == item.control:
                keep.add(("vc0", item.control))
        idle = 0 if done_at(out, now) else idle + 1
        now += 1
    return out


def done_at(out, now):
    return bool(out) and out[-1][0] == now


def blocks(q14):
    """The three blocks on named values, from the same program as dual."""
    table = Table()
    start, loop = dual.front(table), dual.body(table)
    tail = list(dual.allocate(dual.tail_graph(q14), table))
    history = (6, 7)
    out = (rename([op for op in start if "vo0" not in op.node.writes], table, (), history),
           rename(loop, table, history, history), rename(tail, table, history, ()))
    out[2].move = True
    return out


def build(q14=False, seeds=SEEDS):
    """Return (code, table, first offset of r0 to r7), like dual.build()."""
    front, loop, tail = blocks(q14)
    names = "front", "loop", "tail_q14" if q14 else "tail"
    plans = [schedule(b, seeds[n]) for b, n in zip((front, loop, tail), names)]
    if None in plans:
        raise ValueError("a seed does not give a schedule")
    rows = {}
    for plan in plans:
        for _, op, row in plan:
            if row is not None:
                op.offset = 64*rows.setdefault(row, len(rows))
    start = plans[0][-1][0] + 1
    plans[0].append((start, dual.load(12, 1, 64*rows.setdefault(GATHER*2, len(rows))), None))
    first = lambda plan: {op.base: op.offset for _, op, _ in reversed(plan)
                          if op.base is not None}
    enter = first(plans[1])
    if enter[2] != ANGLE or enter[3] != ROWS:
        raise ValueError(f"loop enters at {enter}")
    step = {1: 0, 2: 64, 3: 256}
    done = {b: enter[b] + PASSES*step[b] for b in enter}
    ahead = first(plans[2])
    if any(ahead.get(b, done[b]) != done[b] for b in (2, 3)):
        raise ValueError("the tail starts at another row than the loop ends")
    # A discarded load moves r1 from the loop's first row to the tail's.
    plans[2].insert(0, (0, dual.load(5, 1, done[1]), None))
    ahead = {b: o for b, o in ahead.items() if b not in enter}
    leaves = ({**ahead, **enter}, {b: enter[b] + step[b] for b in enter}, {})
    parts = [[(t, op) for t, op, _ in plan] for plan in plans]
    for part in parts:
        check(part)
    text = [lay([t for t, _ in part], fill([op for _, op in part], leave))
            for part, leave in zip(parts, leaves)]
    code = assemble(parts, text, HEADER, RET, between, PASSES)
    table = b"".join(struct.pack("<16I", *row) for row in rows)
    pointers = {**ahead, **enter, **first(plans[0])}
    return code, table, tuple(pointers.get(b, 0) for b in range(8))


def check(part):
    """The spacing rules of dual, on the final registers."""
    for k, (t, a) in enumerate(part):
        for u, b in part[k+1:k+12]:
            if u - t < between(a, b):
                raise ValueError(f"{a.node.op} to {b.node.op}: {u-t} packets")


def search(tries, first=0):
    """Best seed per block, with its length."""
    out = {}
    for q14 in (False, True):
        for name, block in zip(("front", "loop", "tail_q14" if q14 else "tail"), blocks(q14)):
            if name in out:
                continue
            best = (None, None)
            for seed in range(first, first + tries):
                plan = schedule(block, seed, best[0])
                if plan:
                    best = plan[-1][0] + 1, seed
            out[name] = best
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?")
    parser.add_argument("--q14", action="store_true", help="also write 16-bit samples")
    parser.add_argument("--search", type=int, metavar="TRIES", help="look for better seeds")
    parser.add_argument("--first", type=int, default=0, help="first seed to try")
    args = parser.parse_args()
    if args.search:
        print(search(args.search, args.first))
        raise SystemExit
    code, table, first = build(args.q14)
    print(f"{len(code)} code bytes, {len(table)} table bytes, pointers {first}")
    if args.directory:
        args.directory.mkdir(parents=True, exist_ok=True)
        (args.directory / "short_hw.bin").write_bytes(hw_image(code))
        (args.directory / "short.le32").write_bytes(table)
