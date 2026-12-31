# SPDX-License-Identifier: GPL-2.0-only
import random
import struct
import unittest

from xc_bench_stub import LAYOUT, buffers
from xc_budget import count, images
from xc_native_dual import (STATE_SIZE, WORK_SIZE, _instructions, build, encode, kind,
                            load, q14_order, state_in, store)
from xc_native_join import join
from xc_native_reorder import _inputs, _outputs
from xc_native_schedule import describe
from xc_packets import NOP, flow, packets, transfer
from xc_simulate import outputs, run

GUARD = b"\x55"*64


def words(raw):
    return struct.unpack(f"<{len(raw)//4}I", raw)


def signal(rng, kind):
    """256 IQ words. Weak and empty stretches exercise the dropout logic."""
    out = []
    for n in range(256):
        quiet = (kind == "gaps" and n % 97 > 40 or kind == "zero"
                 or kind == "step" and n < 140)
        limit = 0 if quiet else {"faint": 3, "full": 32767}.get(kind, 2000)
        i, q = rng.randint(-limit, limit), rng.randint(-limit, limit)
        out.append((i & 0xffff) | (q & 0xffff) << 16)
    if kind == "minimum":
        out = [0x80008000]*256
    return struct.pack("<256I", *out)


def timeline(image):
    """(packet number, instruction) for a whole call."""
    for now, raw in enumerate(flow(image)):
        if raw != NOP and raw[0] != 0xd8 and describe(raw).kind != "ret":
            yield now, describe(raw)


class Reference:
    """The one-unit kernel. Its scheduled form matched the host on the goggles."""
    image = images()["scheduled"]
    table = join(True)[1]

    def __init__(self, seed):
        rng = random.Random(seed)
        value = lambda: rng.randint(-20000, 20000) & 0xffffffff
        self.history = [[value()]*8, [value(), value()]*4]
        self.state = [[value() for _ in range(8)], [value()]*8, [seed & 1]*8, [0]*8,
                      [(-100 if seed % 3 else 9) & 0xffffffff]*8]

    def chunk(self, iq):
        entry = struct.pack("<24I", *[1]*8, *self.history[0], *self.history[1])
        state = struct.pack("<40I", *sum(self.state, []))
        memory = run(self.image, buffers(iq, self.table, entry, state))
        out = outputs(memory)
        self.history = [list(words(out["history"][:32])), list(words(out["history"][32:]))]
        raw = words(memory[LAYOUT[6]:LAYOUT[6]+160])
        self.state = [list(raw[k:k+8]) for k in range(0, 40, 8)]
        return out["packed"], out["q14"]


class Dual:
    build = staticmethod(build)

    def __init__(self, reference, q14):
        self.code, self.table, first = self.build(q14)
        self.q14 = q14
        h, s = reference.history, reference.state
        self.state = state_in(h[0], h[1], s[0], s[1], s[2][0], s[3][0], s[4][0])
        sizes = (1024, len(self.table), WORK_SIZE, 64, STATE_SIZE, 128)
        names = ("iq", "table", "work", "packed", "state", "q14")
        self.at, self.size, cursor = {}, dict(zip(names, sizes)), 0
        for name, size in zip(names, sizes):
            self.at[name], cursor = cursor, cursor + size + len(GUARD)
        self.length = cursor
        order = ("iq", "table", "work", "work", "packed", "state", "state", "q14")
        self.pointers = tuple(self.at[n] + o for n, o in zip(order, first))

    def chunk(self, iq):
        memory = bytearray(b"\x55"*self.length)
        for name, raw in (("iq", iq), ("table", self.table), ("state", self.state)):
            memory[self.at[name]:self.at[name]+len(raw)] = raw
        after = run(self.code, memory, layout=self.pointers)
        part = lambda n: after[self.at[n]:self.at[n]+self.size[n]]
        for name in self.at:
            end = self.at[name] + self.size[name]
            assert after[end:end+len(GUARD)] == GUARD, f"wrote past {name}"
        assert (part("iq"), part("table")) == (iq, self.table), "input changed"
        self.state = part("state")
        return part("packed"), q14_order(part("q14")) if self.q14 else None


