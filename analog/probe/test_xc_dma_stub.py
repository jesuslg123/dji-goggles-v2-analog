# SPDX-License-Identifier: GPL-2.0-only
"""Checks the DMA timing stubs by walking them line by line."""
import unittest

import xc_bench_stub as stub
import xc_dma_stub as dma
from test_xc_bench_stub import lines

AT, DDR, DTCM, RING = 0x11ED0000, 0x0B6E0000, 0x77000, 0xFAD76780


def walk(raw, task=dma.IDLE, nesting=1):
    """Follow the stub. Returns its calls, stores and stack balance."""
    memory = {dma.TASK: task, dma.NESTING: nesting}
    regs, code, at = {}, lines(raw), 0
    calls, stores, stack, different, size = [], [], [], False, None
    call = {stub.jump(t, call=True): t for t in (dma.START, dma.WAIT)}
    while True:
        line = code[at]
        at += 1
        if line == stub.jump(stub.STOCK):
            return calls, stores, stack
        if line[0] == 0xf8 and line[4:6] in (b"\xb3\xb4", b"\xb3\xb5"):
            words = [int.from_bytes(line[i:i+2], "big") for i in range(0, 8, 2)]
            regs[words[3] & 7] = ((words[0] & 15) << 28 | words[1] << 12
                                  | (words[2] & 1) << 11 | words[3] >> 5)
        elif line.hex().upper() == dma.LOAD_WORD:
            regs[2] = memory[regs[3]]
        elif line.hex().upper() == dma.LOAD_HALF:
            regs[2] = memory[regs[7]]
        elif line.hex().upper() == dma.DIFFERENT:
            different = regs[2] != regs[4]
        elif len(line) == 8 and line[4] == 0x9b and line[7] & 63 == 0x14:
            target = (line[2] << 8 | line[3]) << 15 | (line[5] & 31) << 10 | (line[6] << 8 | line[7]) >> 6
            if different:
                at = (target - AT) // 16
        elif line.hex().upper() == dma.SIZE_ARG:
            size = regs[0]
        elif line in call:
            calls.append((call[line], regs.get(0), regs.get(1), size)
                         if call[line] == dma.START else (call[line],))
        elif line == stub.store(2, 3):
            stores.append((regs[3], regs[2]))
        elif line[0] == 0x5c and len(line) == 2:
            name = line[1]
            if name in range(0x80, 0x88) or name in (0x90, 0xb0):
                stack.append(name & 0x7f)
            else:
                if stack.pop() != name:
                    raise AssertionError("pushes and pops do not match")
        elif line.hex() == "8735001e":      # LS0.pop{dw} a0
            if stack.pop() != 0x30:
                raise AssertionError("pushes and pops do not match")
        elif line.hex() not in ("4218", "89e90010", "4818"):
            raise AssertionError(line.hex())


class Dma(unittest.TestCase):
    def test_branch_matches_the_stock_encoding(self):
        # SQ.br{nt} 0x2BAC,?prg0 at 0x2AB6 of the stock image.
        self.assertEqual(dma.branch_if(0x2BAC).hex(), "f80000009b0aeb14")

    def test_copies_when_idle(self):
        got = walk(dma.copy(AT, DDR, DTCM, 1024, 4))
        # The stock routine takes the target first.
        one = [(dma.START, DTCM, DDR, 1024), (dma.WAIT,)]
        self.assertEqual(got[0], [(dma.WAIT,)] + one*4)
        self.assertEqual(got[1], [(stub.MAILBOX, 1), (stub.MAILBOX, 0)])
        self.assertEqual(got[2], [])

    def test_the_ring_is_only_a_source(self):
        starts = [c for c in walk(dma.copy(AT, RING, DTCM, 256, 4))[0]
                  if c[0] == dma.START]
        self.assertEqual(starts, [(dma.START, DTCM, RING, 256)]*4)

    def test_does_nothing_unless_idle_was_interrupted(self):
        raw = dma.copy(AT, DDR, DTCM, 256, 1)
        for state in ({"task": 0x33C}, {"nesting": 2}, {"task": 0x33C, "nesting": 2}):
            self.assertEqual(walk(raw, **state), ([], [], []))

    def test_only_allowed_copies(self):
        for source, target in ((DDR, DTCM), (RING, DTCM), (DTCM, DDR)):
            dma.check_copy(source, target, 1024)
        for source, target, size in (
                (DTCM, RING, 256),              # never write radio memory
                (DDR, RING, 256), (DDR, DDR, 256),
                (0xFAF00000, DTCM, 256),        # reboots from Linux
                (0xFADD0780, DTCM, 256),        # past the ring
                (0xFAD76000, DTCM, 256),        # before it
                (0x10420000, DTCM, 256),
                (DDR, 0x00000000, 256), (DDR, 0x25580, 256),
                (DDR, 0x78000, 1024),           # could spill past the free area
                (DDR, DTCM, 4096), (DDR + 4, DTCM, 256)):
            with self.assertRaises(ValueError, msg=f"{source:x} {target:x} {size}"):
                dma.check_copy(source, target, size)

    def test_limits(self):
        for args in ((0x23200, 1), (AT + 8, 1), (AT, 0), (AT, 5), (0x11EFFF00, 1)):
            with self.assertRaises(ValueError):
                dma.copy(args[0], DDR, DTCM, 256, args[1])

    def test_register_stub_only_reads(self):
        got = lines(dma.registers())
        self.assertEqual(got.count(bytes.fromhex("b3b8a001")), 3)
        self.assertFalse([raw for raw in got if raw[:2] == bytes.fromhex("b3b9")])
        self.assertEqual(got[-1], stub.jump(stub.STOCK))


if __name__ == "__main__":
    unittest.main()
