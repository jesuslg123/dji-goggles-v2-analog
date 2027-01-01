# SPDX-License-Identifier: GPL-2.0-only
"""XC4500 Watch /4 kernel that adds the radio's two receive rings.

The kernel multiplies each averaged IQ sample by the conjugate of the one before. That removes the
phase that each antenna adds, so the products of both rings can be added as they are, and
the stronger ring weighs more by itself. All after that is done once. Video only, no 16-bit output.

The arithmetic is that of xc_native_dual.py, written again with fewer instructions, and scheduled by
xc_native_short.py. First come the products of all four groups of 32 samples. Then the loop
finds the angles of two groups at a time, because their division is one long chain of waits.

r7 points to the second ring's own memory: SECOND_SIZE bytes, the last averaged IQ of the
chunk before and then the IQ, which the kernel overwrites. The interleaved rows of the second ring go to ROWS_2, in
the reach of the scratch pointers.

The sum cannot overflow where one ring did not: each product is at most 2^31 / 8, the filter
adds four of them, and the largest value needs -32768 in I and Q of both rings.
"""
import argparse
from itertools import zip_longest
from pathlib import Path
import random
import struct

import xc_native_dual as dual
from xc_native_dual import (ENERGY, GATHER, HEADER, LAST, ONES, PASSES, PREVIOUS,
                            RET, ROWS, STATE, between, fill, pair)
from xc_native_image import hw_image
from xc_native_reorder import assemble, gap, lay
from xc_native_short import Block, Item, check, finish, schedule

HISTORY_2, IQ_2 = 0, 64         # from r7
FILTERS = 6, 9, 7               # registers from group to group: last IQ of both rings, last odd sum
SECOND_SIZE = 1088
# X and Y of each group wait over the second ring's IQ, which has been copied by then. A store
# can only be 0 or 32 bytes modulo 256 behind the store before it.
X_Y = (128, 640), (256, 768), (384, 896), (512, 1024)
ROWS_2 = 0x2BF80 - 0x25580      # from r2 and r3: another free stretch of DTCM
# Scratch rows per group, for the same rule: strength, strength, angle, angle in each pass.
MAGNITUDE = 1024, 1280, 1088, 1344
ANGLE = 1568, 1824, 1632, 1888
FILLED, MISSING = 256, 544      # over the first ring's rows
# Where a table row may go, from r1: before the IQ, and in place of the 16-bit output (xc_bench_stub.SHORT).
ROOM = (*range(0, 0xCE0 - 63, 64), 0x1380, 0x13C0)
# Search results, one seed per block.
SEEDS = {
    "front": (324676249, 430975822, 377662433, 204716058, 340062620, 337751782, 389865004, 946789419, 842418112,
              917505713, 545038778, 846629801, 461689062, 138801555, 476958941, 802329980),
    "group": (961247699, 652714640, 548038454, 1053545362, 83376905, 643559733, 759991581, 663780260, 738778998,
              945456919, 1058606419, 353853692, 151481780, 882841611, 2514209, 202097479, 270470605, 874024171,
              295190229, 889635086, 431386084, 859799853, 106265852, 951529553, 77493404, 719833631, 739532733),
    "last": (423162848, 209302614, 205060821, 465337587, 531445534, 995037896, 340952724, 1072085687, 570366344,
             743996592, 1033205544, 236696764, 562214921, 844767565, 340056567, 128984581, 543692792, 182843714,
             595846648, 805226691, 957076090, 948020641, 523049558),
    "loop": (12088498, 677482841, 715992780, 711969232, 433882752, 970091232, 919867640, 970984903, 835766380,
             762289593, 229427115, 824537268, 687188358, 248973002, 1064741713, 292070772, 855649395, 522175723,
             237431086),
    "tail": (1056302134, 119814073, 860783520, 791690644, 305418354, 263296597, 616649367, 920258629, 823810250,
             126842229, 642598321, 461056431, 677213485, 701660811, 864997307, 1068546224, 745901357, 388679393,
             173168579, 903886997, 414092984, 784325113, 318172119, 77631140, 241782763, 1031452966, 505893153,
             181897199, 744367681, 612818262, 191823718),
}


