# SPDX-License-Identifier: GPL-2.0-only
"""The drawing loop of the second XC4500 in an interpreter, fed with slots from the real decoder."""
import os
from pathlib import Path
import signal
import struct
import subprocess
import time
import unittest

import test_xc_core1 as core1_test
import test_xc_idle_stub as idle_test
import test_xc_live_stub as live_test
import test_xc_line_draw as line_test
import xc_bench_stub as stub
import xc_draw_loop as loop
import xc_line_draw as draw
from xc_idle_stub import FIRST, INTERRUPTS_OFF, INTERRUPTS_ON, IDLE as BLOCK, NESTING, SAVED_SP
from xc_native_image import hw_image
from xc_native_short import FAR, proven, shortest, timeline
from xc_packets import NOP, flow, packets, transfer
from xc_simulate import run

DUMP = Path(__file__).resolve().parents[1] / "build/xc_draw_dump"
AT, BACK = 0x11E9C000, 0x240C
DDR = 0x0B6E0000, 0x0BBE0000     # what the viewer maps
FRAME = 768*576*3//2
LINE_US = 1001/30000/525*1e6
# Measured on the goggles, but for the DDR word, which is assumed.
PACKET, EXTERNAL = 0.002245, 0.2


def dma_us(size):
    return 0.1 + size/800


def image(address=AT):
    old, loop.mov = loop.mov, live_test.remember        # note every constant the generator uses
    try:
        return loop.loop(address, BACK)
    finally:
        loop.mov = old


def dump(*args):
    """Frame and colour state before, slots, frame after."""
    raw = subprocess.run([DUMP, *map(str, args)], check=True, capture_output=True).stdout
    slots = raw[FRAME + 720:-FRAME]
    return raw[:FRAME], raw[FRAME:FRAME+720], [slots[k:k+768] for k in range(0, len(slots), 768)], raw[-FRAME:]


def state_rows(uv):
    """Colour of the line before, as the DSP keeps it."""
    out = bytearray(64*12)
    pairs = bytes(x for c in zip(uv[:360], uv[360:]) for x in c)
    for r in range(12):
        out[64*r:64*r+32] = pairs[32*r:32*r+32].ljust(32, b"\0")
        out[64*r+32:64*r+64] = pairs[draw.SPLIT+32*r:draw.SPLIT+32*r+32].ljust(32, b"\0")
    return out


