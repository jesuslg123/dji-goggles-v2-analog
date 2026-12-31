# SPDX-License-Identifier: GPL-2.0-only
"""The DSP code of the bigger picture, packet by packet, against cvbs_big_draw()."""
import ctypes
import random
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import test_xc_line_draw as small
import xc_big_draw as big
import xc_big_loop as big_loop
import xc_line_draw as draw
from xc_budget import images
from xc_native_short import FAR, proven, shortest, timeline
from xc_packets import NOP, flow, packets, transfer
from xc_simulate import run

ROOT = Path(__file__).resolve().parents[1]
WIDTH = 1080


class Rows(ctypes.Structure):
    _fields_ = [("luma", ctypes.c_uint8), ("uv", ctypes.c_uint8), ("luma_row", ctypes.c_uint16*5), ("uv_row", ctypes.c_uint16*3),
                ("luma_part", ctypes.c_uint8*5), ("uv_part", ctypes.c_uint8*3)]


# Each line gives all five mixes of its rows with those of the line before.
ALL = Rows(5, 3, (0, 1, 2, 3, 4), (0, 1, 2), (0, 1, 2, 3, 4), (1, 2, 3))


class Reference:
    def __init__(self, size):
        self.size, self.dir = size, tempfile.TemporaryDirectory()
        lib = Path(self.dir.name) / "draw.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-O2", f"-I{ROOT/'include'}", "-o", lib, ROOT / "src/cvbs_line_draw.c"], check=True)
        self.draw = ctypes.CDLL(str(lib)).cvbs_big_draw
        # Colour, then the rows of the line before: black.
        self.state = ctypes.create_string_buffer(b"\x80"*WIDTH + bytes(WIDTH) + b"\x80"*WIDTH, 3*WIDTH)

    def line(self, job, samples):
        job = dict(job)
        line = (ctypes.c_int16*len(samples))(*(256*(b - 256*(b > 127)) for b in samples))
        j = small.Job(flags=small.COLOR | (small.COMB if job.pop("comb") else 0), step=draw.STEP, count=draw.COUNT,
                      notch_apart=1, image_apart=draw.IMAGE, turn=small.TURN, **job)
        frame, uv = ctypes.create_string_buffer(5*WIDTH), ctypes.create_string_buffer(3*WIDTH)
        self.draw(ctypes.byref(j), ctypes.byref(line, 64), (ctypes.c_int16*257)(*small.SINE), self.state, self.size,
                  ctypes.byref(ALL), frame, uv, WIDTH)
        width = big.SIZES[self.size][0]
        return [frame.raw[WIDTH*k:WIDTH*k + width] for k in range(5)] + [uv.raw[WIDTH*k:WIDTH*k + width] for k in range(3)]


class Kernel:
    """The routines in order, as the loop will call them."""

    def __init__(self, size):
        self.size, (self.code, self.table) = size, big.assemble(size)
        self.kept = big.blank()

    def call(self, memory, name, pointers=None):
        code, first = self.code[name]
        first = list(first)
        first[1] += big.END
        for r, x in (pointers or {}).items():
            first[r] = x
        return run(code, memory, layout=first)

    def line(self, job, samples):
        numbers = {n: job[n] for n in draw.NAMES if n in job}
        numbers["comb"] = -1 if job["comb"] else 0
        numbers["sin8"], numbers["cos8"] = small.sincos15(8*small.TURN & 0xffffffff)
        starts = [small.phasors(job["phase"] + at*small.TURN) for at in (0, draw.RESEED)]
        memory = bytes(draw.buffer(numbers, starts, samples[32 - draw.BEFORE:])) + self.kept + self.table
        before = memory
        for name in self.code:
            if name not in ("between", "keep"):
                memory = self.call(memory, name)
        width, room = big.SIZES[self.size][0], big.margin(big.SIZES[self.size][0])

        def row(at, black):
            whole = memory[at:at + big.WIDE]
            if any(v != black for v in whole[:room] + whole[room + width:]):
                raise AssertionError("not black beside the picture")
            return whole[room:room + width]
        out = []
        for shift, black, parts in ((0, 0, range(5)), (big.ROOM, 128, (1, 2, 3))):
            for part in parts:
                memory = self.call(memory, "between", {r: x + shift for r, x in zip((2, 3, 6), big.MIXES[part])})
                out.append(row(big.OUT, black))
        memory = self.call(memory, "keep")
        if memory[big.END:] != self.table or memory[:draw.STATE] != before[:draw.STATE]:
            raise AssertionError("wrote over its inputs")
        self.kept = memory[big.STATE:big.END]
        return out


