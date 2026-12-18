# SPDX-License-Identifier: GPL-2.0-only
"""Black-box checks of the offline path. The host binary has no live mode."""
from pathlib import Path
import subprocess
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[1] / "build" / "scan_cadence"


def replay(text):
    with tempfile.NamedTemporaryFile(mode="w") as log:
        log.write(text)
        log.flush()
        return subprocess.run([TOOL, "--replay", log.name], capture_output=True, text=True)


class CadenceTest(unittest.TestCase):
    def test_warmup_and_cap(self):
        rows = "".join(f"{i * 2000} 800 120 80 0\n" for i in range(5))
        result = replay(rows)
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.splitlines(), [
            "fixed calls=5 mean_cycle_ms=1000.0 cpu_pct=20.00 over_2s=0",
            "adaptive calls=5 mean_cycle_ms=1080.0 cpu_pct=18.52 over_2s=0",
        ])

    def test_slow_call_holds_back_next_four(self):
        times = [800] * 4 + [1900] + [800] * 5
        result = replay("".join(f"{i * 3000} {t} 100 50 0\n" for i, t in enumerate(times)))
        self.assertIn("adaptive calls=10 mean_cycle_ms=1190.0", result.stdout)
        self.assertEqual(result.stdout.count("over_2s=1"), 2)

    def test_fail_closed(self):
        for text in ("", "incomplete", "1 100 5 5 256\n", "1 nan 0 0 0\n",
                     "2 10 1 1 0\n1 10 1 1 0\n"):
            self.assertNotEqual(replay(text).returncode, 0)
        result = subprocess.run([TOOL, "--live", "fixed", "/bin/false", "R1", "1", "1"],
                                capture_output=True)
        self.assertEqual(result.returncode, 2)


if __name__ == "__main__":
    unittest.main()
