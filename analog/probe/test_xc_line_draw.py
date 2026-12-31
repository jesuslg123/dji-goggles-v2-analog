# SPDX-License-Identifier: GPL-2.0-only
"""The DSP drawing code, packet by packet, against src/cvbs_line_draw.c."""
import ctypes
import math
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

import xc_line_draw as draw
import xc_native_dual as dual
from xc_budget import images
from xc_native_short import FAR, proven, shortest, timeline
from xc_packets import NOP, flow, packets, transfer
from xc_simulate import run

ROOT = Path(__file__).resolve().parents[1]
COLOR, COMB = 2, 4
# As the decoder sets NTSC at 7.68 Msps.
NOTCH, IMAGE = 16574, 16488
TURN = round(3579545.4545/7680000*2**32)
# PAL there: no notch after the mixer, so image_side is 0.
PAL = dict(NOTCH=17375, IMAGE=0, TURN=round(4433618.75/7680000*2**32))


class Job(ctypes.Structure):
    _fields_ = ([("t", ctypes.c_uint32), ("flags", ctypes.c_uint16), ("row", ctypes.c_uint16),
                 ("sub", ctypes.c_int32), ("step", ctypes.c_int32)]
                + [(n, ctypes.c_int16) for n in (
                    "count", "blank", "gain", "notch_side", "notch_apart", "image_side",
                    "image_apart", "scale_cb", "scale_cr", "unused")]
                + [("phase", ctypes.c_uint32), ("turn", ctypes.c_uint32), ("more", ctypes.c_uint32*5)])


def sincos15(phase):
    """As in cvbs_line_draw.c."""
    def sine14(p):
        i = (p >> 22) & 1023
        v = SINE[256 - (i & 255) if i & 256 else i & 255]
        return -v if i & 512 else v
    rest = ((phase & 0x3fffff) >> 8)*201 >> 14
    s, c = sine14(phase), sine14(phase + 0x40000000)
    return [max(-32768, min(32767, v)) for v in (2*s + (c*rest >> 14), 2*c - (s*rest >> 14))]


SINE = [int(math.sin(math.pi/2*k/256)*16384 + 0.5) for k in range(257)]


def phasors(phase):
    """Eight sines and eight cosines, from this phase on."""
    pairs = [sincos15((phase + k*TURN) & 0xffffffff) for k in range(8)]
    return [p[0] for p in pairs] + [p[1] for p in pairs]


class Reference:
    def __init__(self):
        self.dir = tempfile.TemporaryDirectory()
        lib = Path(self.dir.name) / "draw.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-O2", f"-I{ROOT/'include'}", "-o", lib,
                        ROOT / "src/cvbs_line_draw.c"], check=True)
        self.draw = ctypes.CDLL(str(lib)).cvbs_job_draw
        self.state = ctypes.create_string_buffer(720)

    def line(self, job, samples):
        """samples: signed bytes, 32 of them in front of the first pixel's. Returns luma and colour."""
        job = dict(job)
        line = (ctypes.c_int16*len(samples))(*(256*b for b in struct.unpack(f"{len(samples)}b", samples)))
        j = Job(flags=COLOR | (COMB if job.pop("comb") else 0), step=draw.STEP, count=draw.COUNT,
                notch_apart=1, image_apart=draw.IMAGE, turn=TURN, **job)
        frame, uv = ctypes.create_string_buffer(2*720), ctypes.create_string_buffer(720)
        sine = (ctypes.c_int16*257)(*SINE)
        self.draw(ctypes.byref(j), ctypes.byref(line, 64), sine, self.state, frame, uv, 720)
        return frame.raw[:720], uv.raw