class Core:
    def __init__(self, raw, fast=False):
        self.code = {AT + k: raw[k - k % 16:k - k % 16 + 16][::-1][k % 16:k % 16 + 8] for k in range(0, len(raw), 8)}
        images = [(hw_image(r), r, n) for n, r, _ in loop.assemble()[0]]
        self.routines = {AT + raw.index(hw): (code, name) for hw, code, name in images}
        self.table = loop.assemble()[1]
        self.ddr = bytearray(DDR[1] - DDR[0])
        self.dtcm = bytearray(b"\xa5"*0x80000)
        self.dtcm[loop.DATA + draw.SIZE:loop.DATA + draw.SIZE + len(self.table)] = self.table
        self.end = loop.place()
        self.now, self.masked, self.dma, self.modes = 0.0, False, None, 0
        self.fast, self.ran, self.longest_mask, self.looks = fast, [], 0, 0
        self.length = {name: sum(1 for _ in flow(code)) for code, name in self.routines.values()}
        self.linux = lambda core: None

    def word(self, address, value=None):
        at = address - DDR[0]
        if value is None:
            return struct.unpack_from("<I", self.ddr, at)[0]
        struct.pack_into("<I", self.ddr, at, value)

    def read(self, address):
        if address < 0x80000:
            assert self.dma is None or not self.dma[0] <= address < self.dma[0] + self.dma[2], "read too early"
            return struct.unpack_from("<I", self.dtcm, address)[0]
        self.now += EXTERNAL
        self.linux(self)
        if address == loop.TIMER:
            return -int(self.now*3.25) & 0xffffffff
        self.looks += address == loop.WRITTEN
        assert address in (loop.WRITTEN, loop.STOP, loop.IDLE, loop.BAD), hex(address)
        return self.word(address)

    def write(self, address, value):
        assert address in (loop.DONE, loop.IDLE, loop.BAD, loop.ENDED) \
            or loop.TIMES <= address < loop.TIMES + 8*loop.RING, hex(address)
        if address == loop.DONE:
            assert self.dma is None, "Linux heard of rows that are still on their way"
        self.word(address, value)

    def call(self, target, r, a):
        if target == loop.WAIT:
            if self.dma:
                to, source, size, done = self.dma
                self.now = max(self.now, done)
                # The copy counts from here on: too early a read or a write shows.
                if to < 0x80000:
                    self.dtcm[to:to+size] = self.ddr[source-DDR[0]:source-DDR[0]+size]
                else:
                    self.ddr[to-DDR[0]:to-DDR[0]+size] = self.dtcm[source:source+size]
            self.dma = None
        elif target == loop.START:
            to, source, size = r[0], r[1], a[0]
            assert self.masked and self.dma is None and size == 768 and to % 32 == source % 32 == 0
            outside, inside = (source, to) if to < 0x80000 else (to, source)
            assert loop.DATA <= inside and inside + size <= self.end, hex(inside)
            frames = loop.FRAMES <= outside and outside + size <= loop.SLOTS
            slots = loop.SLOTS <= outside and outside + size <= loop.TIMES and to < 0x80000
            assert frames or slots, hex(outside)
            self.dma = to, source, size, self.now + dma_us(size)
        else:
            code, name = self.routines[target]
            assert self.masked and self.modes == 8, "modes not set"
            self.ran.append(name)
            self.now += self.length[name]*PACKET
            if not self.fast:
                memory = bytes(self.dtcm[loop.DATA:self.end])
                self.dtcm[loop.DATA:self.end] = run(code, memory, layout=[x - loop.DATA for x in r])
        return [0xBAD]*8, [0xBAD]*8 + a[8:]

    def run(self, steps=3_000_000):
        nop, modes = stub.NOP*4, [(stub.NOP*4 + m)[-8:] for m in stub.cells(stub.MODES)]
        off, on = (stub.NOP*2 + bytes.fromhex(x)[-4:] for x in (INTERRUPTS_OFF, INTERRUPTS_ON))
        pc, r, a, flag, seen, since = AT, [0]*8, [0]*16, False, {}, 0
        for _ in range(steps):
            raw = self.code[pc]
            if raw not in seen:
                pad = (8 - len(raw.lstrip(stub.NOP)))//2 if raw != nop else 4
                seen[raw] = min(pad + 1, 4), live_test.decode(raw, nop, modes, off, on)
            took, (kind, *x) = seen[raw]
            self.now += took*PACKET
            pc += 8
            if kind == "mov":
                r[x[0]] = x[1]
            elif kind == "add":
                r[x[2]] = r[x[0]] + r[x[1]] & 0xffffffff
            elif kind == "get":
                r[x[1]] = a[x[0]]
            elif kind == "put":
                a[x[1]] = r[x[0]]
            elif kind == "load":
                r[x[1]] = self.read(r[x[0]])
            elif kind == "store":
                self.write(r[x[1]], r[x[0]])
            elif kind == "compare":
                flag = (r[x[0]] == r[x[1]]) == x[2]
            elif kind == "mode":
                self.modes += 1
            elif kind == "off":
                self.masked, since = True, self.now
            elif kind == "on":
                self.masked, self.modes = False, 0      # a stock task may set other modes
                self.longest_mask = max(self.longest_mask, self.now - since)
            elif kind == "call":
                r, a = self.call(x[0], r, a)
            elif kind == "branch" and flag or kind == "jump":
                if x[0] not in self.code:
                    assert not self.masked and self.dma is None
                    return x[0]
                pc = x[0]
            else:
                assert kind in ("nop", "branch"), kind
        raise AssertionError("the loop did not end")


