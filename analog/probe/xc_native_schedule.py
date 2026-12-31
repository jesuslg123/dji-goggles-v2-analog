# SPDX-License-Identifier: GPL-2.0-only
"""Insert the minimum NOP packets needed between XC4500 instructions.

The pipeline has no interlocks. The prototype kept six NOP packets after
every packet; this scheduler tracks register producers and consumers and
inserts only the distance each dependency needs. Latencies were measured on
Goggles V2 V01.07 XC4500 #0 with minimal RAM-only probes (2026-12-27).
"""
from dataclasses import dataclass

from xc_packets import NOP, packets as split_packets, transfer


VB_LOGIC = ("vand", "vxor")


@dataclass(frozen=True)
class Node:
    raw: bytes
    kind: str
    op: str = ""
    reads: frozenset = frozenset()
    writes: frozenset = frozenset()
    min_after: int = 0


def _load_dest(raw):
    word = int.from_bytes(raw[:4], "big")
    reg = ((word >> 15) & 3) | ((word >> 17) & 12)
    return f"vi{reg}" if reg < 12 else f"vo{reg - 12}"


def _store_src(raw):
    word = int.from_bytes(raw[:4], "big")
    return "vi8" if word & 0x10000 else "vi4"


def describe(raw):
    if raw[:2] == b"\x3c\x1f":
        return Node(raw, "ret")
    if raw[0] == 0xd8:
        return Node(raw, "header")
    if raw[0] == 0xc7:
        write, base, width, delta = transfer(raw)
        if write:
            return Node(raw, "store", "store", frozenset((_store_src(raw),)), frozenset())
        dest = _load_dest(raw)
        return Node(raw, "load", "load", frozenset(), frozenset((dest,)),
                    6 if dest.startswith("vo") else 0)
    first = int.from_bytes(raw[:2], "big")
    if first in (0xbfd9, 0xbfda):
        second = int.from_bytes(raw[2:4], "big")
        a, d = (second >> 5) & 15, (second >> 9) & 15
        op = "vshift" if first == 0xbfd9 else "vshiftw"
        return Node(raw, "shift", op, frozenset((f"vi{a}", "vc0")), frozenset((f"vi{d}",)))
    if first == 0xaf77:
        cell = int.from_bytes(raw[2:4], "big")
        src, dst = (cell >> 11) & 15, cell & 15
        return Node(raw, "permute", "permute", frozenset((f"vi{src}", "vi8")),
                    frozenset((f"vi{dst}",)))
    if first == 0xbff4:
        return Node(raw, "vmovi", "vmovi", frozenset(), frozenset(("vc0",)))
    if first in (0xbfe4, 0xbfe5, 0xbfe6, 0xffe4, 0xffe5, 0xffe6):
        second = int.from_bytes(raw[2:4], "big")
        a, d = (second >> 5) & 15, (second >> 9) & 15
        b = (((first >> 14) & 1) << 3) | (((second >> 13) & 1) << 2) | (second & 3)
        low, base = first & 0xff, second & 0xc000
        if low == 0xe4:
            op = {0x0000: "vadd32", 0x8000: "vsub32",
                  0x4000: "vadd16", 0xc000: "vsub16"}[base]
        else:
            op = "vand" if low == 0xe5 else "vxor"
        return Node(raw, "alu", op, frozenset((f"vi{a}", f"vi{b}")), frozenset((f"vi{d}",)))
    word = int.from_bytes(raw[:4], "big")
    if raw[0] == 0xd6:
        a, b = (word >> 15) & 15, (word >> 8) & 15
        d, d2 = word & 15, raw[-1] & 15
        return Node(raw, "vmpyx", "vmpyx", frozenset((f"vi{a}", f"vi{b}")),
                    frozenset((f"vi{d}", f"vi{d2}")))
    if raw[0] == 0xee:
        a, b, d = (word >> 14) & 15, (word >> 6) & 15, raw[-1] & 15
        return Node(raw, "vmpy", "vmpy", frozenset((f"vi{a}", f"vi{b}")),
                    frozenset((f"vi{d}",)))
    raise ValueError(f"unknown instruction {raw.hex()}")


