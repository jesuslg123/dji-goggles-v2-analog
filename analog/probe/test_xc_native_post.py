# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check decoded postprocessing transfers and lane inputs."""
import struct
import unittest

from xc_native_post import assemble, instructions, schedule


class Post(unittest.TestCase):
    def test_schedule(self):
        packets, table = assemble()
        data = b"".join(raw for raw, _ in packets)
        rows = list(instructions(data, table))
        seq = [s for s in schedule() if s.op != "vmovi"]
        self.assertEqual(len(rows), len(seq))
        self.assertEqual(len(table), 34*32)
        live = set()
        for step, (op, d, a, b) in zip(seq, rows):
            self.assertTrue(set(step.inputs) <= live)
            self.assertFalse(set(step.inputs) & set(step.outputs))
            live.update(step.outputs)
            if step.op == "literal":
                self.assertEqual((op, d, a), ("read", step.outputs[0], 1))
                self.assertEqual(struct.unpack_from("<8I", table, b), step.value)
            elif step.op == "write":
                self.assertEqual((op, d, a), ("write", step.inputs[0], step.value))
            elif step.op == "read":
                self.assertEqual((op, d, a), ("read", step.outputs[0], step.value))
            else:
                rhs = step.value if step.op == "vshift" else step.inputs[1]
                self.assertEqual((op, d, a, b), (step.op, step.outputs[0], step.inputs[0], rhs))
        for bad, pool in [(data[:-2], table), (data, table[::-1]), (data, table[32:])]:
            with self.assertRaises(ValueError):
                list(instructions(bad, pool))


if __name__ == "__main__":
    unittest.main()