class Line(unittest.TestCase):
    def compare(self, size, seed, lines, **fixed):
        rng, reference, kernel = random.Random(seed), Reference(size), Kernel(size)
        self.addCleanup(reference.dir.cleanup)
        seen = set(), set()
        for k in range(lines):
            job, samples = small.settings(rng) | fixed, small.line(rng, ("picture", "noise", "extremes", "steps")[k % 4])
            want, ours = reference.line(job, samples), kernel.line(job, samples)
            for n, (a, b) in enumerate(zip(ours, want, strict=True)):
                self.assertEqual([x for x in range(len(b)) if a[x] != b[x]], [], (size, seed, k, n, job))
                seen[n > 4].update(b)
        return seen

    def every_size(self, seed, lines, **fixed):
        for size in range(len(big.SIZES)):
            luma, colour = self.compare(size, seed + size, lines, **fixed)
            if lines > 3:
                self.assertGreater(len(luma), 200)
                self.assertGreater(len(colour), 200)

    def test_same_bytes_as_the_reference(self):
        self.every_size(5, 8)

    def test_pal_too(self):
        with mock.patch.multiple(small, **small.PAL):
            self.every_size(15, 6)

    def test_every_place_of_the_first_pixel(self):
        for sub in (0, 1, 255, 256, 65280, 65535, 31000):
            self.every_size(6, 1, sub=sub, blank=-9000, gain=700, scale_cb=9000, scale_cr=-9000)


class Code(unittest.TestCase):
    def setUp(self):
        self.images = [code for k in range(len(big.SIZES)) for code, _ in big_loop.assemble(k)[0].values()]

    def test_no_distance_is_shorter_than_on_silicon(self):
        for code in self.images:
            for key, value in shortest(code).items():
                if value < FAR and not (key[0] == "reuse" and key[2] not in ("load", "logic")):
                    self.assertGreaterEqual(value, proven().get(key, FAR), key)

    def test_uses_only_forms_that_ran(self):
        def forms(image):
            return {transfer(r)[::2] if r[0] == 0xc7 else (r[0], r[1] & {0xd6: 0xf8, 0xd8: 0xf0}.get(r[0], 0xfc))
                    for _, r in packets(image) if r != NOP}
        known = set().union(*(forms(c) for c, _ in draw.assemble()[0].values()), forms(images()["scheduled"]))
        for code in self.images:
            self.assertLessEqual(forms(code), known)

    def test_no_multiply_operand_in_vi8(self):
        for code in self.images:
            for _, node in timeline(code):
                if node.kind == "permute" and node.raw[2] & 2:
                    self.assertNotEqual((node.raw[2] >> 3) & 15, 8)

    def test_same_sizes_as_the_viewer(self):
        text = (ROOT / "include/cvbs_big.h").read_text()
        splits = text.split("cvbs_big_split[CVBS_BIG_SIZES] = {")[1].split("}")[0]
        self.assertEqual([int(v) for v in splits.split(",")], [s[1] for s in big.SIZES])
        self.assertEqual([540 + 108*k for k in range(6)], [s[0] for s in big.SIZES])


if __name__ == "__main__":
    unittest.main()