def line(rng, kind):
    n = 32 + 512
    if kind == "noise":
        v = [rng.randint(-127, 127) for _ in range(n)]
    elif kind == "extremes":            # every clip in the chain
        v = [rng.choice((-127, 127)) for _ in range(n)]
    elif kind == "steps":
        v = [rng.choice((-127, -60, 0, 60, 127)) for _ in range(n//8 + 1) for _ in range(8)][:n]
    else:                               # picture with a subcarrier
        v, y = [], 0
        for k in range(n):
            y = max(-40, min(80, y + rng.randint(-9, 9)))
            v.append(max(-127, min(127, y + (0, 25, 3, -25, -6)[k % 5] + rng.randint(-4, 4))))
    return struct.pack(f"{n}b", *v)


def settings(rng):
    return dict(blank=rng.randint(-20000, 12000), gain=rng.choice((300, 900, 2500, 32767, rng.randint(1, 32767))),
                notch_side=NOTCH, image_side=IMAGE, sub=rng.choice((0, 65535, rng.randint(0, 65535))),
                scale_cb=rng.choice((900, 4000, 32767, rng.randint(1, 32767))),
                scale_cr=rng.choice((-900, 2500, -32768, rng.randint(-32768, 32767))),
                phase=rng.getrandbits(32), comb=rng.random() < 0.7)


class Kernel:
    """The six routines in order, with the colour of the line before."""

    def __init__(self):
        self.code, self.table = draw.assemble()
        self.state = bytes(64*12)

    def line(self, job, samples):
        numbers = {n: job[n] for n in draw.NAMES if n in job}
        numbers["comb"] = -1 if job["comb"] else 0
        numbers["sin8"], numbers["cos8"] = sincos15(8*TURN & 0xffffffff)
        starts = [phasors(job["phase"] + at*TURN) for at in (0, draw.RESEED)]
        memory = bytes(draw.buffer(numbers, starts, samples[32 - draw.BEFORE:], self.state)) + self.table
        before = memory
        for code, first in self.code.values():
            first = list(first)
            first[1] += draw.SIZE
            memory = run(code, memory, layout=first)
        if memory[draw.SIZE:] != self.table or memory[:draw.STATE] != before[:draw.STATE]:
            raise AssertionError("wrote over its inputs")
        self.state = memory[draw.STATE:draw.STATE + 64*12]
        return draw.pixels(memory, draw.LUMA), draw.pixels(memory, draw.COLOR)


class Line(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.kernel = Kernel()
        cls.reference = Reference()
        cls.addClassCleanup(cls.reference.dir.cleanup)
        cls.images = [code for code, _ in cls.kernel.code.values()]

    def compare(self, seed, lines, **fixed):
        rng = random.Random(seed)
        reference, self.kernel.state = self.reference, bytes(64*12)
        reference.state = ctypes.create_string_buffer(720)
        seen = set(), set()
        for k in range(lines):
            kind = ("picture", "noise", "extremes", "steps")[k % 4]
            job, samples = settings(rng) | fixed, line(rng, kind)
            if k == 0:
                job["comb"] = False
            want, ours = reference.line(job, samples), self.kernel.line(job, samples)
            for n, name in enumerate(("luma", "colour")):
                wrong = [x for x in range(720) if ours[n][x] != want[n][x]]
                self.assertEqual(wrong, [], (seed, k, kind, name, job))
                seen[n].update(want[n])
        return seen

    def test_same_bytes_as_the_reference(self):
        luma, colour = self.compare(5, 16)
        self.assertGreater(len(luma), 250)      # not a test of black against black
        self.assertEqual((min(colour), max(colour), len(colour)), (16, 240, 225))

    def test_pal_too(self):
        with mock.patch.multiple(__name__, **PAL):
            luma, colour = self.compare(8, 12)
            self.test_sums_fit()
        self.assertGreater(len(luma), 250)
        self.assertEqual((min(colour), max(colour)), (16, 240))

    def test_every_place_of_the_first_pixel(self):
        for sub in (0, 1, 255, 256, 65280, 65535, 31000):
            self.compare(6, 1, sub=sub, blank=-9000, gain=700, scale_cb=9000, scale_cr=-9000)

    def test_sine_table_is_the_decoder_s(self):
        text = (ROOT / "src/cvbs_decoder.c").read_text().split("k_qsin_q14[] = {")[1]
        self.assertEqual([int(v) for v in text.replace("\n", " ").split("}")[0].split("#")[0].split(",") if v.strip()], SINE)

    def test_sums_fit(self):
        """box() and last_mean() add in 16 bits, and tint() does not clip. Worst case: full chroma
        with the sign of the phase in each sample."""
        most = 32768*NOTCH/32768 + 1
        def worst(taps):
            return max(sum(abs(c*math.sin(p*math.pi/500 + 2*math.pi*k*TURN/2**32)) for k, c in enumerate(taps))
                       for p in range(500))*most
        def over(a, b):
            out = [0]*(len(a) + len(b) - 1)
            for i, x in enumerate(a):
                for j, y in enumerate(b):
                    out[i+j] += x*y
            return out
        taps = over([.5, .5], [.5, .5])
        for apart in (2, 2, 4):
            taps = over(taps, [1] + [0]*(apart - 1) + [1])
            self.assertLess(worst(taps) + 8, 32767)
            taps = [c/2 for c in taps]
        self.assertLess(2*worst(taps) + 8, 32767)

    def test_no_distance_is_shorter_than_on_silicon(self):
        for code in self.images:
            for key, value in shortest(code).items():
                slow = key[0] == "reuse" and key[2] not in ("load", "logic")
                if value < FAR and not slow:
                    self.assertGreaterEqual(value, proven().get(key, FAR), key)

    def test_finds_a_wrong_number(self):
        """Any table row that matters must show in the pixels."""
        rng = random.Random(7)
        job = settings(rng) | dict(blank=-9000, gain=400, scale_cb=3500, scale_cr=3500, comb=False)
        samples, table = line(rng, "noise"), self.kernel.table
        want, missed = self.reference.line(job, samples), 0
        try:
            # Chosen by content: a new schedule moves the rows, and some do not show with this line.
            rows = sorted(range(len(table)//64), key=lambda r: table[64*r:64*r + 64])
            for row in rng.sample(rows, 10):
                bad = bytearray(table)
                for k in range(64):
                    bad[64*row + k] ^= 0x55
                self.kernel.table = bytes(bad)
                try:
                    missed += self.kernel.line(job, samples) == want
                except (ValueError, AssertionError):
                    pass
        finally:
            self.kernel.table = table
        self.assertLessEqual(missed, 1)

    def test_uses_only_known_instruction_forms(self):
        def form(raw):
            if raw[0] == 0xc7:
                write, _, width, _ = transfer(raw)
                return write, width
            # The low bits here: a register, and the length of a loop, longer than any that ran.
            return raw[0], raw[1] & {0xd6: 0xf8, 0xd8: 0xf0}.get(raw[0], 0xfc), len(raw)

        def forms(image):
            return {form(r) for _, r in packets(image) if r != NOP}
        self.assertLessEqual(set().union(*map(forms, self.images)), forms(images()["scheduled"]) | forms(dual.build(True)[0]))

    def test_no_multiply_operand_in_vi8(self):
        for code in self.images:
            for _, node in timeline(code):
                if node.kind == "permute" and node.raw[2] & 2:
                    self.assertNotEqual((node.raw[2] >> 3) & 15, 8)

    def test_packet_budget(self):
        self.assertLess(sum(1 for code in self.images for _ in flow(code)), 17000)     # of about 28,600 per line


if __name__ == "__main__":
    unittest.main()
