# SPDX-License-Identifier: GPL-2.0-only
"""Regression checks for the XC4500 logical arithmetic forms, no TRACE32 required."""
import unittest
from xc_products import cases, check_listing, packet


class Products(unittest.TestCase):
    def test_examples(self):
        self.assertEqual(packet(10, 11, 8)[0].hex(), "d6ad0b1838e0")
        self.assertEqual(packet(10, 11, 8, 0)[0].hex(), "d6a50b183860")
        self.assertEqual(packet(10, 11, 0, 2, accumulate=True)[0].hex(), "d6950b0838e8")

    def test_no_aliases(self):
        tests = list(cases())
        self.assertEqual(len(tests), 22464)
        self.assertEqual(len(set(raw for raw, _ in tests)), len(tests))
        self.assertEqual(len(set(text for _, text in tests)), len(tests))

    def test_bounds(self):
        for args in [(12, 0, 0), (0, -1, 0), (True, 1, 0), (0, 1, 12),
                     (0, 1, 3, 3), (0, 1, 2, 12)]:
            with self.assertRaises(ValueError):
                packet(*args)
        for args in [(1, 2, 0), (1, 2, 4, 0), (1, 2, 0, 4), (1, 2, 0, 0)]:
            with self.assertRaises(ValueError):
                packet(*args, accumulate=True)

    def test_listing(self):
        batch = [packet(10, 11, 0, 2, accumulate=True)]
        listing = """ P:00000100 *D6950B0838E8   VA.vmacx{8op,conj} vi10[0],vi11[0],vo0[0],vo2[0]
 P:00000106 *3CA0   SQ.nop"""
        check_listing(batch, listing)
        for old, new in [("vi10", "vi11"), ("38E8", "38E0"), ("106", "108"),
                         ("SQ.nop", ""), ("conj", "const"), ("vo2", "vo1")]:
            with self.assertRaises(ValueError):
                check_listing(batch, listing.replace(old, new))


if __name__ == "__main__":
    unittest.main()
