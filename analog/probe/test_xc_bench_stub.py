# SPDX-License-Identifier: GPL-2.0-only
"""Checks the hook stubs: byte layout, guards and buffer placement."""
import hashlib
import unittest

import xc_bench_stub as stub
import xc_native_dual as dual
import xc_native_short as short
from xc_packets import NOP


def lines(raw):
    """Undo the fetch order and drop the NOP fill."""
    out = []
    for i in range(0, len(raw), 16):
        line = raw[i:i+16][::-1]
        while line[:2] == NOP:
            line = line[2:]
        out.append(line)
    return out


class Stub(unittest.TestCase):
    def test_matches_the_wrapper_that_ran_on_hardware(self):
        # Same save, mode, pointer, call and restore lines as the 16-call
        # wrapper of 2026-12-27, whose layout had no spill guards.
        layout = (0, 0x400, 0xB60, 0xB00, 0xE80, 0xF00, 0xFA0, 0x1040)
        packets = stub.cells(stub.SAVE) + stub.cells(stub.MODES)
        for _ in range(16):
            packets += [stub.mov(0x0B6E0000 + o, r) for r, o in enumerate(layout)]
            packets.append(stub.jump(0x11E50000, call=True))
        packets += stub.cells(stub.RESTORE) + [stub.jump(stub.STOCK)]
        digest = hashlib.sha256(stub.image(packets)).hexdigest()
        self.assertEqual(digest, "6a5808206971460d374d2c190d0b08ddb585da372d91f9366746406e4a1ecb3d")

    def test_ends_in_the_stock_handler(self):
        for raw in (stub.config(), stub.bench(0x11E50000, 0x77000, 1)):
            self.assertEqual(lines(raw)[-1], bytes.fromhex("f80000009b2e751f"))
            self.assertFalse(len(raw) % 16)

    def test_flag_brackets_the_calls(self):
        got = lines(stub.bench(0x11E50000, 0x0B6E0000, 4))
        call = stub.jump(0x11E50000, call=True)
        up, down = stub.mov(1, 2), stub.mov(0, 2)
        self.assertEqual(got.count(call), 4)
        self.assertLess(got.index(up), got.index(call))
        last = len(got) - 1 - got[::-1].index(call)
        self.assertLess(last, got.index(down, last))

    def test_config_only_reads_core_registers(self):
        got = lines(stub.config())
        self.assertEqual(got.count(bytes.fromhex("b3b8a001")), len(stub.CONFIG))
        self.assertFalse([raw for raw in got if raw[:2] == bytes.fromhex("b3b9")])

    def test_guards(self):
        for kernel, data, calls in (
                (0x00000000, 0x77000, 1),       # program memory
                (0x00023200, 0x77000, 1),
                (0x11E4FFF0, 0x77000, 1),       # below the used DDR window
                (0x11E50008, 0x77000, 1),       # not on a fetch line
                (0x11E50000, 0x7F000, 1),       # past the end of data memory
                (0x11E50000, 0xFAD76780, 1),    # radio memory
                (0x11E50000, 0x0B6DA000, 1),    # live header
                (0x11E50000, 0x77000, 16)):     # rebooted the goggles
            with self.assertRaises(ValueError):
                stub.bench(kernel, data, calls)

    def test_layout_keeps_spill_guards(self):
        sizes = {0: 1024, 1: 1664, 3: 96, 2: 768, 4: 128, 5: 160, 6: 160, 7: 128}
        spans = sorted((stub.LAYOUT[r], n, r) for r, n in sizes.items())
        ends = [start for start, _, _ in spans[1:]] + [stub.LAYOUT_SIZE]
        for (start, size, reg), limit in zip(spans, ends):
            guard = 32 if reg in (2, 4, 6, 7) else 0
            self.assertLessEqual(start + size + guard, limit, f"r{reg}")
        full = stub.buffers(bytes(1024), bytes(1664), bytes(96), bytes(160))
        self.assertEqual(len(full), stub.LAYOUT_SIZE)
        with self.assertRaises(ValueError):
            stub.buffers(b"", bytes(1664), bytes(96), bytes(160))

    def test_dual_buffers(self):
        # Loads and stores of unit 1 reach 32 bytes past each buffer.
        sizes = {0: 1024, 2: dual.WORK_SIZE, 4: 64, 5: dual.STATE_SIZE,
                 6: dual.STATE_SIZE, 7: 128}
        spans = sorted((stub.DUAL[r], n) for r, n in sizes.items())
        ends = [start for start, _ in spans[1:]] + [stub.DUAL_SIZE]
        for (start, size), limit in zip(spans, ends):
            self.assertLessEqual(start + size + 32, limit)
        first = (0, 0, 0, 0, 0, 32, 0, 0)
        got = stub.dual_pointers(0x77000, 0x25580, first)
        self.assertEqual(got[:3] + got[5:6], [0x77000, 0x25580, 0x77440, 0x77F60])
        for data, table in ((0x77000, 0x78000), (0x7F000, 0x25580),
                            (0x77000, 0x7FF00), (0x77000, 0xF9200000)):
            with self.assertRaises(ValueError):
                stub.dual_pointers(data, table, first)

    def test_short_buffers(self):
        code, table, first = short.build(True)
        sizes = {0: 1024, 1: len(table), 4: 64, 5: dual.STATE_SIZE, 7: 128}
        spans = sorted((stub.SHORT[r], n) for r, n in sizes.items())
        ends = [start for start, _ in spans[1:]] + [stub.SHORT_SIZE]
        for (start, size), limit in zip(spans, ends):
            self.assertLessEqual(start + size + 32, limit)
        self.assertLessEqual(dual.WORK_SIZE + 32, stub.SHORT_WORK_SIZE)
        # Both fit in the two areas watched on the goggles.
        self.assertLessEqual(stub.SHORT_SIZE, 0x1480)
        self.assertLessEqual(stub.SHORT_WORK_SIZE, 0x26060 - 0x25580)
        got = stub.short_pointers(0x77000, 0x25580, first)
        self.assertEqual(got, [0x77CE0 + first[0], 0x77000 + first[1], 0x25580 + first[2],
                               0x25580 + first[3], 0x78320 + first[4], 0x78100 + first[5],
                               0x78100 + first[6], 0x78380 + first[7]])
        for data, work in ((0x77000, 0x78000), (0x7F000, 0x25580), (0x77000, 0x7FF00)):
            with self.assertRaises(ValueError):
                stub.short_pointers(data, work, first)


if __name__ == "__main__":
    unittest.main()
