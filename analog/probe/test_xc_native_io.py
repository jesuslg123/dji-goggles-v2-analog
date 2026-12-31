# SPDX-License-Identifier: GPL-2.0-only
"""Offline checks for the two XC4500 group transfer schedules."""
import unittest

from xc_native_io import assemble, load, replay, store


class Transfers(unittest.TestCase):
    def test_listing(self):
        for args, code in [((0, 1, 32), "c744c0003800"), ((0, 2, 32), "c74540003800"),
                           ((1, 8, 32), "c75440083800"), ((1, 9, 32), "c754c0083800"),
                           ((1, 8, -224), "c75440083bfc"), ((1, 8, -512), "c75040083bf8")]:
            self.assertEqual(load(*args)[0].hex(), code)
        self.assertEqual(store(4)[0].hex(), "c7acc0103800")
        self.assertEqual(store(8)[0].hex(), "c7ad40103800")

    def test_group(self):
        for plain, rows in [(False, 8), (True, 17)]:
            packets, pool = assemble(plain)
            code = b"".join(raw for raw, _ in packets)
            self.assertEqual(len(pool), rows*32)
            self.assertEqual(sum(name.startswith("LS0.vlddw") for _, name in packets), rows+4)
            self.assertEqual(sum(name.startswith("LS0.vstdw") for _, name in packets), 2)
            self.assertIn("xc_group", replay(code, pool, plain))
            for bad, table in [(code[:-1], pool), (code, pool[32:]), (code, pool[::-1]),
                               (code[:4]+b"\x38\x01"+code[6:], pool)]:
                with self.assertRaises(ValueError):
                    replay(bad, table, plain)


if __name__ == "__main__":
    unittest.main()
