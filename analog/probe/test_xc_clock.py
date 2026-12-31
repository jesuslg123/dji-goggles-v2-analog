# SPDX-License-Identifier: GPL-2.0-only
import unittest

from xc_clock import LOOPS, loop
from xc_native_schedule import _split
from xc_budget import images
from xc_packets import NOP, packets, transfer


class Clock(unittest.TestCase):
    def test_loop_header_matches_the_kernel_that_ran(self):
        kernel = _split(images()["scheduled"])[1]
        for name, (raw, copies, passes) in LOOPS.items():
            code, count = loop(name)
            chunks = dict(packets(code))
            word = int.from_bytes(code[:4], "big")
            ours = word & ~(0x1fff << 7 | 127)
            self.assertEqual(ours, int.from_bytes(kernel[:4], "big") & ~(0x1fff << 7 | 127))
            self.assertEqual(code[4:6], kernel[4:6])
            end = 2*((word >> 7) & 0x1fff)
            self.assertEqual((chunks[end-2], chunks[end]), (NOP, NOP))
            inside = [r for at, r in chunks.items() if 6 <= at <= end]
            self.assertEqual(len(inside)*((word & 127) + 1), count)
            self.assertEqual(inside, [raw]*copies + [NOP]*2)

    def test_never_writes_memory(self):
        for name in LOOPS:
            for _, raw in packets(loop(name)[0]):
                if raw[0] == 0xc7:
                    self.assertEqual(transfer(raw), (False, 0, 32, 0))


if __name__ == "__main__":
    unittest.main()
