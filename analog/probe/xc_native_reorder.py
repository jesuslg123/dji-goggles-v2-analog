# SPDX-License-Identifier: GPL-2.0-only
"""Reorder the XC4500 Watch /4 kernel so real work fills the latency gaps.

xc_native_schedule.py keeps the generator's instruction order and pads with
NOPs. This pass moves instructions inside each straight-line block (entry,
loop body, postprocessing) without renaming registers or changing the
instruction count. Only loads from the constant table (r1) may move past
other memory accesses. Their post-increments are recomputed for the new order.

trace() is a separate symbolic model. It replays an image packet by packet
with the measured latencies and returns every store as (address, expression),
so two images can be compared without running the DSP.
"""
import hashlib
import struct

from xc_native_schedule import _split, describe, required
from xc_packets import NOP, flow, transfer, packets as split_packets

TABLE = 1  # pointer register of the read-only selector/literal table


def settle(prod):
    """Packets until every kind of consumer sees prod's result."""
    if prod.kind == "load":
        return 5 if "vi8" in prod.writes else 1
    if prod.kind == "alu" and prod.op in ("vand", "vxor"):
        return 2
    return {"alu": 3, "shift": 3, "vmovi": 3,
            "permute": 5, "vmpy": 5, "vmpyx": 5}.get(prod.kind, 1)


def is_table(node):
    return node.kind == "load" and transfer(node.raw)[1] == TABLE


def distance(a, b):
    """Minimum packet distance from a to a later b, or 0 if independent."""
    need = required(a, b)
    if a.reads & b.writes:
        # The hardware-validated image reloads vi8 one packet after storing it.
        need = max(need, 1)
    if a.writes & b.writes:
        need = max(need, settle(a))
    if a.kind in ("load", "store") and b.kind in ("load", "store"):
        if not is_table(a) and not is_table(b):
            need = max(need, 1)
    if a.min_after or b.min_after:
        # phase_setup (loads into vo0) is not understood: nothing crosses it.
        need = max(need, a.min_after + 1)
    return need


def order(block, need_between=None, edges=None):
    """Critical-path list schedule. Returns [(packet time, index)].

    edges lists extra (before, after) pairs. By default the first table load
    comes before the others.
    """
    need_between = need_between or distance
    count = len(block)
    succ = [[] for _ in block]
    waiting = [0]*count
    for i, a in enumerate(block):
        for j in range(i+1, count):
            need = need_between(a, block[j])
            if need:
                succ[i].append((j, need))
                waiting[j] += 1
    # Every block enters with r1 on its first table row.
    if edges is None:
        tables = [i for i, node in enumerate(block) if is_table(node)]
        edges = [(tables[0], j) for j in tables[1:]]
    for i, j in edges:
        succ[i].append((j, 1))
        waiting[j] += 1
    height = [0]*count
    for i in reversed(range(count)):
        height[i] = max((need + height[j] for j, need in succ[i]), default=0)
    earliest = [0]*count
    ready = {i for i in range(count) if not waiting[i]}
    out = []
    now = 0
    while ready:
        now = max(now, min(earliest[i] for i in ready))
        best = min((i for i in ready if earliest[i] <= now),
                   key=lambda i: (-height[i], i))
        ready.remove(best)
        out.append((now, best))
        for j, need in succ[best]:
            earliest[j] = max(earliest[j], now + need)
            waiting[j] -= 1
            if not waiting[j]:
                ready.add(j)
        now += 1
    return out


def restride(before, after):
    """Give table loads the post-increments that fit their new order."""
    where = {}
    cursor = 0
    for node in before:
        if is_table(node):
            where[id(node)] = cursor
            cursor += transfer(node.raw)[3]
    loads = [k for k, node in enumerate(after) if is_table(node)]
    targets = [where[id(after[k])] for k in loads] + [cursor]
    out = [node.raw for node in after]
    for k, here, there in zip(loads, targets, targets[1:]):
        stride = there - here
        if stride % 32 or not -32768 <= stride < 32768:
            raise ValueError(f"table stride {stride} cannot be encoded")
        word = struct.unpack(">I", out[k][:4])[0] & ~(1 << 18)
        word |= ((stride >> 5) & 1) << 18
        out[k] = struct.pack(">IH", word, 0x3800 | ((stride >> 6) & 1023))
    return out


def gap(head, tail, need_between=None):
    """NOPs needed between scheduled blocks, each a list of (time, node)."""
    need_between = need_between or distance
    end = head[-1][0]
    return max([0] + [need - (end - t + 1 + u) for t, a in head
                      for u, b in tail if (need := need_between(a, b))])


def lay(times, cells):
    out = bytearray()
    now = 0
    for t, raw in zip(times, cells):
        out += NOP*(t - now) + raw
        now = t + 1
    return bytes(out)


def reorder(data, slots=2):
    """slots=0 rebuilds the images that ran on the goggles."""
    pre, header, body, post = _split(data)
    if post[-1].kind != "ret":
        raise ValueError("missing return")
    blocks, text = [], []
    for block in (pre, body, post[:-1]):
        plan = order(block)
        nodes = [block[i] for _, i in plan]
        times = [t for t, _ in plan]
        blocks.append(list(zip(times, nodes)))
        text.append(lay(times, restride(block, nodes)))
    return assemble(blocks, text, header, post[-1].raw, slots=slots)


