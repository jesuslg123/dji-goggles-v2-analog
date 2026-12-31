# SPDX-License-Identifier: GPL-2.0-only
"""Host-only checks of proposed arithmetic, including Watch /4 boundaries."""
import itertools
import random
import unittest

from xc_filter_ops import AVERAGE, FIR, cases, packet
from xc_vectors import vectors


def signed(v, width):
    sign = 1 << (width - 1)
    return ((v + sign) % (2 * sign)) - sign


def evaluate(graph, inputs, count, width):
    regs = dict(enumerate(inputs, 1))
    for op, a, b, d in graph:
        left = regs[a]
        if len(left) * width != 256:
            raise ValueError("incomplete register")
        if op == "vand":
            values = [x & y for x, y in zip(left, regs[b])]
        elif op == "vxor":
            values = [x ^ y for x, y in zip(left, regs[b])]
        elif op == ("vshiftw" if width == 16 else "vshift"):
            values = [x >> -count for x in left]
        elif op == f"vadd{width}":
            values = [x+y for x, y in zip(left, regs[b])]
        else:
            raise ValueError(op)
        regs[d] = [signed(v, width) for v in values]
    return regs[graph[-1][-1]]


class Filter(unittest.TestCase):
    def test_packets(self):
        forms = list(cases())
        self.assertEqual(len(forms), 10656)
        self.assertEqual(len(set(raw for raw, _ in forms)), len(forms))
        self.assertEqual(packet("vadd32", 11, 10, 9)[0].hex(), "ffe4137e3808")
        for op in AVERAGE + FIR:
            self.assertIn(packet(*op), forms)
        for args in [("vshift", 2, 1, 3), ("vand", 1, None, 2),
                     ("vadd16", 1, 2, 12), ("vshiftw", -1, None, 2)]:
            with self.assertRaises(ValueError):
                packet(*args)

    def test_average(self):
        rng = random.Random(4500)
        edges = [-32768, -32767, -256, -1, 0, 1, 32766, 32767]
        pairs = list(itertools.product(edges, repeat=2))
        pairs.extend((rng.randrange(-32768, 32768), rng.randrange(-32768, 32768))
                     for _ in range(65536))
        for j in range(0, len(pairs), 16):
            chunk = pairs[j:j+16]
            self.assertEqual(evaluate(AVERAGE, zip(*chunk), -1, 16),
                             [(x+y)//2 for x, y in chunk])

    def test_stream(self):
        prev = (3, -5)
        # Keep the unshifted last product here. The C reference stores it shifted.
        carry = [0, 0]
        for raw, expected in vectors():
            inputs = [[v for w in raw[k::2] for v in (signed(w, 16), signed(w>>16, 16))]
                      for k in (0, 1)]
            avg = evaluate(AVERAGE, inputs, -1, 16)
            even, odd = [], []
            for j in range(8):
                i, q = avg[2*j:2*j+2]
                a, b = prev
                dest = odd if j % 2 else even
                dest.extend([signed(i*a + q*b, 32), signed(q*a - i*b, 32)])
                prev = i, q
            output = evaluate(FIR, [carry + odd[:-2], even, odd], -3, 32)
            carry = odd[-2:]
            self.assertEqual(output + [v >> 3 for v in carry], expected)


if __name__ == "__main__":
    unittest.main()
