# SPDX-License-Identifier: GPL-2.0-only
"""Standalone kernel checks. No target firmware, SDK or hardware required."""
from pathlib import Path
import os
import random
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

from xc_pipeline import generate, program, NAMES, ROOT


class Pipeline(unittest.TestCase):
    def test_histories_and_held_output(self):
        rng = random.Random(4500)
        for layout in [NAMES, NAMES[::2]+NAMES[1::2]] + [
                rng.sample(NAMES, 16) for _ in range(128)]:
            seq = list(program(layout))
            # The first FIR result must survive until the first bridge read.
            second = next(i for i, s in enumerate(seq) if s.op == "input" and s.value == 16)
            self.assertEqual(seq[second-1].outputs, (5,))
            end = next(i for i in range(second, len(seq)) if 5 in seq[i].inputs)
            self.assertFalse(any(5 in s.outputs for s in seq[second:end]))
            self.assertEqual(sum(6 in s.outputs for s in seq), 2)
            self.assertEqual(sum(7 in s.outputs for s in seq), 2)
            self.assertEqual(sum(s.op == "magnitude" for s in seq), 1)
            self.assertEqual(seq[-1].outputs, (1,))

    def test_standalone(self):
        cc = shlex.split(os.environ.get("CC", "cc")) + ["-std=c99", "-O2"]
        for layout in (NAMES, NAMES[::2]+NAMES[1::2],
                       random.Random(4500).sample(NAMES, 16)):
            with self.subTest(layout=layout), TemporaryDirectory() as tmp:
                work = Path(tmp)
                src = work / "standalone.c"
                src.write_text(generate(layout))
                subprocess.run(cc + ["-DXC_SELFTEST", src, "-o", work / "selftest"],
                               cwd=work, check=True)
                subprocess.run([work / "selftest"], check=True)
                subprocess.run(cc + ["-Iinclude", "-Ikmod", "-DFM_DECIM=4U",
                               "-DFM_PORTABLE_C", "-DTEST_XC_PACKED", src,
                               "kmod/analog_neon.c", "test/test_xc4500.c",
                               "-o", work / "compare"], cwd=ROOT, check=True)
                subprocess.run([work / "compare"], check=True)


if __name__ == "__main__":
    unittest.main()
