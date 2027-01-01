# SPDX-License-Identifier: GPL-2.0-only
"""The loops of the bigger picture in an interpreter, fed with slots from the real decoder."""
import struct
import subprocess
import unittest

import test_xc_draw_loop as small
import test_xc_live_stub as live_test
import xc_big_draw as big
import xc_big_loop as loop
import xc_draw_loop as common
from xc_native_image import hw_image
from xc_packets import flow
from xc_simulate import run

BACK, DDR = small.BACK, small.DDR
ROWS, FRAME = 810, big.WIDE*810*3//2
SIZES = range(len(big.SIZES))
CODE = 0x11E50000, 0x11F00000


def images():
    """The loops, noting every constant that the generator uses, for the interpreter."""
    old = loop.mov, common.mov
    loop.mov = common.mov = live_test.remember
    try:
        loop.loops.cache_clear()
        return loop.loops(BACK)
    finally:
        loop.mov, common.mov = old


def dump(*args):
    raw = subprocess.run([small.DUMP, *map(str, args)], check=True, capture_output=True).stdout
    return [raw[k:k+768] for k in range(0, len(raw) - FRAME, 768)], raw[-FRAME:]


class Core(small.Core):
    def __init__(self, raws, fast=False):
        self.code, self.routines = {}, {}
        for size, raw in enumerate(raws):
            at = loop.LOOPS[size]
            self.code |= {at + k: raw[k - k % 16:k - k % 16 + 16][::-1][k % 16:k % 16 + 8] for k in range(0, len(raw), 8)}
            for name, (code, _) in loop.assemble(size)[0].items():
                self.routines[at + raw.index(hw_image(code))] = code, name
        self.window = bytearray(CODE[1] - CODE[0])
        tables = loop.tables()[1]
        self.window[loop.TABLES - CODE[0]:loop.TABLES - CODE[0] + len(tables)] = tables
        self.ddr, self.dtcm = bytearray(DDR[1] - DDR[0]), bytearray(b"\xa5"*0x80000)
        self.end = loop.place()
        self.now, self.masked, self.dma, self.modes = 0.0, False, None, 0
        self.fast, self.ran, self.longest_mask, self.looks = fast, [], 0, 0
        self.length = {code: sum(1 for _ in flow(code)) for code, _ in self.routines.values()}
        self.linux = lambda core: None

    def call(self, target, r, a):
        if target == common.WAIT:
            if self.dma:
                to, source, size, done = self.dma
                self.now = max(self.now, done)
                if to >= 0x80000:
                    self.ddr[to-DDR[0]:to-DDR[0]+size] = self.dtcm[source:source+size]
                elif source >= CODE[0]:
                    self.dtcm[to:to+size] = self.window[source-CODE[0]:source-CODE[0]+size]
                else:
                    self.dtcm[to:to+size] = self.ddr[source-DDR[0]:source-DDR[0]+size]
            self.dma = None
        elif target == common.START:
            to, source, size = r[0], r[1], a[0]
            assert self.masked and self.dma is None and to % 32 == source % 32 == 0
            outside, inside = (source, to) if to < 0x80000 else (to, source)
            assert common.DATA <= inside and inside + size <= self.end, hex(inside)
            if to >= 0x80000:       # whole rows below the strip
                row = divmod(to - common.FRAMES, big.WIDE)
                assert size == big.WIDE and row[1] == 0 and (72 <= row[0] < ROWS or ROWS + 36 <= row[0] < ROWS*3//2), row
            else:
                assert size == 768 and (common.SLOTS <= source and source + size <= common.TIMES
                                        or loop.TABLES <= source and source + size <= loop.TABLES + len(loop.tables()[1]))
            self.dma = to, source, size, self.now + small.dma_us(size)
        else:
            code, name = self.routines[target]
            assert self.masked and self.modes == 8, "modes not set"
            if self.dma and self.dma[0] >= 0x80000 and not self.fast:
                old = bytes(self.dtcm[self.dma[1]:self.dma[1]+self.dma[2]])
            self.ran.append(name)
            self.now += self.length[code]*small.PACKET
            if not self.fast:
                memory = bytes(self.dtcm[common.DATA:self.end])
                used = USED[code]
                assert all(common.DATA <= r[b] < self.end for b in used), (name, r)
                self.dtcm[common.DATA:self.end] = run(code, memory, layout=[x - common.DATA if b in used else 0 for b, x in enumerate(r)])
                if self.dma and self.dma[0] >= 0x80000:
                    assert old == self.dtcm[self.dma[1]:self.dma[1]+self.dma[2]], f"{name} writes to a row on its way"
        return [0xBAD]*8, [0xBAD]*8 + a[8:]


USED = {}


def used():
    for size in SIZES:
        parts = big.routines(size)
        for name, (code, first) in loop.assemble(size)[0].items():
            USED[code] = ({2, 3, 4, 5} if name == "expand" else
                          {i.base for p in parts[name] for i in p.code.items if getattr(i, "base", None) is not None}) | {1}


class Loop(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raws = images()
        used()

    def core(self, slots, every=0, **options):
        core = small.Loop.core.__get__(self)
        old, small.Core = small.Core, lambda raw, **o: Core(self.raws, **o)
        self.raw = None
        try:
            return core(slots, every, **options)
        finally:
            small.Core = old

    def start(self, core):
        core.code = dict(core.code)
        old, small.AT = small.AT, loop.LOOPS[loop.FIRST]
        try:
            return core.run()
        finally:
            small.AT = old

    def picture(self, *args):
        slots, after = dump(*args)
        core = self.core(slots)
        uv = common.FRAMES - DDR[0] + big.WIDE*ROWS
        core.ddr[uv:uv + big.WIDE*ROWS//2] = b"\x80"*(big.WIDE*ROWS//2)
        outside = bytes(core.dtcm[:common.DATA]), bytes(core.dtcm[core.end:])
        self.assertEqual(self.start(core), BACK)
        self.assertEqual((core.word(common.DONE), core.word(common.BAD), core.word(common.ENDED)), (len(slots), 0, 1))
        self.assertEqual((bytes(core.dtcm[:common.DATA]), bytes(core.dtcm[core.end:])), outside)
        got = core.ddr[common.FRAMES-DDR[0]:common.FRAMES-DDR[0]+FRAME]
        for y in range(ROWS*3//2):
            self.assertEqual(got[big.WIDE*y:big.WIDE*(y+1)], after[big.WIDE*y:big.WIDE*(y+1)], f"row {y}")
        self.assertGreater(len(set(after)), 60)
        self.assertLess(core.longest_mask, 12)

    def test_ntsc(self):
        for size in SIZES:
            self.picture(700, 6, 0, 0, size)

    def test_pal(self):
        for size in SIZES:
            self.picture(700, 6, 0, 1, size)

    def test_pauses_and_a_new_size(self):
        self.picture(665, 16, 1, 0, 5, 3)
        self.picture(665, 12, 1, 1, 2, 5)

    def test_end_of_a_field(self):
        """The last line of a field and the first of the next."""
        self.picture(705, 20, 0, 0, 5)

    def test_keeps_up_with_the_video(self):
        for pal in (0, 1):
            for size in SIZES:
                slots, _ = dump(700, 40, 0, pal, size)
                core = self.core(slots, every=small.LINE_US, fast=True)
                self.start(core)
                took = [core.finished[k+1] - core.given[k] for k in range(3, len(slots))]
                if __name__ == "__main__":
                    print(f"{'PAL ' if pal else 'NTSC'} {big.SIZES[size][0]}: {min(took):.1f} to {max(took):.1f}, mean {sum(took)/len(took):.1f} us; "
                          f"first line with its tables {core.finished[1] - core.given[0]:.0f}")
                self.assertLess(max(took), small.LINE_US)

    def test_skips_a_damaged_slot(self):
        slots, _ = dump(700, 3, 0, 0, 4)
        for word in (0, 1, 2, 5, 9, 11, 15, 34, 36):
            bad = bytearray(slots[1])
            bad[4*word + 1] ^= 0x10
            core = self.core([slots[0], bytes(bad), slots[2]], fast=True)
            self.start(core)
            self.assertEqual((core.word(common.DONE), core.word(common.BAD)), (3, 1), word)

    def test_all_kinds_of_the_other_loops_are_refused(self):
        slots, _ = dump(700, 1, 0, 0, 5)
        for kind in (1, 2, 9):
            w = list(struct.unpack("<6I", slots[0][:24]))
            w[5] += kind - w[1]
            w[1] = kind
            core = self.core([struct.pack("<6I", *w) + slots[0][24:]], fast=True)
            self.start(core)
            self.assertEqual(core.word(common.BAD), 1)


class Code(unittest.TestCase):
    def test_places_and_numbers(self):
        last = max(at + len(raw) for at, raw in zip(loop.LOOPS, loop.loops(BACK)))
        self.assertLessEqual(last, 0x11EE0000)
        self.assertLessEqual(loop.TABLES + len(loop.tables()[1]), 0x11EF2000)
        self.assertLessEqual(common.FRAMES + FRAME, common.SLOTS)
        text = (small.DUMP.parents[1] / "include/xc_draw.h").read_text()
        for name, value in (("STRIDE", big.WIDE), ("ROWS", ROWS)):
            self.assertEqual(int(text.split(f"#define XC_BIG_{name} ")[1].split()[0].rstrip("u")), value)
        self.assertIn(f"XC_DRAW_BIG = {loop.BIG} ", text)
        self.assertIn("to[8] = {%s}, mix[8] = {%s}" % (", ".join(map(str, loop.ROW)), ", ".join(map(str, loop.PART))), text)


if __name__ == "__main__":
    unittest.main()
