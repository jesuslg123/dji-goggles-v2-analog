# SPDX-License-Identifier: GPL-2.0-only
"""Check word routing independently, then exercise the complete host discriminator."""
import itertools
import os
from pathlib import Path
import random
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

from xc_shuffle import generate, plan, routing
from xc_observe import NAMES


class Shuffle(unittest.TestCase):
    def test_selectors(self):
        rng = random.Random(4500)
        source = [f"{part}{j}" for part in ("re", "im") for j in range(8)]
        for _ in range(1024):
            layout = rng.sample(NAMES, 16)
            a, b, even, odd = routing(layout)
            self.assertEqual([source[j] for j in a+b], layout)
            for parity, mask in enumerate((even, odd)):
                expected = [f"{part}{j}" for j in range(parity, 8, 2)
                            for part in ("re", "im")]
                self.assertEqual([layout[j] for j in mask], expected)
        with self.assertRaises(ValueError):
            routing(NAMES[:-1] + ["re0"])

    def test_all_pair_orders(self):
        for perm in itertools.permutations(range(8)):
            layout = [f"{part}{j}" for j in perm for part in ("re", "im")]
            times, lag, (_, _, even, odd) = plan(layout)
            self.assertEqual([times[j] for j in perm], [0, 2, 4, 6, 1, 3, 5, 7])
            self.assertEqual(even + odd, list(range(16)))
            for t, src in zip(times, lag):
                self.assertEqual(src, 0 if t == 0 else 8 + times.index(t-1))

    def test_discriminator(self):
        root = Path(__file__).resolve().parents[1]
        cc = shlex.split(os.environ.get("CC", "cc"))
        flags = ["-std=c99", "-O2", "-Iinclude", "-Ikmod", "-DFM_DECIM=4U",
                 "-DIQ_RING_DECIM=1U", "-DFM_PORTABLE_C"]
        layouts = [NAMES, NAMES[::2]+NAMES[1::2],
                   [f"{part}{j}" for j in reversed(range(8)) for part in ("re", "im")],
                   [f"{part}{j}" for parity in (0, 1) for j in range(parity, 8, 2)
                    for part in ("re", "im")], random.Random(4500).sample(NAMES, 16)]
        with TemporaryDirectory() as tmp:
            work = Path(tmp)
            for layout in layouts:
                with self.subTest(layout=layout):
                    (work / "xc4500_iq.h").write_text(generate(layout))
                    subprocess.run(cc + flags + ["-I", tmp, "-DFM_XC_MODEL",
                                   "-Dfm_neon_demod=xc_demod", "-c", "kmod/analog_neon.c",
                                   "-o", work / "model.o"], cwd=root, check=True)
                    subprocess.run(cc + flags + ["test/test_xc4500.c", "kmod/analog_neon.c",
                                   work / "model.o", "-o", work / "compare"], cwd=root, check=True)
                    subprocess.run([work / "compare"], check=True)


if __name__ == "__main__":
    unittest.main()
