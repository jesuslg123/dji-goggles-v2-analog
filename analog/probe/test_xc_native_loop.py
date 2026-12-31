# SPDX-License-Identifier: GPL-2.0-only
"""Bounds and transfer order of the candidate offline loop bodies."""
import unittest

from xc_native_loop import chunk, model
from xc_packets import packets as split_packets


class Loop(unittest.TestCase):
    def test_variants(self):
        for plain in (False, True):
            packets, table = chunk(plain)
            data = b"".join(raw for raw, _ in packets)
            self.assertIn("XC_BUFFERED_GROUPS 8U", model(data, table, plain))
            self.assertEqual(data[3] & 127, 7)
            bad = bytearray(data)
            bad[3] ^= 1
            with self.assertRaisesRegex(ValueError, "passes"):
                model(bytes(bad), table, plain)
            for i in (0, 3, 5, 6, len(data)-1):
                bad = bytearray(data)
                bad[i] ^= 1
                with self.assertRaises(ValueError):
                    model(bytes(bad), table, plain)

    def test_unrolled(self):
        for plain in (False, True):
            packets, table = chunk(plain, unrolled=True)
            data = b"".join(raw for raw, _ in packets)
            loop, _ = chunk(plain)
            compact = b"".join(raw for raw, _ in loop)
            self.assertEqual(model(data, table, plain, unrolled=True), model(compact, table, plain))
            with self.assertRaises(ValueError):
                model(data[:-1], table, plain, unrolled=True)

    def test_addresses(self):
        for plain in (False, True):
            packets, table = chunk(plain)
            cursor = [0, 0, 0]
            seen = [[], [], []]
            for raw, _ in packets[1:-1] * 8:
                for _, raw in split_packets(raw):
                    if raw[0] != 0xc7:
                        continue
                    base = (int.from_bytes(raw[:4], "big") >> 3) & 7
                    if base > 2:
                        continue
                    seen[base].append(cursor[base])
                    delta = ((int.from_bytes(raw[4:], "big") % 1024)*64
                             + (32 if raw[1] & 4 else 0))
                    cursor[base] += delta if delta < 32768 else delta-65536
            self.assertEqual(seen[0], list(range(0, 1024, 32)))
            self.assertEqual(seen[1], (list(range(0, len(table), 32)) + [0, 1632]) * 8)
            self.assertEqual(seen[2], list(range(0, 512, 32)))
            self.assertEqual(cursor, [1024, 0, 512])


if __name__ == "__main__":
    unittest.main()