class Loop(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = image()

    def core(self, slots, every=0, stop=True, **options):
        """Linux writes a slot every so many us, and stops the loop when all are done."""
        core = Core(self.raw, **options)
        core.given, core.finished = [], {}

        def linux(c):
            while len(core.given) < len(slots) and c.now >= every*len(core.given) \
                    and len(core.given) - c.word(loop.DONE) < loop.RING:
                k = len(core.given)
                at = loop.SLOTS + k % loop.RING*768 - DDR[0]
                c.ddr[at:at+768] = slots[k]
                core.given.append(c.now)
                c.word(loop.WRITTEN, k + 1)
            for k in range(len(core.finished) + 1, c.word(loop.DONE) + 1):
                core.finished[k] = c.now
            if stop and c.word(loop.DONE) == len(slots):
                c.word(loop.STOP, 1)
        core.linux = linux
        return core

    def picture(self, *args):
        before, state, slots, after = dump(*args)
        core = self.core(slots)
        core.ddr[loop.FRAMES-DDR[0]:loop.FRAMES-DDR[0]+FRAME] = before
        at = loop.DATA + draw.STATE
        core.dtcm[at:at+768] = state_rows(state)
        outside = bytes(core.dtcm[:loop.DATA]), bytes(core.dtcm[core.end:])
        self.assertEqual(core.run(), BACK)
        self.assertEqual(core.word(loop.DONE), len(slots))
        self.assertEqual((core.word(loop.BAD), core.word(loop.ENDED)), (0, 1))
        self.assertEqual((bytes(core.dtcm[:loop.DATA]), bytes(core.dtcm[core.end:])), outside)
        self.assertEqual(core.dtcm[loop.DATA+draw.SIZE:loop.DATA+draw.SIZE+len(core.table)], core.table)
        got = core.ddr[loop.FRAMES-DDR[0]:loop.FRAMES-DDR[0]+FRAME]
        changed = 0
        for y in range(864):
            a, b, old = (x[768*y:768*y+720] for x in (got, after, before))
            self.assertEqual(a, b, f"row {y}")
            changed += b != old
        return slots, changed, core

    def test_draws_what_the_decoder_asked_for(self):
        slots, changed, core = self.picture(700, 24)
        self.assertGreater(changed, 24)
        self.assertEqual({s[4] for s in slots}, {1})
        self.assertLess(core.longest_mask, 12)

    def test_pauses_and_copied_rows(self):
        slots, changed, _ = self.picture(*COPIES)
        self.assertEqual({s[4] for s in slots}, {1, 2})
        self.assertGreater(changed, 3)

    def test_pal(self):
        """The same code and tables: only the slots differ. All 576 rows, so the first one is row 0."""
        for args in ((700, 24, 0, 1), (*COPIES, 1, 1) if len(COPIES) == 2 else (*COPIES, 1)):
            slots, changed, _ = self.picture(*args)
            self.assertGreater(changed, 3)

    def test_keeps_up_with_the_video(self):
        """Lines at the rate of the video: each is done before the next one but one starts."""
        _, _, slots, _ = dump(700, 24)
        core = self.core(self.numbered(slots, 150), every=LINE_US, fast=True)
        core.run()
        took = [core.finished[k+1] - core.given[k] for k in range(150)]
        self.assertLess(max(took), LINE_US)
        self.assertGreater(min(took), 38)
        if __name__ == "__main__":
            print(f"us per line: {min(took):.1f} to {max(took):.1f} of {LINE_US:.1f}")

    def numbered(self, slots, count):
        out = []
        for k in range(count):
            w = list(struct.unpack("<6I", slots[k % len(slots)][:24]))
            w[5] = w[5] - w[0] + k + 1
            w[0] = k + 1
            out.append(struct.pack("<6I", *w) + slots[k % len(slots)][24:])
        return out

    def test_the_luma_leaves_while_the_colour_is_drawn(self):
        """And nothing writes to it on its way. The interpreter copies at the wait, so a late write shows
        in the pictures of the other tests; this one looks at each routine by itself."""
        _, _, slots, _ = dump(*COPIES)
        core, call, busy = self.core(slots), Core.call, []

        def spy(target, r, a):
            rows = (core.dma[1], core.dma[2]) if core.dma and core.dma[0] >= 0x80000 else None
            old = bytes(core.dtcm[rows[0]:rows[0] + rows[1]]) if rows else b""
            out = call(core, target, r, a)
            if target in core.routines and rows:
                busy.append(core.routines[target][1])
                self.assertEqual(old, core.dtcm[rows[0]:rows[0] + rows[1]], busy[-1])
            return out
        core.call = spy
        core.run()
        lines = sum(s[4] == loop.LINE for s in slots)
        pairs = sum(s[4] == loop.LINE and any(s[12:16]) for s in slots)
        self.assertEqual((busy.count("mix"), busy.count("box")), (lines, lines))
        self.assertEqual(set(busy), {"mix", "box", "tint", "color", "colour rows"})
        self.assertGreater(pairs, 0)

    def test_goes_round_the_ring(self):
        _, _, slots, _ = dump(700, 4)
        core = self.core(self.numbered(slots, 200), fast=True)
        core.run()
        self.assertEqual((core.word(loop.DONE), core.word(loop.BAD)), (200, 0))
        self.assertEqual(core.ran.count("split"), 200)

    def test_skips_a_damaged_slot(self):
        _, _, slots, _ = dump(700, 3)
        for word in range(6):
            bad = bytearray(slots[1])
            bad[4*word + 1] ^= 0x10
            core = self.core([slots[0], bytes(bad), slots[2]], fast=True)
            core.run()
            self.assertEqual((core.word(loop.DONE), core.word(loop.BAD)), (3, 1), word)
            self.assertEqual(core.ran.count("split"), 2)

    def test_ends_without_linux(self):
        old, loop.MAX_IDLE = loop.MAX_IDLE, 50
        try:
            raw = image()
        finally:
            loop.MAX_IDLE = old
        core = Core(raw)
        self.assertEqual(core.run(), BACK)
        self.assertEqual((core.looks, core.word(loop.ENDED)), (50, 1))

    def test_goes_on_while_linux_is_there(self):
        old, loop.MAX_IDLE = loop.MAX_IDLE, 50
        try:
            raw = image()
        finally:
            loop.MAX_IDLE = old
        core = Core(raw)

        def linux(c):
            if c.looks % 20 == 0:
                c.word(loop.IDLE, 0)
            if c.looks >= 500:
                c.word(loop.STOP, 1)
        core.linux = linux
        core.run()
        self.assertGreaterEqual(core.looks, 500)


class Code(unittest.TestCase):
    def setUp(self):
        self.images = [raw for _, raw, _ in loop.assemble()[0]]

    def test_the_drawing_is_the_code_that_ran(self):
        """Same bytes and same pointers as the drawing code alone."""
        ran = draw.assemble()[0]
        ours = {n: (raw, first) for n, raw, first in loop.assemble()[0] if n in ran}
        self.assertEqual(ours, ran)

    def test_distances_and_forms_that_ran(self):
        def forms(image):
            out = set()
            for _, raw in packets(image):
                if raw != NOP:
                    out.add(transfer(raw)[::2] if raw[0] == 0xc7 else (raw[0], raw[1] & {0xd6: 0xf8, 0xd8: 0xf0}.get(raw[0], 0xfc)))
            return out
        known = set().union(*(forms(raw) for raw, _ in draw.assemble()[0].values()),
                            forms(line_test.images()["scheduled"]))
        for name, code, _ in loop.assemble()[0]:
            self.assertLessEqual(forms(code), known, name)
            for key, value in shortest(code).items():
                if value < FAR and not (key[0] == "reuse" and key[2] not in ("load", "logic")):
                    self.assertGreaterEqual(value, proven().get(key, FAR), (name, key))
            for _, node in timeline(code):
                if node.kind == "permute" and node.raw[2] & 2:
                    self.assertNotEqual((node.raw[2] >> 3) & 15, 8)

    def test_places(self):
        for address in (0x11E98000, 0x11E9C008, 0x11EFE000, 0x9A0):     # the first is in the DMA code's places
            with self.assertRaises(ValueError):
                loop.loop(address, BACK)
        for data in (0x31F00, 0x33020, 0x38000, 0x77000):
            with self.assertRaises(ValueError):
                loop.loop(AT, BACK, data)
        self.assertLessEqual(loop.FRAMES + 3*loop.FRAME_BYTES, loop.SLOTS)
        self.assertLessEqual(loop.SLOTS + loop.RING*loop.SLOT, loop.TIMES)
        self.assertLess(loop.TIMES + 8*loop.RING, 0x0BBD9000)

    def test_same_numbers_as_linux(self):
        text = (DUMP.parents[1] / "include/xc_draw.h").read_text()
        for name, value in (("FRAMES_PHYS", loop.FRAMES), ("SLOTS_PHYS", loop.SLOTS), ("TIMES_PHYS", loop.TIMES),
                            ("WORDS_PHYS", loop.WORDS), ("STRIDE", loop.STRIDE), ("SLOTS", loop.RING),
                            ("MAGIC", loop.MAGIC), ("STEP", draw.STEP), ("COUNT", draw.COUNT), ("IMAGE", draw.IMAGE),
                            ("BEFORE", draw.BEFORE), ("HALF", draw.ORIGIN)):
            found = text.split(f"#define XC_DRAW_{name} ")[1].split()[0].rstrip("u")
            self.assertEqual(int(found, 0), value, name)
        words = text.split("XC_DRAW_EVENTS,")[1].split("};")[0]
        names = ["EVENTS"] + [x.split("XC_DRAW_")[1].split(",")[0].split()[0] for x in words.split("\n") if x.strip().startswith("XC_DRAW_")]
        self.assertEqual([getattr(loop, n) for n in names], [loop.WORDS + 4*k for k in range(len(names))])

    def test_hook(self):
        core = loop.SECOND
        frame, resume = core.frame, core.resume
        # As far from the top of the idle stack as on core #0.
        self.assertEqual((0x7C4FC - frame, 0x7C4FC - resume), (0x7BDDC - FIRST.frame, 0x7BDDC - FIRST.resume))
        raw = loop.hook(0x11E98000, AT, core)
        good = {loop.ARM: 1, 0xA968: BLOCK, NESTING: 1, SAVED_SP: frame, resume: 0x240E, loop.EVENTS: 0, loop.REFUSED: 0}
        for change, taken in (({}, True), ({resume: 0x240C}, True), ({resume: 0x2410}, False), ({loop.ARM: 0}, False),
                              ({0xA968: 0x400}, False), ({NESTING: 2}, False), ({SAVED_SP: frame + 4}, False)):
            memory = good | change
            target, regs, writes, stack = idle_test.run(raw, 0x11E98000, memory)
            self.assertEqual((target, stack), (0x62A8, []))
            self.assertEqual(memory[resume] == AT, taken, change)
            self.assertEqual((memory[loop.EVENTS], memory[loop.REFUSED]), (int(taken), int(not taken)))


class Script(core1_test.Script):
    # The inherited helpers run another script here; its own cases are not repeated.
    test_full_run = test_undoes_everything_after_a_failure = None
    test_changes_nothing_when_the_start_is_not_right = test_undoes_everything_when_killed = None
    HOOK = 0x11E98000

    def go(self, hook="11E98000", slots="40", **options):
        core1_test.Script.start(self, hook="", **options).communicate()     # makes the files, then aborts
        with open(self.dir.name + "/analog_tune") as f:
            fake = f.read()
        event = "put(0x0BBDF180, get(0x0BBDF180) + 1); m['alive'] = not m['dies']"
        self.assertIn(event, fake)
        fake = fake.replace(event, """ran = get(0x0BBDF184) == 1 and not m.get('refuses')
        put(0x0BBDF180 if ran else 0x0BBDF1A0, 1); m['alive'] = not m['dies']
        if ran: put(0x0BBDF184, 2); put(0x0BBDF18C, get(0x0BBDF188)); put(0x0BBDF19C, get(0x0BBDF190))""")
        with open(self.dir.name + "/analog_tune", "w") as f:
            f.write(fake)
        env = dict(os.environ, XC_TOOLS=self.dir.name, XC_BLACKBOX=self.dir.name, XC_NAP="0.05")
        return subprocess.Popen(["sh", str(Path(__file__).with_name("xc_draw_run.sh")), hook, slots], env=env,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def undone(self, m, out):
        self.assertEqual([m["w"][x] for x in ("11FB1990", "BBDF184", "BBDF190")], [0x62A8, 0, 1], out)

    def test_draws_the_slots_once(self):
        code, out, m = self.finish(self.go())
        self.assertEqual((code, m["radio"]), (0, ["R1", "--restore"]), out)
        self.assertIn("0bbdf180 01 00 00 00 02 00 00 00 40 00 00 00 40 00 00 00", out)
        self.undone(m, out)
        at = [x for x, _ in m["log"]]
        self.assertLess(at.index(0x0BBDF19C), at.index(0x11FB1990))     # the words first, then the hook
        self.assertLessEqual(set(at), {0x11FB1990, *range(0x0BBDF180, 0x0BBDF1A4, 4)})
        self.assertEqual(set(m["pages"]), {0x11FB1000, 0x0BBDF000, 0xF900C000})

    def test_changes_nothing_when_the_start_is_not_right(self):
        for options in ({"words": {"11FB1990": self.HOOK}}, {"alive": 0}, {"hook": "11E04000"},
                        {"hook": "11E98008"}, {"slots": "0"}, {"slots": "41"}, {"slots": ""}):
            code, out, m = self.finish(self.go(**options))
            self.assertNotEqual(code, 0)
            self.assertIn("ABORT", out)
            self.assertEqual((m["log"], m["radio"]), ([], []))

    def test_undoes_everything_after_a_failure(self):
        for options in ({"tune_fails": 1}, {"dies": 1}, {"refuses": 1}):
            code, out, m = self.finish(self.go(**options))
            self.assertEqual((code, m["radio"][-1]), (1, "--restore"), out)
            self.undone(m, out)

    def test_undoes_everything_when_killed(self):
        process = self.go()
        for _ in range(400):
            time.sleep(0.01)
            try:
                with open(self.dir.name + "/mem") as f:
                    if core1_test.json.load(f)["radio"]:
                        break
            except ValueError:
                pass
        process.send_signal(signal.SIGTERM)
        _, out, m = self.finish(process)
        self.undone(m, out)
        self.assertEqual(m["radio"][-1], "--restore")


# First slot, how many, and with pauses of the radio: a stretch with rows to copy.
COPIES = 665, 24, 1

if __name__ == "__main__":
    unittest.main()
