# SPDX-License-Identifier: GPL-2.0-only
from array import array
import unittest

from fm_repeats import GAP, MS, SEED, repeats


class RepeatTest(unittest.TestCase):
    def test_unaligned_minimum_at_end(self):
        lag = 3 * MS
        data = array("h", [GAP]) * (lag + 17 + 2 * SEED)
        pattern = array("h", range(2 * SEED))
        data[17:17 + len(pattern)] = pattern
        data[lag + 17:] = pattern
        self.assertEqual(list(repeats(data, lag)), [(17, 17 + len(pattern))])
        data[lag + 17 + SEED] = GAP
        self.assertEqual(list(repeats(data, lag)), [])

    def test_no_constant_runs(self):
        for value in (0, GAP):
            self.assertEqual(list(repeats(array("h", [value]) * (4 * MS), MS)), [])

    def test_count_once(self):
        data = array("h", range(MS)) * 2
        self.assertEqual(list(repeats(data, MS)), [(0, MS)])


if __name__ == "__main__":
    unittest.main()
