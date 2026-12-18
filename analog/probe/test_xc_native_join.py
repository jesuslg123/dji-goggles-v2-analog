# SPDX-License-Identifier: GPL-2.0-only
"""Cursor and single-return checks for the combined offline fragment."""
import unittest
from xc_native_join import audit, code, join, leaf, split_replay


class Joined(unittest.TestCase):
    def test_schedules(self):
        for plain in (False, True):
            for extra in (False, True):
                packets, pool = join(plain, extra)
                self.assertEqual([name for _, name in packets if name.startswith("SQ.ret")],
                                 ["SQ.ret"])
                data = code(packets)
                _, _, count = split_replay(data, pool, plain, extra)
                self.assertGreater(count, len(packets))
                with self.assertRaises(ValueError):
                    audit(data, pool, not extra)
                with self.assertRaises(ValueError):
                    audit(data[:-2], pool, extra)
                with self.assertRaises(ValueError):
                    split_replay(data, pool[::-1], plain, extra)

    def test_broken_bridge(self):
        packets, pool = join()
        data = bytearray(code(packets))
        front, _ = leaf(plain=True)
        pos = len(code(front[:-1]))
        data[pos+5] ^= 1
        with self.assertRaises(ValueError):
            audit(data, pool)
        data = bytearray(code(packets))
        # Change the first intermediate read back to the exhausted IQ cursor.
        for raw, name in packets[len(front):]:
            if "(r3)" in name:
                break
        offset = data.index(raw, len(code(front)))
        data[offset+3] &= ~24
        with self.assertRaises(ValueError):
            audit(data, pool)


if __name__ == "__main__":
    unittest.main()
