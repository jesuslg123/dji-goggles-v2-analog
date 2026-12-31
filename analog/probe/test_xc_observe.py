# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the worksheet using synthetic data, without a DSP or simulator."""
import unittest

from xc_observe import classify, worksheet


def unpack(hexword):
    word = int(hexword, 16)
    def signed(n):
        return ((n + 32768) % 65536) - 32768
    return complex(signed(word), signed(word >> 16))


def synthetic(mode="wrap32", reverse=False, acc=False):
    sheet = worksheet()
    for row in sheet["cases"]:
        pairs = [unpack(x)*unpack(y).conjugate() for x, y in zip(row["vi10"], row["vi11"])]
        for reg, components in (("vi8", [z.real for z in pairs]),
                                ("vi9", [(-z.imag if reverse else z.imag) for z in pairs])):
            out = []
            for v, initial in zip(reversed(components), row[reg+"_before"]):
                v = int(v)
                if mode == "sat32":
                    v = min(v, 2147483647)
                if mode == "high16":
                    v //= 65536
                if acc:
                    v += int(initial, 16)
                out.append(f"{v % 2**32:08X}")
            row[reg+"_after"] = out
    return sheet


class Observe(unittest.TestCase):
    def test_sign_layout_width_and_accumulation(self):
        layout = [f"{part}{j}" for part in ("re", "im") for j in reversed(range(8))]
        for mode in ("wrap32", "sat32", "high16"):
            for reverse in (True, False):
                for acc in (True, False):
                    self.assertEqual(classify(synthetic(mode, reverse, acc)),
                                     [(mode, -1 if reverse else 1, acc, layout)])

    def test_bad_capture(self):
        data = synthetic()
        data["cases"][3]["vi8_after"][0] = "deadbeef"
        self.assertEqual(classify(data), [])
        data = synthetic()
        for row in data["cases"]:
            row["vi9_after"] = row["vi8_after"]
        self.assertEqual(classify(data), [])

    def test_incomplete_or_modified_request(self):
        with self.assertRaises(ValueError):
            classify(worksheet())
        for key in ("vi10", "vi9_before", "vi8_after"):
            data = synthetic()
            data["cases"][0][key][0] = "-1"
            with self.assertRaises(ValueError):
                classify(data)


if __name__ == "__main__":
    unittest.main()
