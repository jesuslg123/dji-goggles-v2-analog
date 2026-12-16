# SPDX-License-Identifier: GPL-2.0-only
import math
import unittest
from array import array

from fm_rate import BLOCK, GAP, classify, masked, measure


def signal(scale, tone):
    line = array('h', [0]) * (488 * scale)
    for i in range(36 * scale):
        line[i] = -3000
    if tone:
        for i in range(41 * scale, 60 * scale):
            line[i] = round(1000 * math.cos(2 * math.pi * 3579545 * i / (7680000 * tone)))
    return (line * 16)[:BLOCK]


class RateTest(unittest.TestCase):
    def test_require_both_line_and_burst(self):
        for rate in (1, 2):
            for tone in (0, 1, 2):
                block = signal(rate, tone)
                self.assertEqual(classify(measure(block)), rate if tone == rate else 0)

    def test_no_evidence(self):
        for level in (GAP, 0):
            self.assertEqual(classify(measure([level] * BLOCK)), 0)

    def test_hold_until_nominal(self):
        src = array('h', [7]) * (4 * BLOCK + 5)
        out = masked(src, [0, 2, 0, 1])
        self.assertEqual(out[:BLOCK], src[:BLOCK])
        self.assertEqual(out[BLOCK:3*BLOCK], array('h', [GAP]) * (2 * BLOCK))
        self.assertEqual(out[3*BLOCK:], src[3*BLOCK:])
        self.assertEqual(masked(src, [1, 1, 1, 2])[-1], GAP)
        self.assertEqual(src.count(GAP), 0)


if __name__ == '__main__':
    unittest.main()
