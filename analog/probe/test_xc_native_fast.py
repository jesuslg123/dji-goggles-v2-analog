# SPDX-License-Identifier: GPL-2.0-only
"""The short video kernel against the reference, packet by packet."""
import random
import struct
import unittest

import xc_native_dual as dual
from test_xc_native_dual import GUARD, Reference, signal
from xc_budget import count, images
from xc_native_dual import STATE, STATE_SIZE, WORK_SIZE, state_in
from xc_native_fast import build
from xc_native_short import FAR, proven, shortest
from xc_packets import NOP, packets, transfer
from xc_simulate import run


def ordered(state):
    """This kernel keeps its history in the order in which it uses it."""
    words = struct.unpack("<128I", state)
    out = list(words)
    for row, order in (STATE["iq"], (7, 4, 5, 6, 0, 1, 2, 3)), (STATE["pair"], (6, 7, 0, 1, 2, 3, 4, 5)):
        for unit in 0, 8:
            at = row//4 + unit
            out[at:at+8] = [words[at+k] for k in order]
    return struct.pack("<128I", *out)


class Fast:
    """Keeps the state between chunks, and checks that nothing else is written."""
    code, table, first = build()

    def __init__(self, reference):
        h, s = reference.history, reference.state
        self.state = ordered(state_in(h[0], h[1], s[0], s[1], s[2][0], s[3][0], s[4][0]))
        self.size = dict(iq=1024, table=len(self.table), work=WORK_SIZE, packed=64, state=STATE_SIZE)
        self.at, self.length = {}, 0
        for name, size in self.size.items():
            self.at[name], self.length = self.length, self.length + size + len(GUARD)
        order = ("iq", "table", "work", "work", "packed", "state", "state", "packed")
        self.pointers = tuple(self.at[n] + o for n, o in zip(order, self.first))

    def chunk(self, iq):
        memory = bytearray(b"\x55"*self.length)
        for name, raw in (("iq", iq), ("table", self.table), ("state", self.state)):
            memory[self.at[name]:self.at[name]+len(raw)] = raw
        after = run(self.code, memory, layout=self.pointers)
        part = lambda n: after[self.at[n]:self.at[n]+self.size[n]]
        for name in self.at:
            end = self.at[name] + self.size[name]
            assert after[end:end+len(GUARD)] == GUARD, f"wrote past {name}"
        assert part("table") == self.table, "table changed"
        self.state = part("state")
        return part("packed")


KINDS = ("normal", "gaps", "step", "zero", "normal", "faint", "faint",
         "full", "minimum", "gaps", "normal", "zero", "zero", "step")


class Kernel(unittest.TestCase):
    def test_same_video_as_the_reference(self):
        for seed in range(4):
            reference = Reference(seed)
            ours, rng = Fast(reference), random.Random(seed + 1000)
            for n, name in enumerate(KINDS):
                iq = signal(rng, name)
                self.assertEqual(ours.chunk(iq), reference.chunk(iq)[0], (seed, n, name))

    def test_same_video_for_noise_of_any_strength(self):
        reference = Reference(9)
        ours, rng = Fast(reference), random.Random(9)
        for n in range(48):
            top = rng.choice((1, 3, 30, 500, 8000, 32767))
            iq = struct.pack("<512h", *(rng.randint(-top, top) for _ in range(512)))
            self.assertEqual(ours.chunk(iq), reference.chunk(iq)[0], (n, top))

    def test_packets(self):
        self.assertLess(count(Fast.code)["packets"], 1720)

    def test_no_distance_is_shorter_than_on_silicon(self):
        for key, value in shortest(Fast.code).items():
            slow = key[0] == "reuse" and key[2] not in ("load", "logic")
            if value < FAR and not slow:
                self.assertGreaterEqual(value, proven().get(key, FAR), key)

    def test_uses_only_known_instruction_forms(self):
        def form(raw):
            if raw[0] == 0xc7:
                write, _, width, _ = transfer(raw)
                return write, width
            # Bit 2 of a complex multiply belongs to its first register.
            return raw[0], raw[1] & (0xf8 if raw[0] == 0xd6 else 0xfc), len(raw)

        def forms(image):
            return {form(r) for _, r in packets(image) if r != NOP}
        self.assertLessEqual(forms(Fast.code), forms(images()["scheduled"]) | forms(dual.build(True)[0]))

    def test_only_nops_run_after_the_loop_endpoint(self):
        chunks = list(packets(Fast.code))
        at, head = next((pos, raw) for pos, raw in chunks if raw[0] == 0xd8)
        end = at + 2*((int.from_bytes(head[:4], "big") >> 7) & 0x1fff)
        self.assertEqual([raw for pos, raw in chunks if pos >= end][:3], [NOP]*3)


if __name__ == "__main__":
    unittest.main()