def words(*indices):
    """Permute configuration: each word of the result is this word of the source."""
    return halfwords(*(2*i + k for i in indices for k in (0, 1)))


def halfwords(*indices):
    value = sum(i << 4*k for k, i in enumerate(indices))
    return pair((value & ONES, value >> 32) + (0,)*6)


def lanes(*chosen):
    """A mask with these words of each unit."""
    return pair([ONES*(k in chosen) for k in range(8)])


def same(value):
    return pair((value,)*8)


UNIT_1 = (0,)*8 + (ONES,)*8


def turns(*lists):
    """One of each list after the other."""
    return [item for row in zip_longest(*lists) for item in row if item is not None]


class Program(Block):
    """A block written as calls. Equal calls are made once."""

    def __init__(self, enter=()):
        super().__init__()
        self.known = {}
        for r in enter:
            self.enter[r] = self.value()
            self.where[self.enter[r]] = {r}

    def taken(self):
        """The instructions since the last call, to put them in another order."""
        items, self.items = self.items, []
        return items

    def op(self, kind, name, *args, control=None, selector=None, results=1):
        key = name, args, control, selector
        if key not in self.known:
            out = [self.value() for _ in range(results)]
            self.known[key] = out if results > 1 else out[0]
            self.items.append(Item(kind, name, list(args), out, control, selector))
        return self.known[key]

    def read(self, base, offset):
        out = self.value()
        self.items.append(Item("load", "load", [], [out], base=base, offset=offset))
        return out

    def write(self, base, offset, value, width=32):
        self.items.append(Item("store", "store", [value], [], base=base, offset=offset, width=width, write=True))

    def both(self, x, y): return self.op("logic", "vand", x, y)
    def xor(self, x, y): return self.op("logic", "vxor", x, y)
    def add(self, x, y): return self.op("alu", "vadd32", x, y)
    def sub(self, x, y): return self.op("alu", "vsub32", x, y)
    def add16(self, x, y): return self.op("alu", "vadd16", x, y)
    def shift(self, x, n): return self.op("shift", "vshift", x, control=n)
    def negative(self, x): return self.shift(x, -31)        # all ones below zero
    def perm(self, x, selector): return self.op("permute", "permute", x, selector=selector)
    def multiply(self, x, y): return self.op("vmpy", "vmpy", self.op("permute", "gather", x), y)

    def choose(self, x, y, mask):
        """y where the mask is set, else x."""
        return self.xor(x, self.both(self.xor(x, y), mask))

    def swap(self, x, y, mask):
        """x and y with the masked words exchanged: one more instruction than choose."""
        change = self.both(self.xor(x, y), mask)
        return self.xor(x, change), self.xor(y, change)

    # The arithmetic of the loop.

    def average(self, a, b):
        """16 IQ samples to 8, in the order 0 2 4 6 1 3 5 7. Which of a pair comes first does not matter."""
        a, b = (self.perm(x, words(0, 4, 1, 5, 2, 6, 3, 7)) for x in (a, b))
        x, y = self.swap(a, b, lanes(2, 3, 6, 7))
        y = self.perm(y, words(2, 3, 0, 1, 6, 7, 4, 5))
        return self.add16(self.both(x, y), self.op("shift", "vshiftw", self.xor(x, y), control=-1))

    def before(self, iq):
        """Each sample's neighbour. Word 0 belongs to the vector after this one."""
        return self.perm(iq, words(7, 4, 5, 6, 0, 1, 2, 3))

    def products(self, iq, last):
        """Even and odd products, each as X Y X Y. last: before() of the vector before."""
        own = self.before(iq)
        out = self.op("vmpyx", "vmpyx", iq, self.choose(last, own, lanes(*range(1, 8))), results=2)
        return [self.shift(x, -3) for x in out], own

    def filter(self, even, odd, last):
        """1 2 1 around each even product. last: the second result for the vector before."""
        own = self.perm(odd, words(6, 7, 0, 1, 2, 3, 4, 5))
        return self.add(self.add(self.choose(last, own, lanes(*range(2, 8))), odd), self.add(even, even)), own


