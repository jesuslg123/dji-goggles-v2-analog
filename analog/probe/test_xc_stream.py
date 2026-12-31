# SPDX-License-Identifier: GPL-2.0-only
"""Checks the stream model, and that the kernel allows the design's shortcuts."""
from random import Random
import unittest
from unittest.mock import patch

import xc_native_short as short
import xc_simulate
from xc_bench_stub import SHORT, SHORT_SIZE, SHORT_WORK_SIZE
from xc_native_reorder import _inputs, _outputs
from xc_native_schedule import describe
from xc_packets import NOP, flow, transfer
from xc_stream import CHUNK_US, SLOT_CHUNKS, Model, chunks, simulate

LAST_IQ = 103       # last packet that reads the IQ buffer


class Stream(unittest.TestCase):
    def test_idle_core_only_adds_the_work_time(self):
        model = Model(stock_load=0)
        lost, total, worst = simulate(model, 100)
        self.assertEqual((lost, total), (0, 5*17*SLOT_CHUNKS))
        self.assertAlmostEqual(worst, model.lag_chunks*CHUNK_US + model.work_us, 3)

    def test_deadline_is_three_slots_or_the_restart(self):
        got = list(chunks(Model(), 20000))
        self.assertEqual(len(got), 17*SLOT_CHUNKS)
        self.assertAlmostEqual(got[0][2], 3000)
        self.assertAlmostEqual(got[15*SLOT_CHUNKS][2], 20000)   # slot 0 again

    def test_design_loses_nothing(self):
        for seed in range(10):
            self.assertEqual(simulate(Model(), 500, seed)[0], 0)

    def test_overload_loses_chunks(self):
        self.assertGreater(Model(kernel_us=9).load, 1)
        self.assertGreater(simulate(Model(kernel_us=9), 500)[0], 0)

    def test_slow_dma_becomes_the_limit(self):
        self.assertAlmostEqual(Model(dma_mb_s=123).work_us, 1152/123 + 0.3)


class Kernel(unittest.TestCase):
    def setUp(self):
        self.code, self.table, self.first = short.build(True)

    def buffer(self):
        data = bytearray(SHORT_SIZE)
        data[SHORT[0]:SHORT[0]+1024] = Random(7).randbytes(1024)
        data[SHORT[1]:SHORT[1]+len(self.table)] = self.table
        layout = [(0 if off is None else SHORT_WORK_SIZE + off) + start
                  for off, start in zip(SHORT, self.first)]
        return bytes(SHORT_WORK_SIZE) + bytes(data), layout

    def test_iq_buffer_is_free_early(self):
        reads = [i for i, raw in enumerate(flow(self.code))
                 if raw[0] == 0xc7 and transfer(raw)[1] == 0]
        self.assertEqual(reads[-1], LAST_IQ)

    def test_the_stock_trap_restores_every_register(self):
        # The trap exit at 0x10DE pops vi0-vi11, vo0-vo3 and vc0.
        saved = {f"vi{k}" for k in range(12)} | {f"vo{k}" for k in range(4)} | {"vc0"}
        used = set()
        for raw in flow(self.code):
            if raw != NOP and raw[0] != 0xd8:
                node = describe(raw)
                used |= {str(r) for r in (*_inputs(node), *_outputs(node))}
        self.assertEqual({r for r in used if r[0] == "v"} - saved, set())

    def test_an_interrupt_cannot_change_the_result(self):
        # An interrupt lets every pending result land at once. The output must
        # not depend on reading a register before its new value arrives.
        memory, layout = self.buffer()
        want = xc_simulate.run(self.code, memory, layout=layout)
        now = {k: 1 for k in xc_simulate.LATENCY}
        with patch.dict(xc_simulate.LATENCY, now):
            got = xc_simulate.run(self.code, memory, slow={}, layout=layout)
        self.assertEqual(got, want)


if __name__ == "__main__":
    unittest.main()