def assemble(blocks, text, header, ret, need_between=None, passes=None, slots=2):
    """Join entry, loop body and tail with the NOPs their results need.

    The two packets after the loop endpoint run on every pass. slots is the
    number of NOPs to put there.
    """
    entry, loop, tail = blocks
    # The header is one packet. The endpoint NOP and at least one more NOP
    # follow the last instruction, as in the hardware-validated image.
    before = max(0, gap(entry, loop, need_between) - 1)
    close = max(1, gap(loop, loop, need_between) - 1, gap(loop, tail, need_between) - 1)
    end = 6 + len(text[1]) + close*len(NOP)
    word = struct.unpack(">I", header[:4])[0]
    word = (word & ~(0x1fff << 7)) | ((end >> 1) << 7)
    if passes is not None:
        word = word & ~127 | (passes - 1)
    if end >= 0x4000:
        raise ValueError("loop body too long")
    # Let the last results settle before the caller runs.
    settle_nops = max([0] + [settle(getattr(n, "node", n)) - (tail[-1][0] - t + 1)
                             for t, n in tail])
    return (text[0] + NOP*before + struct.pack(">I", word) + header[4:6]
            + text[1] + NOP*(close + 1 + slots) + text[2] + NOP*settle_nops + ret)


def _key(node):
    """Operation identity without register numbers."""
    word = int.from_bytes(node.raw[:4], "big")
    if node.kind == "vmpyx":
        return word & ~((15 << 15) | (15 << 8) | 15), node.raw[4:5], node.raw[5] >> 4
    if node.kind == "vmpy":
        return word & ~((15 << 14) | (15 << 6)), node.raw[4:5], node.raw[5] >> 4
    if node.kind == "vmovi":
        return node.raw
    if node.kind == "shift":
        return word & ~((15 << 5) | (15 << 9))
    return node.op


def _inputs(node):
    """Source registers in operand order."""
    word = int.from_bytes(node.raw[:4], "big")
    second = word & 0xffff
    if node.kind == "vmpyx":
        regs = (word >> 15) & 15, (word >> 8) & 15
    elif node.kind == "vmpy":
        regs = (word >> 14) & 15, (word >> 6) & 15
    elif node.kind == "permute":
        regs = (second >> 11) & 15, 8
    elif node.kind == "shift":
        return f"vi{(second >> 5) & 15}", "vc0"
    elif node.kind == "alu":
        regs = (second >> 5) & 15, ((word >> 27) & 8) | ((second >> 11) & 4) | (second & 3)
    else:
        return tuple(node.reads)
    return tuple(f"vi{r}" for r in regs)


def _outputs(node):
    if node.kind == "vmpyx":
        return f"vi{node.raw[3] & 15}", f"vi{node.raw[5] & 15}"
    return tuple(node.writes)


def trace(data, spaces=None):
    """Replay data symbolically. Returns (stores, final cursors, packets).

    spaces maps a pointer register to (buffer, offset). r2 continues the
    buffer that r3 reads. Raises ValueError on any latency violation.
    """
    cursors = {b: (f"r{b}", 0) for b in range(8)}
    cursors.update({3: ("work", 0), 2: ("work", 96)})
    cursors.update(spaces or {})
    regs = {}       # register -> (issue packet, producer, value)
    memory = {}
    stores = []

    def intern(*key):
        return hashlib.sha256(repr(key).encode()).hexdigest()[:16]

    chunks = dict(split_packets(data))
    hold = None
    for now, raw in enumerate(flow(data)):
        if raw == NOP:
            continue
        node = describe(raw)
        if hold is not None and now < hold:
            raise ValueError(f"packet {now}: inside the phase_setup window")
        if node.kind == "ret":
            late = [r for r, (t, p, _) in regs.items() if now - t < settle(p)]
            if late:
                raise ValueError(f"return with results in flight: {late}")
            return stores, cursors, now + 1
        if node.kind == "header":
            word = int.from_bytes(raw[:4], "big")
            pc = next(pos for pos, line in chunks.items() if line == raw)
            end = pc + 2*((word >> 7) & 0x1fff)
            if chunks.get(end) != NOP or chunks.get(end - 2) != NOP:
                raise ValueError("loop must end in two NOP packets")
            continue
        args = []
        for reg in _inputs(node):
            if reg not in regs:
                raise ValueError(f"packet {now}: {reg} read before any write")
            t, producer, value = regs[reg]
            if now - t < required(producer, node):
                raise ValueError(f"packet {now}: {node.op} reads {reg} too early")
            args.append(value)
        if node.kind in ("load", "store"):
            write, base, width, delta = transfer(raw)
            space, offset = cursors[base]
            cursors[base] = space, offset + delta
            if write:
                memory[space, offset] = width, args[0]
                stores.append((space, offset, width, args[0]))
                result = None
            else:
                size, result = memory.get((space, offset), (32, None))
                if size != 32:
                    raise ValueError("load of a partly written row")
                if result is None:
                    result = intern("memory", space, offset)
        else:
            result = intern(_key(node), *args)
        for k, reg in enumerate(_outputs(node)):
            if reg in regs and now - regs[reg][0] < settle(regs[reg][1]):
                raise ValueError(f"packet {now}: {reg} overwritten in flight")
            regs[reg] = now, node, intern("part", k, result) if k else result
        hold = now + 1 + node.min_after if node.min_after else None