def copy(p, group):
    """Interleave the halves of a group with overlapping stores: each store's second row
    is overwritten by the next one."""
    for base, start, rows in (0, 0, ROWS), (7, IQ_2, ROWS_2 + ROWS):
        for k in range(8*group, 8*group + 8):
            p.write(2, rows + 32*k, p.read(base, start + 32*(k//2 + 16*(k & 1))))


def front():
    """Rows of the first group, and what unit 1 needs from unit 0's half."""
    p = Program()
    copy(p, 0)
    copies, odd, history = p.taken(), [], []
    for base, start, state in (0, 0, (5, STATE["iq"])), (7, IQ_2, (7, HISTORY_2)):
        iq = p.average(p.read(base, start + 32*13), p.read(base, start + 32*14))
        last = p.before(iq)             # enough for the odd products
        odd.append(p.shift(p.op("vmpyx", "vmpyx", iq, last, results=2)[1], -3))
        # Unit 0 continues from the previous chunk.
        history.append(p.choose(p.read(state[0], state[1] + 32), last, UNIT_1))
    last = p.perm(p.add(*odd), words(6, 7, 0, 1, 2, 3, 4, 5))
    last = p.choose(p.read(5, STATE["pair"] + 32), last, UNIT_1)
    p.items = turns(copies, p.taken())
    p.leave = dict(zip(FILTERS, (*history, last)))
    finish(p)
    return p


def group(number):
    """32 samples of each ring per unit to X and Y of 8 products."""
    p = Program(FILTERS)
    *last, tail = (p.enter[r] for r in FILTERS)
    halves, work = [], []
    for half in range(2):
        iq, both, parts = [], [], []
        for ring in range(2):
            rows = ROWS + 256*number + 128*half + ring*ROWS_2
            iq.append(p.average(p.read(3, rows), p.read(3, rows + 64)))
            parts.append(p.taken())
        work += turns(*parts)
        parts = []
        for ring in range(2):
            products, last[ring] = p.products(iq[ring], last[ring])
            both.append(products)
            parts.append(p.taken())
        work += turns(*parts)
        out, tail = p.filter(*(p.add(*x) for x in zip(*both)), tail)
        halves.append(out)
        work += p.taken()
    # X Y X Y of both halves to all X and all Y.
    a, b = halves[0], p.perm(halves[1], words(1, 0, 3, 2, 5, 4, 7, 6))
    x, y = p.swap(a, b, lanes(1, 3, 5, 7))
    x, y = p.perm(x, words(0, 2, 4, 6, 1, 3, 5, 7)), p.perm(y, words(1, 3, 5, 7, 0, 2, 4, 6))
    work += p.taken()
    if number < PASSES - 1:             # the next rows fill the waits
        copy(p, number + 1)
        work = turns(work, p.taken())
    p.items = work
    p.write(7, X_Y[number][0], x)
    p.write(7, X_Y[number][1], y)
    p.read(7, X_Y[number][1])           # a load may step anywhere, a store not
    step = [p.items[-1]]
    if number < PASSES - 1:
        p.leave = dict(zip(FILTERS, (*last, tail)))
    else:
        p.write(7, HISTORY_2, last[1])
        p.read(7, HISTORY_2)
        p.write(6, STATE["iq"], last[0])
        p.write(6, STATE["pair"], tail)
        step.append(p.items[-3])
    finish(p)
    for item in step:
        for later in p.items[p.items.index(item)+1:]:
            if later.base == 7:
                later.before.setdefault(item, 1)
    return p


def end(p, group):
    """Strength and angle of X, Y."""
    x, y = (p.read(7, at) for at in X_Y[group])
    left, below = p.negative(x), p.negative(y)
    x, y = p.sub(p.xor(x, left), left), p.sub(p.xor(y, below), below)
    p.write(2, MAGNITUDE[group], p.add(x, y))
    # Shift both until their sum has 16 bits. The sum itself may need 32, so follow its half.
    half = p.add(y, p.shift(p.sub(x, y), -1))
    for n, limit in (8, 0x3fffff), (4, 0x3ffff), (2, 0xffff):
        big = p.negative(p.sub(same(limit), half))
        x, y = (p.choose(v, p.shift(v, -n), big) for v in (x, y))
        if n > 2:
            half = p.choose(half, p.shift(half, -n), big)
    # The last limit, for the half before its shift by 2.
    big = p.negative(p.sub(p.xor(same(0x7fff), p.both(big, same(0x18000))), half))
    x, y = (p.choose(v, p.shift(v, -1), big) for v in (x, y))
    # 13 bits of |x - y| / (x + y + 1), without restoring.
    rest, whole = p.sub(x, y), p.add(p.add(x, y), same(1))
    steep = p.negative(rest)
    rest = p.shift(p.sub(p.xor(rest, steep), steep), 14)
    whole = p.shift(whole, 14)
    rest = p.sub(p.add(rest, rest), whole)          # the first rest is never negative
    for _ in range(13):
        rest = p.sub(p.add(rest, rest), p.xor(whole, p.negative(rest)))
    ratio = p.xor(p.both(rest, same(0x1fff)), same(0x1fff))
    # The angle: ratio*(0x2afb - 0xafb*ratio), then the quadrant.
    gathered = lambda v: pair([v | v << 16]*4 + [0]*4)
    slope = p.sub(same(0x2afb), p.shift(p.multiply(p.both(ratio, ratio), gathered(0xafb)), -13))
    turn = p.multiply(p.sub(p.xor(ratio, steep), steep), p.op("permute", "gather", slope))
    turn = p.add(p.shift(turn, -14), same(0x1000))
    # Registers are short during the division, so read the signs again.
    left, below = (p.op("shift", "vshift", p.read(7, at), control=-31) for at in X_Y[group])
    angle = p.sub(p.add(left, same(0x2000)), p.xor(turn, left))
    p.write(2, ANGLE[group], p.sub(p.xor(angle, below), below))


def loop():
    """The division is one long chain. So a pass works on two groups in turns."""
    p, chains = Program(), []
    for group in 0, 1:
        end(p, group)
        chains.append(p.taken())
    p.items = turns(*chains)
    finish(p)
    # A pass takes over r7 where the pass before leaves it.
    first, *others = [i for i in p.items if i.base == 7]
    for item in others:
        item.before[first] = 1
    return p


def tail():
    """After the loop: fill holes, squelch, clip jumps, pack. The arithmetic of xc_native_dual.tail_graph()."""
    p = Program()
    p.move = True
    add, sub, both, choose, negative = p.add, p.sub, p.both, p.choose, p.negative

    def broadcast(x, lane): return p.perm(x, words(*[lane]*8))

    p.read(2, MAGNITUDE[0] + 128)       # where the loop ends: no store can step from there
    # A missing lane takes the closest earlier valid one. Unit 1 marks the
    # lanes that still wait for the last value of unit 0.
    last, waiting, energy = p.read(5, STATE["last"] + 32), UNIT_1, None
    for k in range(PASSES):
        m, x = p.read(3, MAGNITUDE[k]), p.read(3, ANGLE[k])
        over = sub(same(1 << 24), m)
        m_capped = add(m, both(over, negative(over)))
        energy = m_capped if energy is None else add(energy, m_capped)
        missing = negative(sub(m, same(8)))
        for n in 1, 2, 4:
            earlier = words(*(max(i-n, 0) for i in range(8)))
            x = choose(x, p.perm(x, earlier), missing)
            missing = both(missing, p.perm(missing, earlier))
        x = choose(x, last, missing)
        missing = both(missing, waiting)
        p.write(2, FILLED + 64*k, x)
        p.write(2, MISSING + 64*k, missing)
        last = broadcast(x, 7)
        if k < PASSES - 1:
            waiting = broadcast(missing, 7)
    p.write(2, LAST + 32, last)
    for bit in 1, 2, 4:
        energy = add(energy, p.perm(energy, words(*(i ^ bit for i in range(8)))))
    p.write(2, ENERGY + 32, energy)
    last = p.read(3, LAST)              # unit 1: last value of unit 0
    p.read(2, FILLED)                   # no store can step back 64 bytes
    p.write(2, ENERGY - 32, energy)
    energy = add(energy, p.read(3, ENERGY))         # the other unit's sum
    p.write(2, PREVIOUS, p.read(5, STATE["angles"] + 32))
    p.write(2, PREVIOUS + 32, x)        # unit 0 has no waiting lanes

    was_dead = sub(same(0), p.read(5, STATE["dead"]))
    dead = negative(sub(energy, add(same(1100), both(was_dead, same(801)))))
    p.write(6, STATE["dead"], both(dead, same(1)))
    heard = both(p.xor(dead, same(ONES)), p.xor(was_dead, same(ONES)))
    p.write(6, STATE["silent"], add(p.read(5, STATE["silent"]), both(dead, same(64))))
    # How many bits the energy has: compare it with every power of two at once.
    bits = None
    for k in range(4):
        limits = pair([(1 << 8*k + i + 1) - 1 if 8*k + i < 30 else 0x7fffffff for i in range(8)])
        more = negative(sub(limits, energy))
        bits = more if bits is None else add(bits, more)
    for bit in 1, 2, 4:
        bits = add(bits, p.perm(bits, words(*(i ^ bit for i in range(8)))))
    level = sub(same(1), bits)
    old = p.read(5, STATE["level"])     # before the write: state is updated in place
    p.write(6, STATE["level"], level)
    change = sub(level, old)
    sign = negative(change)
    jump = negative(sub(same(5), sub(p.xor(change, sign), sign)))
    jump = both(jump, p.xor(negative(old), same(ONES)))

    prev = p.read(3, PREVIOUS)          # unit 1: final vector of unit 0
    limit, video = same(6500), []
    offset = p.xor(same(0x80808080), both(heard, same(0x80008000)))     # silence is -32768, and 128 rounds
    for k in range(PASSES):
        x = p.read(3, FILLED + 64*k)
        x = choose(x, last, p.read(3, MISSING + 64*k))
        # The two samples before each, in the lanes they came from until the permute.
        two, one = (p.perm(choose(x, prev, lanes(*range(8-n, 8))), words(*((i-n) % 8 for i in range(8))))
                    for n in (2, 1))
        step = sub(x, two)
        step = both(step, negative(step))
        low, high = add(two, step), sub(x, step)
        over, under = sub(one, high), sub(low, one)
        y = sub(one, both(over, negative(sub(limit, over))))
        y = add(y, both(under, negative(sub(limit, under))))
        if k == 0:
            y = choose(y, broadcast(y, 3), both(jump, pair([ONES]*3 + [0]*13)))
        video.append(y)
        prev = x
        if k & 1:       # two vectors as halfwords, then the upper byte of each
            y = both(p.xor(both(video[k-1], same(0xffff)), p.shift(y, 16)), heard)
            y = p.add16(y, offset)
            first = p.perm(y, halfwords(0, 4, 8, 12, 1, 5, 9, 13, *[0]*8))
            second = p.perm(y, halfwords(2, 6, 10, 14, 3, 7, 11, 15, *[0]*8))
            y = p.xor(both(p.shift(first, -8), same(0x00ff00ff)), both(second, same(0xff00ff00)))
            p.write(4, 8*(k-1), y, 16)
    p.write(6, STATE["angles"], prev)
    p.write(6, STATE["last"], broadcast(prev, 7))
    finish(p)
    return p


PARTS = {"front": front, "group": lambda: group(0), "last": lambda: group(PASSES - 1), "loop": loop, "tail": tail}


def joined(plans):
    """One plan after the other, as close as their results allow."""
    out = []
    for plan in plans:
        start = 0
        if out:
            start = out[-1][0] + 1 + gap(*([(t, op) for t, op, _ in p] for p in (out, plan)), between)
        out += [(start + t, op, row) for t, op, row in plan]
    return out


def build(seeds=SEEDS):
    """Return (code, table, first offset of r0 to r7), like xc_native_short.build()."""
    blocks = [(front(), "front"), *((group(k), "group" if k < PASSES - 1 else "last") for k in range(PASSES)),
              (loop(), "loop"), (tail(), "tail")]
    plans = [schedule(b, seeds[n]) for b, n in blocks]
    if None in plans:
        raise ValueError("a seed does not give a schedule")
    plans = [joined(plans[:-2]), *plans[-2:]]
    rows = {}
    for plan in plans:
        for _, op, row in plan:
            if row is not None:
                op.offset = ROOM[rows.setdefault(row, len(rows))]
    start = plans[0][-1][0] + 1
    plans[0].append((start, dual.load(12, 1, ROOM[rows.setdefault(GATHER*2, len(rows))]), None))
    first = lambda plan: {op.base: op.offset for _, op, _ in reversed(plan) if op.base is not None}
    enter = first(plans[1])
    if (enter[2], enter[7]) != (MAGNITUDE[0], X_Y[0][0]) or 3 in enter:
        raise ValueError(f"loop enters at {enter}")
    step = {1: 0, 2: MAGNITUDE[2] - MAGNITUDE[0], 7: X_Y[2][0] - X_Y[0][0]}
    done = {b: enter[b] + PASSES//2*step[b] for b in enter}
    ahead = first(plans[2])
    if ahead[2] != done[2] or 7 in ahead:
        raise ValueError("the tail starts at another row than the loop ends")
    plans[2].insert(0, (0, dual.load(5, 1, done[1]), None))
    ahead = {b: o for b, o in ahead.items() if b not in enter}
    leaves = ({**ahead, **enter}, {b: enter[b] + step[b] for b in enter}, {})
    blocks_ = [[(t, op) for t, op, _ in plan] for plan in plans]
    for part in blocks_:
        check(part)
    text = [lay([t for t, _ in part], fill([op for _, op in part], leave))
            for part, leave in zip(blocks_, leaves)]
    code = assemble(blocks_, text, HEADER, RET, between, PASSES//2)
    table = bytearray(ROOM[len(rows)-1] + 64)
    for at, row in zip(ROOM, rows):
        table[at:at+64] = struct.pack("<16I", *row)
    pointers = {**ahead, **enter, **first(plans[0])}
    return code, bytes(table), tuple(pointers.get(b, 0) for b in range(8))


def _search(job):
    """One worker: random seeds for a third of the time, then small changes to its best."""
    from time import time
    name, seconds, number, start = job
    block = PARTS[name]()
    rng = random.Random(f"{name} {number} {start}")
    packets, best = None, start
    if start is not None:
        packets = schedule(block, start)[-1][0] + 1
    begin = time()
    while time() - begin < seconds:
        if best is None or start is None and time() - begin < seconds/3:
            seed = rng.randrange(1 << 30)
        else:
            old = best if isinstance(best, tuple) else (best,)
            keep = [s for s in old[1:] if rng.random() < 0.9]
            seed = (old[0], *keep, rng.randrange(1 << 30))
        plan = schedule(block, seed, packets)
        if plan:
            packets, best = plan[-1][0] + 1, seed
    return packets or 9999, best


def search(seconds, workers=8, seeds=SEEDS):
    """Best (packets, seed) per block, from the seeds in use on. seeds={}: from nothing."""
    from multiprocessing import Pool
    out = {}
    with Pool(workers) as pool:
        jobs = [(name, seconds, k, seeds.get(name)) for k in range(workers)
                for name in [tuple(PARTS)[k % len(PARTS)]]]
        for job, result in zip(jobs, pool.map(_search, jobs, chunksize=1)):
            out[job[0]] = min(out.get(job[0], (9999, None)), result, key=lambda x: x[0])
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?")
    parser.add_argument("--search", type=int, metavar="SECONDS", help="look for better seeds")
    args = parser.parse_args()
    if args.search:
        print(search(args.search))
        raise SystemExit
    code, table, pointers = build()
    print(f"{len(code)} code bytes, {len(table)} table bytes, pointers {pointers}")
    if args.directory:
        args.directory.mkdir(parents=True, exist_ok=True)
        (args.directory / "sum_hw.bin").write_bytes(hw_image(code))
        (args.directory / "sum.le32").write_bytes(table)
