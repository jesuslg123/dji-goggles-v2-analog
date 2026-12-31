#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The test that draws a line on the second XC4500: its hook packet by packet, and its script."""
import os
import random
import signal
import struct
import subprocess
import time
import unittest

import test_xc_core1 as base
import test_xc_line_draw as T
import xc_bench_stub as bench
import xc_line_draw as draw
import xc_line_stub as stub
from test_xc_bench_stub import lines
from xc_idle_stub import LOAD_WORD
from xc_native_image import hw_image
from xc_simulate import run

HERE = os.path.dirname(os.path.abspath(__file__))
HOOK = 0x11E90000


def fixed(seed=7):
    """A line of noise with settings that keep many different values."""
    rng = random.Random(seed)
    job = T.settings(rng) | dict(blank=-9000, gain=400, scale_cb=3500, scale_cr=3500, comb=True)
    return job, T.line(rng, "noise")


def inputs(job, samples):
    numbers = {n: job[n] for n in draw.NAMES if n in job} | {"comb": -1 if job["comb"] else 0}
    numbers["sin8"], numbers["cos8"] = T.sincos15(8*T.TURN & 0xffffffff)
    starts = [T.phasors(job["phase"] + at*T.TURN) for at in (0, draw.RESEED)]
    return bytes(draw.buffer(numbers, starts, samples[32 - draw.BEFORE:], bytes(64*12))) + draw.assemble()[1]


def play(raw, address, memory, data=stub.DATA):
    """Interpret the hook; the routines run in the packet simulator. Returns (memory, stamps, writes)."""
    code = {hw_image(c): c for c, _ in draw.assemble()[0].values()}
    regs, stamps, writes, clock = {}, {}, [], 1000
    todo = lines(raw)
    save, modes, restore = (bench.cells(x) for x in (bench.SAVE, bench.MODES, bench.RESTORE))
    head = len(save) + len(modes)
    assert todo[:head] == save + modes
    for line in todo[head:]:
        at = None
        if len(line) == 8:
            a, b, c, d = struct.unpack(">4H", line)
            if c & 0xfffe == 0xb3b4:
                regs[d & 7] = (a & 15) << 28 | b << 12 | (c & 1) << 11 | d >> 5
                assert line == bench.mov(regs[d & 7], d & 7)
                continue
            at = b << 15 | (c & 31) << 10 | d >> 6
            assert line == bench.jump(at, call=True), line.hex()
            image = next(i for i in code if raw[at - address:at - address + len(i)] == i)
            memory = run(code[image], memory, layout=[regs[r] - data for r in range(8)])
            regs, clock = {}, clock - 20
        elif line == bytes.fromhex(LOAD_WORD):
            assert regs[3] == stub.TIMER
            regs[2] = clock
        elif line == bench.store(2, 3):
            stamps[regs[3]] = regs[2]
        else:
            break
    tail = restore + bench.count(stub.COUNTER) + [bench.jump(stub.STOCK)]
    k = todo.index(line)
    assert todo[k:k + len(tail)] == tail
    return memory, stamps


class Hook(unittest.TestCase):
    def test_draws_the_same_line_twice(self):
        job, samples = fixed()
        raw, before = stub.hook(HOOK), inputs(job, samples)
        after, stamps = play(raw, HOOK, before)
        reference = T.Reference()
        self.addCleanup(reference.dir.cleanup)
        for _ in range(stub.PASSES):
            want = reference.line(job, samples)
        self.assertEqual((draw.pixels(after, draw.LUMA), draw.pixels(after, draw.COLOR)), want)
        self.assertGreater(len(set(want[0])), 100)
        self.assertGreater(len(set(want[1])), 100)
        self.assertEqual(after[draw.SIZE:], before[draw.SIZE:])
        _, first, end = stub.layout(stub.DATA, len(before) - draw.SIZE)
        self.assertEqual(sorted(stamps), list(range(first, end, 4)))
        self.assertEqual(len(stamps), 13)
        self.assertGreaterEqual(first, stub.DATA + len(before) + 64)

    def test_the_second_pass_is_seen(self):
        """The colour is averaged with the line before, so one pass gives other bytes than two."""
        job, samples = fixed()
        memory = inputs(job, samples)
        seen = []
        for _ in range(3):
            for code, first in draw.assemble()[0].values():
                memory = run(code, memory, layout=[f + draw.SIZE*(r == 1) for r, f in enumerate(first)])
            seen.append(draw.pixels(memory, draw.COLOR))
        self.assertNotEqual(seen[0], seen[1])
        self.assertEqual(seen[1], seen[2])      # so a hook that runs twice gives the same bytes

    def test_places(self):
        for address, data in ((0x11E90008, stub.DATA), (0x11EFE000, stub.DATA), (0x9A0, stub.DATA),
                              (HOOK, 0x31F00), (HOOK, 0x33020), (HOOK, 0x37000), (HOOK, 0x77000)):
            with self.assertRaises(ValueError):
                stub.hook(address, data)


class Script(base.Script):
    # The inherited helpers run another script here; its own cases are not repeated.
    test_full_run = test_undoes_everything_after_a_failure = None
    test_changes_nothing_when_the_start_is_not_right = test_undoes_everything_when_killed = None

    def go(self, hook='11E90000', **options):
        base.Script.start(self, hook='', **options).communicate()     # makes the files, then aborts
        env = dict(os.environ, XC_TOOLS=self.dir.name, XC_BLACKBOX=self.dir.name, XC_NAP='0.05')
        return subprocess.Popen(['sh', HERE + '/xc_line_run.sh', hook], env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def test_runs_the_hook_once(self):
        code, out, m = self.finish(self.go())
        self.assertEqual((code, m['radio']), (0, ['R1', '--restore']), out)
        self.assertIn('ran entry=a8 62 00 00 counter=01 00 00 00', out)
        self.assertEqual(m['log'], [[0x0BBDF180, 0], [0x11FB1990, HOOK]] + [[0x11FB1990, 0x62A8]]*2)
        self.assertEqual(set(m['pages']), {0x11FB1000, 0x0BBDF000, 0xF900C000})

    def test_changes_nothing_when_the_start_is_not_right(self):
        for options in ({'words': {'11FB1990': HOOK}}, {'alive': 0}, {'hook': '11E04000'}, {'hook': '11E90008'}):
            code, out, m = self.finish(self.go(**options))
            self.assertNotEqual(code, 0)
            self.assertIn('ABORT', out)
            self.assertEqual((m['log'], m['radio']), ([], []))

    def test_undoes_everything_after_a_failure(self):
        for options in ({'tune_fails': 1}, {'dies': 1}):
            code, out, m = self.finish(self.go(**options))
            self.assertEqual((code, m['w']['11FB1990'], m['radio'][-1]), (1, 0x62A8, '--restore'), out)

    def test_undoes_everything_when_killed(self):
        process = self.go()
        for _ in range(400):
            time.sleep(0.01)
            try:
                with open(self.dir.name + '/mem') as f:
                    if base.json.load(f)['log']:
                        break
            except ValueError:
                pass
        process.send_signal(signal.SIGTERM)
        _, out, m = self.finish(process)
        self.assertEqual(m['w']['11FB1990'], 0x62A8, out)


if __name__ == '__main__':
    unittest.main()
