# SPDX-License-Identifier: GPL-2.0-only
"""Runs the idle-task stubs in a small interpreter of the forms they use."""
import unittest

import xc_bench_stub as stub
import xc_idle_stub as idle
from test_xc_bench_stub import lines
from xc_dma_stub import DIFFERENT, LOAD_HALF, LOAD_WORD, branch_if

HOOK, LOOP = 0x11EEC000, 0x11EED000
PUSH = {0x5C80 + r: f"r{r}" for r in range(8)} | {0x5C90: "ret", 0x5CB0: "a0"}
POP = {0x5C00 + r: f"r{r}" for r in range(8)} | {0x5C10: "ret"}


def field(raw):
    return [int.from_bytes(raw[i:i+2], "big") for i in range(0, 8, 2)]


def run(raw, base, memory, steps=100000, poke=None, call=None, core=None):
    """Return (where it jumped out, registers, writes, stack).

    core: object with read(register) and write(register, value) for core registers."""
    code, at = lines(raw), 0
    regs = {name: 0x1000 + k for k, name in enumerate([*PUSH.values()])}
    writes, stack, flag, masked, modes = [], [], False, False, []
    known_modes = [raw.hex().upper() for raw in stub.cells(stub.MODES)]
    for step in range(steps):
        if poke:
            poke(step, memory)
        line = code[at]
        at += 1
        word = int.from_bytes(line[:2], "big")
        text = line.hex().upper()
        if len(line) == 8:
            a, b, c, d = field(line)
            if c & 0xfffe == 0xb3b4:
                regs[f"r{d & 7}"] = (a & 15) << 28 | b << 12 | (c & 1) << 11 | d >> 5
                continue
            target = b << 15 | (c & 31) << 10 | d >> 6
            if line == stub.jump(target):
                assert not masked, "left with interrupts off"
                return target, regs, writes, stack
            if call and line == stub.jump(target, call=True):
                call(target, [regs[f"r{r}"] for r in range(8)], masked, modes)
                # A call may change every register.
                regs = dict.fromkeys(regs, 0xBAD)
                continue
            assert line == branch_if(target), text
            if flag:
                assert (target - base) % 16 == 0 and 0 <= target - base < 16*len(code)
                at = (target - base) // 16
        elif text in (idle.INTERRUPTS_OFF, idle.INTERRUPTS_ON):
            masked, modes = text == idle.INTERRUPTS_OFF, []
        elif text in known_modes:
            modes.append(text)
        elif text == LOAD_WORD:
            regs["r2"] = memory[regs["r3"]]
        elif text == LOAD_HALF:
            regs["r2"] = memory[regs["r7"]]
        elif text in (idle.SAME, DIFFERENT):
            flag = (regs["r2"] == regs["r4"]) == (text == idle.SAME)
        elif core and text == "B3B8A001":
            regs["r0"] = core.read(regs["r1"])
        elif core and text == "B3B9A040":
            core.write(regs["r2"], regs["r0"])
        elif text == "4218":
            regs["a0"] = memory[regs["r3"]]
        elif text == "89E90010":
            regs["a0"] += 1
        elif text == idle.COPY_COUNT:
            regs["r2"] = regs["a0"]
        elif text == "B3A85083":
            flag = regs["r3"] != regs["r4"]
        elif text == "5E5A":
            writes.append((regs["r3"], regs["r2"]))
            regs["r3"] += 4
        elif text in ("4818", "5E1A", "5E18"):
            value = regs[{"4818": "a0", "5E1A": "r2", "5E18": "r0"}[text]]
            memory[regs["r3"]] = value
            writes.append((regs["r3"], value))
        elif text == "8735001E":
            regs["a0"] = stack.pop()
        elif word in PUSH:
            stack.append(regs[PUSH[word]])
        elif word in POP:
            regs[POP[word]] = stack.pop()
        else:
            raise AssertionError(text)
    raise AssertionError("did not finish")


def ready(**change):
    names = {"arm": idle.ARM, "task": idle.TASK, "nesting": idle.NESTING,
             "sp": idle.SAVED_SP, "resume": idle.RESUME}
    memory = {idle.ARM: 1, idle.TASK: 0x2F0, idle.NESTING: 1, idle.SAVED_SP: 0x7B6E0,
              idle.RESUME: 0x2582, idle.TICKS: 0, idle.REFUSED: 0, idle.LOOPS: 0,
              idle.STOP: 0, idle.DONE: 0}
    return memory | {names[k]: v for k, v in change.items()}


