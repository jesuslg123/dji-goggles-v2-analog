# SPDX-License-Identifier: GPL-2.0-only
"""Host regressions for service accounting and RF transition analysis."""
from contextlib import redirect_stdout
import gzip
from io import StringIO
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import cpu_share
import rf_trace
import x164_watch


def task(pid, start, user, system):
    fields = ['S'] + ['0'] * 19
    fields[11], fields[12], fields[19] = map(str, (user, system, start))
    return f"{pid} (test ) task) {' '.join(fields)}\n"


class DebugTest(unittest.TestCase):
    def test_accounting(self):
        before = 'cpu  10 0 30 60 0 0 0 0 0 0\n' + task(8, 1, 1, 3) + task(9, 2, 0, 0)
        after = 'cpu  40 0 40 120 0 0 0 0 30 0\n' + task(8, 1, 10, 4) + task(9, 99, 22, 1)
        out = StringIO()
        with redirect_stdout(out):
            cpu_share.report(cpu_share.parse(before+'42.35 22.00\n'+after))
        self.assertIn('non-idle 40.00%  matched 1  unattributed 30.00%', out.getvalue())
        self.assertIn('10.00%      8 test ) task', out.getvalue())
        with self.assertRaises(ValueError):
            cpu_share.report(cpu_share.parse(after+before))

    def test_thread_snapshot(self):
        script = cpu_share.thread_snapshot(537)
        self.assertIn('/proc/537/task/[0-9]*/stat', script)
        self.assertNotIn('/proc/[0-9]*/stat', script)
        with self.assertRaises(ValueError):
            cpu_share.thread_snapshot(-1)

    def test_x164_landmarks(self):
        # Synthetic address, prefix and immediate, not a firmware excerpt.
        ptr = 0x12345abc
        pair = struct.pack('>II', 0xf8000000 | (ptr >> 12),
                           0x97b40000 | ((ptr & 4095) << 5) | 3)
        self.assertEqual(list(x164_watch.string_refs(pair, 8, {ptr: b'test'})), [(8, ptr)])
        self.assertEqual(list(x164_watch.string_refs(pair[:-1], 8, {ptr: b'test'})), [])
        self.assertEqual(x164_watch.compare(0x89d75410), (81, 4, 0))
        self.assertIsNone(x164_watch.compare(0))

    def test_stale_watch_payload(self):
        dump = bytearray(65536)
        struct.pack_into('<BBH', dump, 0xe5b0, 1, 4, 2472)
        out = StringIO()
        with redirect_stdout(out):
            x164_watch.snapshot(dump)
        self.assertNotIn('candidate type 81:', out.getvalue())
        struct.pack_into('<I', dump, 0xe5a8, 81)
        with redirect_stdout(out):
            x164_watch.snapshot(dump)
        self.assertIn('candidate type 81: flag=1 bw=4 nf=2472', out.getvalue())

    def test_x164_copies(self):
        block = bytearray(rf_trace.SLICE)
        struct.pack_into('<HHH', block, 0xd2a, 2473, 4, 1)
        for pos in (0x1a04, 0x1a5a, 0x1d68):
            struct.pack_into('<H', block, pos, 2473)
        for pos in (0x1a52, 0x1aac):
            struct.pack_into('<H', block, pos, 4)
        self.assertEqual(x164_watch.state(block), (0, 2473, 4, 1, True, True))
        block[0x1a52] = 3
        self.assertFalse(x164_watch.state(block)[-1])
        with self.assertRaises(ValueError):
            x164_watch.state(block[:-1])

    def test_retained_record(self):
        with TemporaryDirectory() as tmp:
            baseline = Path(tmp) / 'reference.gz'
            times = Path(tmp) / 'fasttimes.log'
            data = bytearray(rf_trace.SLICE)
            for i in range(10):
                struct.pack_into('<7H', data, i*208, 30720, 0, 0, 61440, 0, 2559, 4)
            baseline.write_bytes(gzip.compress(data))
            lines = []
            for t, n in [(10, 0), (15, 3), (20, 8)]:
                items = ['0,1,120,5745,4'] if t < 20 else []
                items += ['0,2,60,5659,3'] * n
                items += ['0,3,120,5659,4'] * (10-len(items))
                lines.append(f"{t} {' '.join(items)}")
            times.write_text('\n'.join(lines))
            out = StringIO()
            with redirect_stdout(out):
                rf_trace.public_summary(times, baseline)
            self.assertIn('search 5745 total 1 all_ten 1', out.getvalue())
            self.assertIn('scan 5745 total 3 all_ten 0 one_only 2', out.getvalue())
            self.assertIn('20.0 [10.0, 5.0] [10.0, 5.0]', out.getvalue())


if __name__ == '__main__':
    unittest.main()
