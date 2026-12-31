# SPDX-License-Identifier: GPL-2.0-only
"""Run a Watch /4 kernel image packet by packet on real numbers.

A register read before the producer's latency has passed returns the previous
value, as on silicon. This model with vand/vxor -> vshift = 2 reproduces every
output byte of the reordered image that failed on the goggles, so it can test
latency guesses offline.

Registers hold 16 words: unit 0 owns words 0-7 and unit 1 words 8-15. A load or
store of any width puts unit 1 exactly 32 bytes after unit 0, and each unit
permutes with its own selector. With that, the model matches the whole 4,416
byte buffer dumped after the failed run, unit 1's stray stores included.

SQ.bkrep branches back two packets after its endpoint, so those two packets run
on every pass. This reproduces the whole 5,248 byte buffer dumped after the
first two-unit kernel, which had pointer updates there.
"""
import argparse
from pathlib import Path
import struct

from xc_bench_stub import LAYOUT
from xc_budget import images
from xc_native_reorder import _inputs, _outputs
from xc_native_schedule import describe
from xc_packets import NOP, flow, transfer
from xc_pipeline import NAMES, plan

WORD = 0xffffffff
# Values land after this many packets, unless a pair is listed in `slow`.
LATENCY = {"load": 1, "logic": 1, "alu": 3, "shift": 3, "vmovi": 3,
           "permute": 5, "vmpyx": 5, "vmpy": 5}
SILICON = {("logic", "shift"): 2}    # lower bound: 2, 3 and 4 fit equally
OUTPUTS = {"intermediate": (LAYOUT[2], 512), "history": (LAYOUT[4], 64),
           "packed": (LAYOUT[4] + 64, 64), "q14": (LAYOUT[7], 128)}


def signed(x, bits=32):
    half = 1 << (bits-1)
    return ((x & (2*half - 1)) ^ half) - half


def kind(node):
    return "logic" if node.op in ("vand", "vxor") else node.kind


def product(a, b):
    out = [0]*16
    for k in range(8):
        i, q, u, v = (signed(x, 16) for x in (a[k], a[k] >> 16, b[k], b[k] >> 16))
        out[k], out[k+8] = (i*u + q*v) & WORD, (q*u - i*v) & WORD
    return [[out[i] for i in lanes] for lanes in plan(NAMES)[2][:2]]


def shuffle(a, cfg):
    """Move 16 halfwords by 4-bit indices, lowest first."""
    half = [(x >> s) & 0xffff for x in a for s in (0, 16)]
    out = [half[(cfg[j >> 3] >> 4*(j & 7)) & 15] for j in range(16)]
    return [out[2*k] | out[2*k+1] << 16 for k in range(8)]


def halves(a, b):
    return ((a + b) & 0xffff) | (((a & 0xffff0000) + b) & 0xffff0000)


LANE = {"vadd32": lambda a, b: a + b, "vsub32": lambda a, b: a - b,
        "vand": lambda a, b: a & b, "vxor": lambda a, b: a ^ b,
        "vadd16": halves}


def execute(node, args):
    a = args[0]
    if node.kind == "permute":
        if node.raw[2] & 2:     # gather in front of vmpy: low half of each word
            return [[a[2*k] & 0xffff | (a[2*k+1] & 0xffff) << 16 for k in range(4)] + [0]*4]
        return [shuffle(a, args[1])]
    if node.kind == "vmpyx":
        return product(*args)
    if node.kind == "vmpy":     # eight packed halfwords each
        x, y = ([signed(v[k >> 1] >> 16*(k & 1), 16) for k in range(8)] for v in args)
        return [[p*q & WORD for p, q in zip(x, y)]]
    if node.op == "vshiftw":
        return [[((x >> 1) & 0x7fff7fff) | (x & 0x80008000) for x in a]]
    if node.kind == "shift":
        n = args[1]
        return [[(x << n if n > 0 else signed(x) >> -n) & WORD for x in a]]
    return [[LANE[node.op](x, y) & WORD for x, y in zip(*args)]]


def both(node, args):
    """Run one instruction in each unit on its own half of the registers."""
    units = [execute(node, [x if isinstance(x, int) else x[u:u+8] for x in args])
             for u in (0, 8)]
    return [a + b for a, b in zip(*units)]


def run(image, memory, slow=SILICON, layout=LAYOUT):
    """Return the buffer after one call. layout: first offset of r0 to r7."""
    memory = bytearray(memory)
    size = len(memory)
    cursor = list(layout)
    history = {}        # register -> [(issue packet, producer kind, value)]

    def read(reg, reader):
        for issued, producer, value in reversed(history[reg]):
            need = slow.get((producer, reader), LATENCY[producer])
            # Stores read late: the scheduler's shorter store distances hold.
            if now - issued >= (1 if reader == "store" else need):
                return value
        return 0 if reg == "vc0" else [0]*16

    def row(at):
        # Unit 1 may read past the buffer. Its value is then unknown.
        return (list(struct.unpack_from("<8I", memory, at))
                if 0 <= at <= size - 32 else [0xaaaaaaaa]*8)

    for now, raw in enumerate(flow(image)):
        if raw == NOP or raw[0] == 0xd8:
            continue
        node = describe(raw)
        if node.kind == "ret":
            return bytes(memory)
        if node.kind in ("load", "store"):
            _, base, width, delta = transfer(raw)
            at = cursor[base]
            cursor[base] += delta
            if at < 0 or at + 32 > size and node.kind == "load":
                raise ValueError(f"r{base} points outside the buffer")
            if node.kind == "store":
                value = read(_inputs(node)[0], "store")
                for unit in (0, 1):
                    part = struct.pack("<8I", *value[8*unit:8*unit+8])[:width]
                    to = at + 32*unit
                    memory[to:to+width] = part[:max(0, size - to)]
                results = []
            else:
                results = [row(at) + row(at + 32)]
        elif node.kind == "vmovi":
            results = [signed(raw[3], 6)]
        else:
            results = both(node, [read(r, kind(node)) for r in _inputs(node)])
        for reg, value in zip(_outputs(node), results):
            history[reg] = history.get(reg, [])[-7:] + [(now, kind(node), value)]


def outputs(memory):
    return {name: memory[at:at+size] for name, (at, size) in OUTPUTS.items()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path, help="buffer loaded before the call")
    parser.add_argument("after", type=Path, help="buffer dumped from the goggles")
    args = parser.parse_args()
    device = outputs(args.after.read_bytes())
    for name, image in images().items():
        ours = outputs(run(image, args.before.read_bytes()))
        print(name, *(f"{k}: {sum(a != b for a, b in zip(ours[k], device[k]))} bytes differ"
                      for k in device), sep="  ")
