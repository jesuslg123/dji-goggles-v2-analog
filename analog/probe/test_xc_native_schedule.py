# SPDX-License-Identifier: GPL-2.0-only
"""Checks that scheduled XC4500 packets preserve instructions and loop layout."""
import unittest

from xc_native_join import audit, code, join
from xc_native_schedule import schedule
from xc_packets import NOP, packets as split_packets


class Scheduled(unittest.TestCase):
    def test_structure_and_size(self):
        for plain in (False, True):
            packets, table = join(plain)
            safe = code(packets)
            out, stats = schedule(safe)
            self.assertEqual(stats["safe_bytes"], len(safe))
            self.assertEqual(stats["scheduled_bytes"], len(out))
            self.assertLess(len(out), len(safe) // 2)
            self.assertGreater(stats["nops"], 0)
            before = [raw for _, raw in split_packets(safe) if raw != NOP]
            after = [raw for _, raw in split_packets(out) if raw != NOP]
            self.assertEqual(len(before), len(after))
            for old, new in zip(before, after):
                if old[0] == 0xd8:
                    old_word = int.from_bytes(old[:4], "big")
                    new_word = int.from_bytes(new[:4], "big")
                    self.assertEqual(old_word & 0x7f, new_word & 0x7f)
                    self.assertEqual(old[4:], new[4:])
                else:
                    self.assertEqual(old, new)
            self.assertGreater(audit(out, table), len(packets))

    def test_stable_and_rejects_bad_endpoint(self):
        packets, _ = join()
        safe = code(packets)
        out, _ = schedule(safe)
        again, _ = schedule(out)
        self.assertEqual(again, out)
        # The loop endpoint must stay a NOP.
        bad = bytearray(out)
        header = next(pos for pos, raw in split_packets(bad) if raw[0] == 0xd8)
        word = int.from_bytes(bad[header:header + 4], "big")
        end = header + 2*((word >> 7) & 0x1fff)
        bad[end] = 0x3c
        bad[end + 1] = 0x1f
        with self.assertRaises(ValueError):
            schedule(bytes(bad))


if __name__ == "__main__":
    unittest.main()
