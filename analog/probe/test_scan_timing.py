# SPDX-License-Identifier: GPL-2.0-only
import unittest

from scan_timing import report


def window(stamp):
    return (f"[  {stamp}] c0 analog_fm: 30s pub=24209 fill=6818 sq_ms=620 missed=1022 "
            "discont=2139 | edge ms <.8:0 .8-1.2:20410 1.2-1.8:631 1.8-2.5:8 2.5-5:1945 >5:193 |")


def keeper(mode, seconds, count, mean):
    return (f"scan_keeper {mode}: {seconds} s, refreshes={count} (run mean {mean} ms max 1557 ms), "
            "polls=1398 stopped>=20ms=0 (0.0%) >=60ms=0")


class TimingTest(unittest.TestCase):
    def test_runs_are_independent(self):
        rows = list(report([keeper("200", 95, 70, 1151), window(10), window(40.000152),
                            keeper("idle:60", 4, 0, 0), window(70)]))
        self.assertIn("~1351ms", rows[0])
        self.assertIn("regular=88.02%", rows[2])
        self.assertIn("stream=31027ms delta=+1026.8ms delta_minus_second=+4.8ms", rows[2])
        self.assertIn("mean+cooldown=n/a", rows[3])
        self.assertIn("delta=n/a", rows[4])

    def test_missing_window(self):
        self.assertIn("delta=n/a", list(report([window(10), window(70)]))[1])

    def test_bad_counter(self):
        with self.assertRaises(ValueError):
            list(report([window(1).replace("missed=1022", "missed=99999")]))


if __name__ == "__main__":
    unittest.main()