class Kernel(unittest.TestCase):
    def compare(self, seed, kinds, q14):
        reference = Reference(seed)
        dual = Dual(reference, q14)
        rng = random.Random(seed + 1000)
        for n, kind in enumerate(kinds):
            iq = signal(rng, kind)
            packed, wide = reference.chunk(iq)
            ours = dual.chunk(iq)
            self.assertEqual(ours[0], packed, (seed, n, kind))
            if q14:
                self.assertEqual(ours[1], wide, (seed, n, kind))

    def test_matches_the_proven_kernel_over_a_stream(self):
        kinds = ("normal", "gaps", "step", "zero", "normal", "faint", "faint",
                 "full", "minimum", "gaps", "normal", "zero", "zero", "step")
        for seed in range(4):
            self.compare(seed, kinds, q14=True)

    def test_video_only_kernel(self):
        self.compare(7, ("normal", "gaps", "zero", "step", "full"), q14=False)

    def test_packet_budget(self):
        # 8.33 us at 2.22 ns per packet is 3,750 packets.
        self.assertLess(count(build()[0])["packets"], 3000)

    def test_uses_only_known_instruction_forms(self):
        def form(raw):
            if raw[0] == 0xc7:
                write, _, width, _ = transfer(raw)
                return write, width
            return raw[0], raw[1] & 0xfc, len(raw)
        proven = {form(r) for r in _instructions(images()["scheduled"])}
        ours = {form(r) for r in _instructions(build(True)[0])}
        self.assertLessEqual(ours, proven)

    def test_no_distance_is_shorter_than_on_silicon(self):
        # The first reordered kernel failed because it used an unproven one.
        def shortest(image):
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
        # The one unproven distance: copying IQ rows, two packets apart.
        proven = {(("read", False), "load", "store"): 2}
        for name in ("scheduled", "reordered"):     # both correct on the goggles
            for key, value in shortest(images()[name]).items():
                proven[key] = min(proven.get(key, 99), value)
        for key, value in shortest(build(True)[0]).items():
            # Slow results land packets after issue, so an earlier read of the
            # old value is safe at any distance.
            slow = key[0] == "reuse" and key[2] not in ("load", "logic")
            if value < 7 and not slow:      # seven: the first, padded spacing
                self.assertGreaterEqual(value, proven.get(key, 7), key)

    def test_only_nops_run_after_the_loop_endpoint(self):
        # The first image on the goggles had pointer updates there.
        image = build()[0]
        chunks = list(packets(image))
        at, head = next((pos, raw) for pos, raw in chunks if raw[0] == 0xd8)
        end = at + 2*((int.from_bytes(head[:4], "big") >> 7) & 0x1fff)
        self.assertEqual([raw for pos, raw in chunks if pos >= end][:3], [NOP]*3)
        issued = list(flow(image))
        self.assertEqual(count(image)["packets"], len(issued))

    def test_reproduces_the_failure_seen_on_the_goggles(self):
        # Without the two NOPs the tail's first pointer updates run each pass.
        good, table, first = build(True)
        chunks = list(packets(good))
        at, head = next((pos, raw) for pos, raw in chunks if raw[0] == 0xd8)
        end = at + 2*((int.from_bytes(head[:4], "big") >> 7) & 0x1fff)
        bad = good[:end+2] + good[end+6:]
        kernel = Dual(Reference(0), True)
        iq = signal(random.Random(1), "normal")
        want = kernel.chunk(iq)
        broken = Dual(Reference(0), True)
        broken.code = bad
        with self.assertRaises((AssertionError, ValueError)):
            self.assertEqual(broken.chunk(iq), want)

    def test_store_strides_keep_the_source_register(self):
        for stride in (0, 32, 256, 288, -224, -256):
            raw = encode(store(8, 2, 0), stride)
            self.assertEqual(transfer(raw), (True, 2, 32, stride))
        for stride in (64, 128, 192, -64, -32):
            with self.assertRaises(ValueError):
                encode(store(8, 2, 0), stride)
        self.assertEqual(encode(store(4, 2, 0), 32).hex(), "c7acc0103800")
        self.assertEqual(transfer(encode(load(5, 3, 0), -96)), (False, 3, 32, -96))
        with self.assertRaises(ValueError):
            store(5, 2, 0)


if __name__ == "__main__":
    unittest.main()
