# SPDX-License-Identifier: GPL-2.0-only
"""The two-ring kernel against the one-ring reference, packet by packet."""
import random
import struct
import unittest

import xc_native_sum as two
from test_xc_native_dual import GUARD, Reference, signal
from xc_budget import count
from xc_native_dual import STATE, STATE_SIZE, WORK_SIZE, state_in
from xc_native_reorder import _inputs, _outputs
from xc_native_schedule import describe
from xc_native_short import FAR, proven, shortest
from xc_packets import NOP, flow, packets
from xc_simulate import run

ZERO = bytes(1024)


def turned(iq, scale, quarter):
    """IQ times a real number and a number of quarter turns: exact in integers."""
    out = []
    for i, q in struct.iter_unpack("<2h", iq):
        for _ in range(quarter):
            i, q = -q, i
        out += [i*scale, q*scale]
    return struct.pack("<512h", *out)


def ordered(state):
    """This kernel keeps its history in the order in which it uses it."""
    words = struct.unpack("<128I", state)
    out = list(words)
    for row, order in (STATE["iq"], (7, 4, 5, 6, 0, 1, 2, 3)), (STATE["pair"], (6, 7, 0, 1, 2, 3, 4, 5)):
        for unit in 0, 8:
            at = row//4 + unit
            out[at:at+8] = [words[at+k] for k in order]
    return struct.pack("<128I", *out)


class Sum:
    """Keeps the state between chunks, and checks that nothing else is written."""
    code, table, first = two.build()

    def __init__(self, reference, second=bytes(64)):
        h, s = reference.history, reference.state
        self.state = ordered(state_in(h[0], h[1], s[0], s[1], s[2][0], s[3][0], s[4][0]))
        self.last = second
        sizes = (1024, len(self.table), WORK_SIZE, 64, STATE_SIZE, two.SECOND_SIZE)
        names = ("iq", "table", "state", "packed", "second", "work")
        size = dict(zip(("iq", "table", "work", "packed", "state", "second"), sizes))
        self.at, self.size, cursor = {}, size, 0
        for name in names:
            self.at[name], cursor = cursor, cursor + size[name] + len(GUARD)
        self.at["rows"], self.size["rows"] = self.at["work"] + two.ROWS_2, 1024
        self.length = self.at["rows"] + 1024 + len(GUARD)
        order = ("iq", "table", "work", "work", "packed", "state", "state", "second")
        self.pointers = tuple(self.at[n] + o for n, o in zip(order, self.first))

    def chunk(self, iq, iq_2):
        memory = bytearray(b"\x55"*self.length)
        for name, raw in (("iq", iq), ("table", self.table), ("state", self.state),
                          ("second", self.last + iq_2)):
            memory[self.at[name]:self.at[name]+len(raw)] = raw
        after = run(self.code, memory, layout=self.pointers)
        part = lambda n: after[self.at[n]:self.at[n]+self.size[n]]
        for name in self.at:
            end = self.at[name] + self.size[name]
            assert after[end:end+len(GUARD)] == GUARD, f"wrote past {name}"
        assert (part("iq"), part("table")) == (iq, self.table), "input changed"
        self.state, self.last = part("state"), part("second")[:64]
        return part("packed")


KINDS = ("normal", "gaps", "step", "zero", "normal", "faint", "full", "minimum", "gaps", "normal", "zero", "step")


class Kernel(unittest.TestCase):
    def test_one_ring_alone(self):
        """With silence in the other ring it is exactly the kernel that runs today, also for full scale."""
        for swap in False, True:
            reference = Reference(3)
            if swap:        # the history belongs to the ring that has the signal
                ours = Sum(reference)
                state = bytearray(ours.state)
                at = STATE["iq"]
                ours.last, state[at:at+64] = bytes(state[at:at+64]), bytes(64)
                ours.state = bytes(state)
            else:
                ours = Sum(reference)
            rng = random.Random(4)
            for n, name in enumerate(KINDS):
                iq = signal(rng, name)
                got = ours.chunk(ZERO, iq) if swap else ours.chunk(iq, ZERO)
                self.assertEqual(got, reference.chunk(iq)[0], (swap, n, name))

    def test_powers_add_whatever_the_phase(self):
        """3 and 4 times a signal, turned differently, are the same as 5 times it: 9 + 16 = 25."""
        for one, other, turns in ((3, 4, (0, 1)), (4, 3, (2, 1)), (3, 4, (3, 0))):
            rng = random.Random(turns[0])
            ours = reference = None
            for n in range(8):
                base = bytearray(struct.pack("<512h", *(16*rng.randint(-60, 60) for _ in range(512))))
                if n == 4:
                    base[200:600] = bytes(400)
                if reference is None:       # start from silence: both know the same past
                    reference = Reference(1)
                    reference.history = [[0]*8, [0]*8]
                    ours = Sum(reference)
                want = reference.chunk(turned(base, 5, 0))[0]
                got = ours.chunk(turned(base, one, turns[0]), turned(base, other, turns[1]))
                self.assertEqual(got, want, (one, turns, n))

    def test_full_scale_does_not_overflow(self):
        """The largest rings, both turning by the same small angle: the video is that angle."""
        import math
        reference = Reference(1)
        reference.history = [[0]*8, [0]*8]
        ours = Sum(reference)
        for chunk in range(4):
            rings = []
            for phase in 0.3, 2.0:
                angle = lambda k: phase + 0.05*(k + 256*chunk)
                rings.append(struct.pack("<512h", *(round(32000*f(angle(k))) for k in range(256) for f in (math.cos, math.sin))))
            out = ours.chunk(*rings)
        got = set(struct.unpack("<64b", out))
        want = 0.1/math.pi*64       # two raw samples per product, 64 is half a turn
        self.assertTrue(all(abs(x - want) <= 1 for x in got), (got, want))

    def test_packets(self):
        # 2,280 with today's kernel for one ring. xc_live_stub.py says what fits.
        self.assertLess(count(Sum.code)["packets"], 2080)

    def test_no_distance_is_shorter_than_on_silicon(self):
        for key, value in shortest(Sum.code).items():
            slow = key[0] == "reuse" and key[2] not in ("load", "logic")
            if value < FAR and not slow:
                self.assertGreaterEqual(value, proven().get(key, FAR), key)

    def test_only_nops_run_after_the_loop_endpoint(self):
        chunks = list(packets(Sum.code))
        at, head = next((pos, raw) for pos, raw in chunks if raw[0] == 0xd8)
        end = at + 2*((int.from_bytes(head[:4], "big") >> 7) & 0x1fff)
        self.assertEqual([raw for pos, raw in chunks if pos >= end][:3], [NOP]*3)


if __name__ == "__main__":
    unittest.main()
