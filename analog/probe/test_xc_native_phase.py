# SPDX-License-Identifier: GPL-2.0-only
"""Check the phase fragment interface independently of the arithmetic replay."""
import unittest

from xc_native_phase import allocate, unpack
from xc_packets import pad
from xc_phase import encode_phase


class NativePhase(unittest.TestCase):
    def test_contract(self):
        seq, angle, mag = allocate()
        self.assertEqual((angle, mag), (1, 5))
        live = {0, 1, 2}
        control = None
        for step in seq:
            self.assertTrue(set(step.inputs) <= live)
            self.assertFalse(set(step.outputs) & {0, 6, 7, *step.inputs})
            if step.op == "vmovi":
                control = step.value
            if step.op == "vshift":
                self.assertEqual(control, step.value)
            self.assertIsNotNone(encode_phase(step))
            live.update(step.outputs)
        self.assertTrue({angle, mag} <= live)

    def test_integrity(self):
        seq, _, _ = allocate()
        data = b"".join(pad(encode_phase(s)[0]) for s in seq)
        self.assertEqual(len(unpack(data)[0]), len(seq))
        for bad in (data[:-1], data+b"\0", bytes([data[0] ^ 1])+data[1:]):
            with self.assertRaises(ValueError):
                unpack(bad)


if __name__ == "__main__":
    unittest.main()
