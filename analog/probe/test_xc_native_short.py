# SPDX-License-Identifier: GPL-2.0-only
import random
import unittest

import xc_native_dual as dual
from test_xc_native_dual import Dual, Reference, signal
from xc_budget import count, images
from xc_native_dual import kind
from xc_native_short import FAR, SEEDS, blocks, build, proven, schedule, shortest
from xc_packets import NOP, flow, packets, transfer
from xc_simulate import run


class Short(Dual):
    build = staticmethod(build)


class Kernel(unittest.TestCase):
    def compare(self, seed, kinds, q14):
        reference = Reference(seed)
        kernel = Short(reference, q14)
        rng = random.Random(seed + 1000)
        for n, name in enumerate(kinds):
            iq = signal(rng, name)
            packed, wide = reference.chunk(iq)
            ours = kernel.chunk(iq)
            self.assertEqual(ours[0], packed, (seed, n, name))
            if q14:
                self.assertEqual(ours[1], wide, (seed, n, name))

    def test_matches_the_proven_kernel_over_a_stream(self):
        kinds = ("normal", "gaps", "step", "zero", "normal", "faint", "faint",
                 "full", "minimum", "gaps", "normal", "zero", "zero", "step")
        for seed in range(2):
            self.compare(seed, kinds, q14=True)
        self.compare(7, kinds, q14=False)

    def test_same_state_as_the_two_unit_kernel(self):
        reference = Reference(3)
        ours, theirs = Short(reference, True), Dual(reference, True)
        rng = random.Random(3)
        for name in ("normal", "gaps", "zero", "step", "faint"):
            iq = signal(rng, name)
            self.assertEqual(ours.chunk(iq), theirs.chunk(iq))
            self.assertEqual(ours.state, theirs.state)

    def test_packet_budget(self):
        # The stock code leaves about 6.5 us, 2,800 packets at 2.32 ns.
        self.assertLess(count(build()[0])["packets"], 2350)
        self.assertLess(count(build(True)[0])["packets"], 2450)

    def test_no_distance_is_shorter_than_on_silicon(self):
        for q14 in (False, True):
            for key, value in shortest(build(q14)[0]).items():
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
        self.assertLessEqual(forms(build(True)[0]),
                             forms(images()["scheduled"]) | forms(dual.build(True)[0]))

    def test_only_nops_run_after_the_loop_endpoint(self):
        chunks = list(packets(build()[0]))
        at, head = next((pos, raw) for pos, raw in chunks if raw[0] == 0xd8)
        end = at + 2*((int.from_bytes(head[:4], "big") >> 7) & 0x1fff)
        self.assertEqual([raw for pos, raw in chunks if pos >= end][:3], [NOP]*3)

    def test_schedule_is_repeatable_and_ends_with_the_history(self):
        front, loop, _ = blocks(False)
        self.assertEqual(set(loop.leave), {6, 7})
        plans = [[(t, op.node.raw) for t, op, _ in schedule(front, SEEDS["front"])] for _ in range(2)]
        self.assertEqual(*plans)


if __name__ == "__main__":
    unittest.main()
