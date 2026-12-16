# SPDX-License-Identifier: GPL-2.0-only
"""Check leaf boundaries for both selector schedules and three loop forms."""
import unittest
from xc_native_call import code, leaf, replay


class Call(unittest.TestCase):
    def test_state_and_return(self):
        for plain in (False, True):
            for extra, explicit in [(False, False), (True, False), (False, True)]:
                flags = plain, extra, explicit
                packets, table = leaf(*flags)
                data = code(packets)
                self.assertEqual(data[:18].hex(), "c74440183800c74d40183800c74dc0183800")
                self.assertEqual(data[-2:].hex(), "3c1f")
                self.assertEqual(data[-20:-14].hex(), "c7acc0203800")
                self.assertEqual(data[-8:-2].hex(), "c7ad40203800")
                self.assertIn("xc_finish", replay(data, table, *flags))
                for bad in [data[6:], data[:-2], data[:-26]+data[-2:]]:
                    with self.assertRaises(ValueError):
                        replay(bad, table, *flags)


if __name__ == "__main__":
    unittest.main()
