# SPDX-License-Identifier: GPL-2.0-only
"""Checks that reordered XC4500 images compute and store the same values."""
import unittest

from xc_budget import count, images, model
from xc_native_join import audit, code, join
from xc_native_reorder import reorder, trace
from xc_native_schedule import schedule
from xc_packets import NOP, packets as split_packets, transfer


class Reordered(unittest.TestCase):
    def test_same_stores_and_cursors(self):
        for plain in (True, False):
            packets, table = join(plain)
            safe = code(packets)
            scheduled, _ = schedule(safe)
            moved = reorder(safe)
            stores, cursors, slow = trace(safe)
            self.assertEqual(trace(scheduled)[:2], (stores, cursors))
            self.assertEqual(trace(moved)[:2], (stores, cursors))
            self.assertEqual(moved, reorder(scheduled))
            self.assertLess(trace(moved)[2], 0.85*trace(scheduled)[2])
            self.assertLess(trace(moved)[2], slow)
            audit(moved, table)

    def test_same_instructions(self):
        def work(data):
            out = []
            for _, raw in split_packets(data):
                if raw == NOP or raw[0] == 0xd8:
                    continue
                if raw[0] == 0xc7 and transfer(raw)[:2] == (False, 1):
                    word = int.from_bytes(raw[:4], "big") & ~(1 << 18)
                    raw = word.to_bytes(4, "big")   # stride may change
                out.append(raw)
            return sorted(out)
        safe = code(join(True)[0])
        self.assertEqual(work(safe), work(reorder(safe)))

    def test_trace_rejects_every_missing_nop(self):
        # Nearly every remaining NOP separates a producer from its consumer,
        # so removing one must raise or change a stored value.
        moved = reorder(code(join(True)[0]))
        reference = trace(moved)[:2]
        header = next(p for p, raw in split_packets(moved) if raw[0] == 0xd8)
        end = header + 2*((int.from_bytes(moved[header:header+4], "big") >> 7) & 8191)
        nops = [p for p, raw in split_packets(moved) if raw == NOP and p > end + 2]
        caught = 0
        for p in nops:
            try:
                caught += trace(moved[:p] + moved[p+2:])[:2] != reference
            except ValueError:
                caught += 1
        self.assertGreater(caught, len(nops)*0.9)

    def test_trace_sees_changed_work(self):
        moved = reorder(code(join(True)[0]))
        reference = trace(moved)[:2]
        ops = [(p, raw) for p, raw in split_packets(moved)
               if raw[:2] in (b"\xbf\xe4", b"\xbf\xe5", b"\xbf\xe6")]
        for p, raw in ops[::25]:
            other = b"\xbf\xe5" if raw[:2] == b"\xbf\xe6" else b"\xbf\xe6"
            changed = moved[:p] + other + moved[p+2:]
            try:
                self.assertNotEqual(trace(changed)[:2], reference)
            except ValueError:
                pass    # the new operation can also break a latency

    def test_budget(self):
        counts = {name: count(data) for name, data in images().items()}
        for name, data in images().items():
            self.assertEqual(counts[name]["packets"], trace(data)[2])
        old, new = counts["scheduled"], counts["reordered"]
        for key in ("loads", "table", "stores"):
            self.assertEqual(old[key], new[key])
        self.assertEqual((old["loads"], old["table"], old["stores"]), (64, 315, 47))
        self.assertLess(new["bytes"], old["bytes"])
        local = model(new, 1.0)
        self.assertAlmostEqual(local, new["packets"]/1000)
        self.assertAlmostEqual(model(new, 1.0, 100) - local, 37.9)
        self.assertAlmostEqual(model(new, 1.0, 0, 38, cached=False) - local,
                               new["uncached_lines"]*0.038)


if __name__ == "__main__":
    unittest.main()
