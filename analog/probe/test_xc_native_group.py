# SPDX-License-Identifier: GPL-2.0-only
"""Host checks for segmented Watch /4 arithmetic."""
import unittest

from xc_native_group import bundle, decode, encoded, group, replay


class NativeGroup(unittest.TestCase):
    def test_packet_operands(self):
        control = None
        live = {0, 6, 7}
        packets = []
        for step in group():
            self.assertTrue(set(step.inputs) <= live)
            self.assertNotIn(0, step.outputs)
            self.assertFalse(set(step.inputs) & set(step.outputs))
            live.update(step.outputs)
            packet = encoded(step)
            if packet:
                raw, _ = packet
                self.assertEqual(decode(raw, control), step)
                packets.append(raw)
            if step.op == "vmovi":
                control = step.value
        blocks = bundle()["blocks"]
        self.assertEqual(b"".join(packets), b"".join(bytes.fromhex(b["packets"]) for b in blocks))
        self.assertEqual([x["iq_word"] for b in blocks for x in b["loads"] if "iq_word" in x],
                         [0, 8, 16, 24])

    def test_selector_loads(self):
        for plain, expected in ((True, 17), (False, 8)):
            doc = bundle(plain=plain)
            loads = [x for b in doc["blocks"] for x in b["loads"] if "words" in x]
            self.assertEqual(len(loads), expected)
            if not plain:
                self.assertEqual({x["reg"] for x in loads}, {8})
            self.assertIn("xc_group", replay(doc))

    def test_reject_modified_bundle(self):
        doc = bundle()
        doc["blocks"][0]["loads"][0]["iq_word"] += 8
        with self.assertRaises(ValueError):
            replay(doc)
        doc = bundle()
        doc["blocks"][-1]["packets"] = doc["blocks"][-1]["packets"][:-2]
        with self.assertRaises(ValueError):
            replay(doc)


if __name__ == "__main__":
    unittest.main()