class Hook(unittest.TestCase):
    def setUp(self):
        self.raw = idle.hook(HOOK, LOOP)

    def test_takes_over_once(self):
        for pc in (0x2582, 0x2584):
            memory = ready(resume=pc)
            before = {name: 0x1000 + k for k, name in enumerate([*PUSH.values()])}
            out, regs, writes, stack = run(self.raw, HOOK, memory)
            self.assertEqual((out, regs, stack), (stub.STOCK, before, []))
            self.assertEqual(writes, [(idle.ARM, 2), (idle.RESUME, LOOP), (idle.TICKS, 1)])
            self.assertEqual(run(self.raw, HOOK, memory)[2], [(idle.REFUSED, 1)])

    def test_refuses_anything_unexpected(self):
        for change in ({"arm": 0}, {"arm": 2}, {"task": 0x33C}, {"nesting": 2},
                       {"sp": 0x7B6E4}, {"resume": 0x2580}, {"resume": LOOP},
                       {"resume": 0x220F8}, {"resume": 0}):
            out, _, writes, stack = run(self.raw, HOOK, ready(**change))
            self.assertEqual((out, writes, stack), (stub.STOCK, [(idle.REFUSED, 1)], []))


class Kernel(unittest.TestCase):
    KERNEL = 0x11E80000
    POINTERS = [0x77000 + 32*k for k in range(8)]

    def test_every_pass_calls_it_with_interrupts_off(self):
        calls = []
        body = idle.kernel_call(self.KERNEL, self.POINTERS)
        memory = ready()
        out = run(idle.loop(LOOP, 7, body), LOOP, memory,
                  call=lambda *seen: calls.append(seen))[0]
        modes = [raw.hex().upper() for raw in stub.cells(stub.MODES)]
        self.assertEqual(calls, [(self.KERNEL, self.POINTERS, True, modes)]*7)
        self.assertEqual((out, memory[idle.LOOPS], memory[idle.DONE]), (0x2582, 7, 1))

    def test_refuses_the_slow_cache_layout(self):
        kernel = (0x11E60000, 4976)
        with self.assertRaises(ValueError):         # 10.3 us per pass
            idle.check_cache(kernel, (0x11E69000, 576))
        idle.check_cache(kernel, (0x11E6D000, 576))     # 5.9 us per pass

    def test_only_from_the_ddr_window(self):
        for kernel in (0x23200, 0x39D4, self.KERNEL + 8):
            with self.assertRaises(ValueError):
                idle.kernel_call(kernel, self.POINTERS)
        with self.assertRaises(ValueError):
            idle.kernel_call(self.KERNEL, self.POINTERS[:7])


class Loop(unittest.TestCase):
    def test_stops_at_its_own_limit(self):
        memory = ready()
        out, _, writes, stack = run(idle.loop(LOOP, 25), LOOP, memory)
        self.assertEqual((out, stack), (0x2582, []))
        self.assertEqual((memory[idle.LOOPS], memory[idle.DONE]), (25, 1))
        self.assertEqual({a for a, _ in writes}, {idle.LOOPS, idle.DONE})

    def test_stops_when_linux_asks(self):
        def poke(step, memory):
            if step == 500:
                memory[idle.STOP] = 1
        memory = ready()
        out = run(idle.loop(LOOP, idle.MAX_LOOPS), LOOP, memory, poke=poke)[0]
        self.assertEqual((out, memory[idle.DONE]), (0x2582, 1))
        self.assertLess(memory[idle.LOOPS], 60)

    def test_uses_no_stack_and_no_calls(self):
        for line in lines(idle.loop(LOOP, 1000)):
            self.assertNotIn(int.from_bytes(line[:2], "big"), {**PUSH, **POP})

    def test_limits(self):
        for address, limit in ((0x23200, 1), (LOOP + 8, 1), (LOOP, 0),
                               (LOOP, idle.MAX_LOOPS + 1), (0x11EFFFF0, 1)):
            with self.assertRaises(ValueError):
                idle.loop(address, limit)
        with self.assertRaises(ValueError):
            idle.hook(HOOK, 0x2582)


if __name__ == "__main__":
    unittest.main()
