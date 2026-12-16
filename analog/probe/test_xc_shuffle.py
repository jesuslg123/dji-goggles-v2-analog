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

from xc_route import cases, lower, permute, plan, routes, routing, trans
from xc_shuffle import generate
from xc_phase import generate as generate_phase, allocate_phase, encode_phase
from xc_schedule import Step, allocate, encode, graph
from xc_route_check import check, worksheet
from xc_observe import NAMES


class Shuffle(unittest.TestCase):
    def test_registers(self):
        rng = random.Random(4500)
        for layout in [NAMES, NAMES[::2]+NAMES[1::2]] + [
                rng.sample(NAMES, 16) for _ in range(1024)]:
            seq = list(allocate(graph(layout)))
            self.assertEqual([s.value for s in seq if s.op == "vmovi"], [-1, -3])
            for s in seq:
                self.assertFalse(set(s.inputs) & set(s.outputs))
                self.assertTrue(all(0 <= reg < 12 for reg in s.inputs + s.outputs))
                self.assertEqual(encode(s) is None, s.op in ("config", "mask"))
            self.assertEqual(seq[-1].outputs, (1,))
        with self.assertRaisesRegex(ValueError, "register conflict"):
            list(allocate([Step("vadd32", ("lo", "hi"), ("result",))]))

    def test_phase_registers(self):
        for ratio in (True, False):
            seq, output = allocate_phase(ratio)
            self.assertEqual(output, 1)
            live = {1, 2}
            for step in seq:
                self.assertFalse(set(step.outputs) & {0, 6, 7, *step.inputs})
                self.assertTrue(set(step.inputs) <= live)
                self.assertTrue(all(0 <= reg < 12 for reg in step.outputs))
                live.update(step.outputs)
                self.assertEqual(encode_phase(step) is None, step.op == "constant")

    def test_packets(self):
        forms = list(cases())
        self.assertEqual(len(forms), 13945)
        self.assertEqual(len(set(raw for raw, _ in forms)), len(forms))
        self.assertEqual(permute(1, 4)[0].hex(), "ef770c0438e0")
        self.assertEqual(trans(8, 0, 5, 7)[0].hex(), "feec4b1f38e0")
        for args in [(8, 2), (1, 8), (1, 12)]:
            with self.assertRaises(ValueError):
                permute(*args)
        with self.assertRaises(ValueError):
            trans(1, 2, 3, 8)

    def test_routes(self):
        selectors = routes(NAMES)
        counts = [len(lower(m)[2]) for m in selectors.values()]
        self.assertEqual(counts, [5, 5, 4, 0, 0, 4])
        for bad in ([0]*7, [16]*8, [-1]*8, [True]*8):
            with self.assertRaises(ValueError):
                lower(bad)
        rng = random.Random(4500)
        for _ in range(1024):
            indices = [rng.randrange(16) for _ in range(8)]
            cfg, mask, _, _ = lower(indices)
            for j, i in enumerate(indices):
                self.assertEqual((cfg >> (8*j)) & 255, 0x10 + 0x22*(i % 8))
                self.assertEqual(mask[j], 0xffffffff if i >= 8 else 0)

    def test_observations(self):
        sheet = worksheet()
        with self.assertRaises(ValueError):
            check(sheet)
        for row in sheet["cases"]:
            config = int("".join(reversed(row["vi8"])), 16)
            data = [int(x, 16) for x in row["vi1"]]
            halves = [(word >> shift) & 65535 for word in data for shift in (0, 16)]
            result = [halves[(config >> (4*j)) & 15] for j in range(16)]
            row["vi3_after"] = [f"{hi:04X}{lo:04X}" for lo, hi in zip(result[::2], result[1::2])]
        self.assertEqual(check(sheet), 8)
        sheet["cases"][1]["vi3_after"][0] = "deadbeef"
        with self.assertRaises(ValueError):
            check(sheet)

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
            for phase in ("reciprocal", "generated"):
                if phase == "generated":
                    (work / "xc_angle.h").write_text(generate_phase())
                for layout in layouts:
                    with self.subTest(phase=phase, layout=layout):
                        (work / "xc4500_iq.h").write_text(generate(layout))
                        subprocess.run(cc + flags + ["-I", tmp, "-Ihal", "-DFM_XC_MODEL", "-DFM_XC_ANGLE",
                                       "-Dfm_neon_demod=xc_demod", "-c", "kmod/analog_neon.c",
                                       "-o", work / "model.o"], cwd=root, check=True)
                        subprocess.run(cc + flags + ["test/test_xc4500.c", "kmod/analog_neon.c",
                                       work / "model.o", "-o", work / "compare"], cwd=root, check=True)
                        subprocess.run([work / "compare"], check=True)


if __name__ == "__main__":
    unittest.main()
