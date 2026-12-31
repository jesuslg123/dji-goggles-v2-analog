# SPDX-License-Identifier: GPL-2.0-only
import random
import struct
import unittest
from unittest import mock

from xc_bench_stub import buffers
from xc_budget import images
from xc_native_join import join
import xc_native_reorder
from xc_native_schedule import required
from xc_simulate import outputs, run


def sample(seed):
    rng = random.Random(seed)
    words = lambda n, limit: struct.pack(f"<{n}i", *(rng.randint(-limit, limit) for _ in range(n)))
    table = join(True)[1]
    entry = struct.pack("<8I", *[1]*8) + words(16, 1 << 14)
    state = words(16, 1 << 14) + bytes(96)
    return buffers(rng.randbytes(1024), table, entry, state)


def old_rule(a, b):
    """The table used for the image that failed: vand/vxor -> vshift = 1."""
    need = required(a, b)
    return 1 if need == 4 and a.op in ("vand", "vxor") and b.kind == "shift" else need


class Simulate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.images = images()

    def test_images_agree_with_silicon_latencies(self):
        for seed in range(2):
            data = sample(seed)
            want = outputs(run(self.images["padded"], data))
            self.assertGreater(len(set(want["q14"])), 32)
            for name in ("scheduled", "reordered"):
                self.assertEqual(outputs(run(self.images[name], data)), want, name)
            # The exact image that was correct on the goggles.
            ran = xc_native_reorder.reorder(self.images["padded"], slots=0)
            self.assertEqual(len(ran), 7536)
            self.assertEqual(outputs(run(ran, data)), want)

    def test_reproduces_the_failure_seen_on_the_goggles(self):
        data = sample(0)
        with mock.patch.object(xc_native_reorder, "required", old_rule):
            failed = xc_native_reorder.reorder(self.images["scheduled"], slots=0)
        self.assertEqual(len(failed), 7528)
        want = outputs(run(self.images["padded"], data))
        self.assertEqual(outputs(run(failed, data, slow={})), want)
        self.assertNotEqual(outputs(run(failed, data)), want)


if __name__ == "__main__":
    unittest.main()