def required(prod, cons):
    """First packet distance at which cons sees prod's written registers."""
    shared = prod.writes & cons.reads
    if not shared:
        return 0
    if prod.kind == "load":
        # The permute config register is read early: a load into vi8 feeding
        # a permute needs distance 5 even though data loads need only 1.
        if "vi8" in shared and cons.kind in ("permute", "vmpy", "vmpyx"):
            return 5
        return 1
    if prod.kind == "store":
        return 1
    if prod.kind == "vmovi":
        return 3
    if prod.kind == "alu":
        if prod.op in VB_LOGIC:
            if cons.kind == "store":
                return 2
            if cons.kind == "shift":
                # A shift one packet later reads the old register. Four is
                # the shortest distance seen working; 2 and 3 are untested.
                return 4
            return 2 if cons.kind in ("permute", "vmpy", "vmpyx") else 1
        if cons.kind == "store":
            return 1
        return 3
    if prod.kind == "shift":
        return 1 if cons.kind == "store" else 3
    if prod.kind == "permute":
        return 5
    if prod.kind == "vmpyx":
        return 4 if cons.kind == "store" else 5
    if prod.kind == "vmpy":
        return 4 if cons.kind == "store" else 5
    raise ValueError(prod.kind)


def _check(node, t, state):
    delay = 0
    for reg in node.reads:
        item = state.get(reg)
        if item is None:
            continue
        prod_time, prod = item
        need = required(prod, node)
        if t - prod_time < need:
            delay = max(delay, need - (t - prod_time))
    return delay


def _update(node, t, state):
    for reg in node.writes:
        state[reg] = (t, node)


def _split(data):
    chunks = list(split_packets(data))
    header = next(((pos, raw) for pos, raw in chunks if raw[0] == 0xd8), None)
    if header is None:
        raise ValueError("missing SQ.bkrep header")
    hpos, hraw = header
    word = int.from_bytes(hraw[:4], "big")
    old_end = hpos + 2*((word >> 7) & 0x1fff)
    if data[old_end:old_end + 2] != NOP:
        raise ValueError("loop endpoint is not a NOP")
    pre, body, post = [], [], []
    for pos, raw in chunks:
        if raw == NOP or pos == hpos:
            continue
        node = describe(raw)
        if pos < hpos:
            pre.append(node)
        elif hpos + 6 <= pos < old_end:
            body.append(node)
        elif pos >= old_end + 2:
            post.append(node)
    if not body:
        raise ValueError("empty loop body")
    return pre, hraw, body, post


def schedule(data, passes=8, max_iterations=10000):
    pre, hraw, body, post = _split(data)
    gaps = [node.min_after for node in body]
    # Hardware loop-tail rule: two NOP packets after the last instruction;
    # the endpoint NOP is one of them.
    gaps[-1] = max(gaps[-1], 1)
    pre_gaps = [0]*len(pre)
    header_gap = 0
    post_gaps = [0]*len(post)
    for _ in range(max_iterations):
        changed = False
        failed = False
        state = {}
        t = 0
        for idx, node in enumerate(pre):
            t += pre_gaps[idx]
            delay = _check(node, t, state)
            if delay:
                pre_gaps[idx] += delay
                changed = failed = True
                break
            _update(node, t, state)
            t += 1
        if failed:
            continue
        t += header_gap
        t += 1  # SQ.bkrep header packet
        for p in range(passes):
            for i, node in enumerate(body):
                if i:
                    t += gaps[i - 1]
                delay = _check(node, t, state)
                if delay:
                    if i:
                        gaps[i - 1] += delay
                    elif p == 0:
                        header_gap += delay
                    else:
                        gaps[-1] += delay
                    changed = failed = True
                    break
                _update(node, t, state)
                t += 1
            if failed:
                break
            t += gaps[-1] + 1  # trailing NOPs and the endpoint NOP
        if failed:
            continue
        for j, node in enumerate(post):
            t += post_gaps[j]
            delay = _check(node, t, state)
            if delay:
                post_gaps[j] += delay
                changed = failed = True
                break
            _update(node, t, state)
            t += 1
        if not changed:
            break
    else:
        raise ValueError("scheduler did not converge")

    out = bytearray()
    for idx, node in enumerate(pre):
        out += NOP * pre_gaps[idx]
        out += node.raw
    out += NOP * header_gap
    body_bytes = bytearray()
    for i, node in enumerate(body):
        body_bytes += node.raw
        body_bytes += NOP * gaps[i]
    end = 6 + len(body_bytes)
    if end & 1 or end >= 0x4000:
        raise ValueError(f"invalid loop displacement 0x{end:X}")
    word = int.from_bytes(hraw[:4], "big")
    word = (word & ~(0x1fff << 7)) | ((end >> 1) << 7)
    out += word.to_bytes(4, "big") + hraw[4:6]
    out += body_bytes + NOP
    for j, node in enumerate(post):
        out += NOP * post_gaps[j]
        out += node.raw
    instruction_bytes = (sum(len(n.raw) for n in pre + body + post)
                         + len(hraw) + len(NOP))
    stats = {
        "safe_bytes": len(data),
        "scheduled_bytes": len(out),
        "instructions": len(pre) + len(body) + len(post) + 1,
        "nops": (len(out) - instruction_bytes) // len(NOP),
    }
    return bytes(out), stats
