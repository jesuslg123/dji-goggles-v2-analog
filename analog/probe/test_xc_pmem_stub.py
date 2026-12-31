# SPDX-License-Identifier: GPL-2.0-only
"""Runs the program memory copy stub with a small model of the program DMA."""
import struct
import unittest

import xc_bench_stub as stub
import xc_idle_stub as idle
import xc_pmem_stub as pmem
from test_xc_bench_stub import lines
from test_xc_idle_stub import ready, run

LOOP, SOURCE = 0x11EC8000, 0x11ECA000


class Dma:
    def __init__(self, busy):
        self.regs, self.busy = {pmem.SOURCE: 1, pmem.TARGET: 2, pmem.CONTROL: 0}, busy
        self.order, self.copies = [], []

    def read(self, register):
        if register == pmem.CONTROL and self.copies and self.busy:
            self.busy -= 1
            return pmem.BUSY | pmem.SIZE
        return self.regs[register]

    def write(self, register, value):
        self.order.append(register)
        self.regs[register] = value
        if register == pmem.CONTROL:
            self.copies.append((self.regs[pmem.SOURCE], self.regs[pmem.TARGET], value))
            self.regs[register] = 0


class Copy(unittest.TestCase):
    def test_one_copy_then_back_to_the_stock_loop(self):
        dma, memory = Dma(2), ready()
        out, _, writes, stack = run(pmem.loop(LOOP, SOURCE, 0x24000), LOOP, memory, core=dma)
        self.assertEqual((out, stack), (0x2582, []))
        self.assertEqual(dma.copies, [(SOURCE, 0x24000, 80)])
        self.assertEqual(dma.order, [pmem.SOURCE, pmem.TARGET, pmem.CONTROL])
        self.assertEqual((memory[idle.LOOPS], memory[idle.DONE]), (1, 1))
        words = [memory[pmem.REPORT + 4*k] for k in range(pmem.WORDS)] + [0]
        seen = pmem.report(struct.pack(f"<{len(words)}I", *words))
        self.assertEqual(seen["before"], (1, 2, 0))
        self.assertEqual(seen["polls"], (pmem.BUSY | 80,)*2 + (0,)*4)
        self.assertEqual(seen["after"], (SOURCE, 0x24000))
        self.assertLessEqual({a for a, _ in writes},
                             {idle.LOOPS, idle.DONE}
                             | {pmem.REPORT + 4*k for k in range(pmem.WORDS)})

    def test_only_free_program_memory(self):
        for target in (0, 0x39D0, 0x231C0, 0x23FF0, 0x24008, 0x2FFC0, 0x30000, 0x11E50000):
            with self.assertRaises(ValueError):
                pmem.loop(LOOP, SOURCE, target)
        with self.assertRaises(ValueError):
            pmem.loop(LOOP, 0x0B6E0000, 0x24000)

    def test_call_runs_the_copy_once(self):
        calls, memory = [], ready()
        out, _, writes, stack = run(pmem.call(LOOP, 0x24000), LOOP, memory,
                                    call=lambda target, *_: calls.append(target))
        self.assertEqual((out, stack, calls), (0x2582, [], [0x24000]))
        self.assertEqual({a for a, _ in writes}, {idle.LOOPS, idle.DONE})
        with self.assertRaises(ValueError):
            pmem.call(LOOP, 0x23200)

    def test_payload_would_only_write_its_mark(self):
        code = lines(pmem.payload())
        self.assertEqual(len(code), 5)
        self.assertEqual(code[:3], [stub.mov(pmem.PROOF, 3), stub.mov(pmem.MARK, 2),
                                    stub.store(2, 3)])
        self.assertEqual(code[3].hex().upper(), pmem.RETURN)


if __name__ == "__main__":
    unittest.main()
