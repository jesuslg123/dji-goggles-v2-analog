#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The hook for the second XC4500 in a small interpreter, and its script against fake goggles."""
import json, os, signal, subprocess, sys, tempfile, time, unittest

import xc_core1_stub as core1
from test_xc_idle_stub import PUSH, run

HERE = os.path.dirname(os.path.abspath(__file__))
HOOK = 0x11EFE000
FAKE = '''#!%s
import fcntl, json, os, sys
root = os.path.dirname(os.path.abspath(__file__)); name = os.path.basename(sys.argv[0])
lock = open(root + '/lock', 'w'); fcntl.flock(lock, fcntl.LOCK_EX)
m = json.load(open(root + '/mem')); w = m['w']; code = 0
get = lambda a: w.get('%%X' %% a, 0)
def put(a, v): w['%%X' %% a] = v
if name == 'mempoke':
    a, v = (int(x, 16) for x in sys.argv[1:3]); m['log'].append([a, v]); put(a, v)
elif name == 'memdump':
    if m['alive']: put(0xF900CE2C, get(0xF900CE2C) + 7)
    base = int(sys.argv[1], 16); m['pages'].append(base)
    for a in range(base, base + 4096, 16):
        print('%%08x ' %% a + ' '.join('%%02x' %% b for i in range(4) for b in get(a + 4*i).to_bytes(4, 'little')) + ' ')
elif name == 'analog_tune':
    m['radio'].append(sys.argv[1]); code = m['tune_fails'] and sys.argv[1] == 'R1'
    put(0x11FB1CF4, get(0x11FB1CF4) + 1)
    if get(0x11FB1990) != 0x62A8:
        put(0x0BBDF180, get(0x0BBDF180) + 1); m['alive'] = not m['dies']
json.dump(m, open(root + '/mem', 'w')); sys.exit(int(code))
''' % sys.executable


class Hook(unittest.TestCase):
    def test_counts_and_leaves_everything_as_it_was(self):
        memory = {core1.COUNTER: 41}
        before = {name: 0x1000 + k for k, name in enumerate([*PUSH.values()])}
        out, regs, writes, stack = run(core1.hook(HOOK), HOOK, memory)
        self.assertEqual((out, regs, stack), (0x62A8, before, []))
        self.assertEqual(writes, [(0x0BBDF180, 42)])

    def test_paints_only_the_band(self):
        memory = {core1.COUNTER: 0}
        before = {name: 0x1000 + k for k, name in enumerate([*PUSH.values()])}
        out, regs, writes, stack = run(core1.hook(HOOK, paint=True), HOOK, memory)
        self.assertEqual((out, regs, stack), (0x62A8, before, []))
        first, last = 0x0B9E0000 + 768*256, 0x0B9E0000 + 768*320
        self.assertEqual(writes[:-1], [(a, 0x7E7E7E7E) for a in range(first, last, 4)])
        self.assertEqual(writes[-1], (0x0BBDF180, 1))

    def test_same_frame_as_the_viewer(self):
        with open(HERE + '/../view/analog_view.c') as f:
            source = f.read()
        for text in ('#define PANEL_PHYS 0x0B9E0000u', '#define YUV_STRIDE 768 ', '#define YUV_H 576'):
            self.assertIn(text, source)
        # Between the record ring and the older control page.
        self.assertLessEqual(0x0B6E0000 + 32768*96, core1.FRAME)
        self.assertLess(core1.FRAME + 768*576*3//2, 0x0BAE2000)

    def test_addresses(self):
        self.assertEqual(core1.ENTRY, 0x11FB1990)
        # 0x11E04000 holds stock code: its handler calls 0x11E0404A.
        for address in (0x11E04000, 0x9A0, HOOK + 8, 0x11F00000):
            with self.assertRaises(ValueError):
                core1.hook(address)


class Script(unittest.TestCase):
    def start(self, hook='11EFE000', **options):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        words = {'11FB1990': 0x62A8, '11FB1CF4': 20, 'BBDF180': 99} | options.pop('words', {})
        self.save(dict(w=words, log=[], pages=[], radio=[], alive=1, dies=0, tune_fails=0) | options)
        for name in ('mempoke', 'memdump', 'analog_tune'):
            with open(self.dir.name + '/' + name, 'w') as f:
                f.write(FAKE)
            os.chmod(f.name, 0o755)
        env = dict(os.environ, XC_TOOLS=self.dir.name, XC_BLACKBOX=self.dir.name, XC_NAP='0.05')
        return subprocess.Popen(['sh', HERE + '/xc_core1_run.sh', hook], env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def save(self, memory):
        with open(self.dir.name + '/mem', 'w') as f:
            json.dump(memory, f)

    def finish(self, process):
        out = process.communicate(timeout=60)[0]
        with open(self.dir.name + '/mem') as f:
            return process.returncode, out, json.load(f)

    def test_full_run(self):
        code, out, m = self.finish(self.start())
        self.assertEqual((code, m['radio']), (0, ['R1', '--restore']*2), out)
        self.assertIn('after entry=a8 62 00 00 newest=18 00 00 00 counter=04 00 00 00', out)
        self.assertEqual(m['log'], [[0x0BBDF180, 0], [0x11FB1990, HOOK],
                                    [0x11FB1990, 0x62A8], [0x11FB1990, 0x62A8]])
        self.assertEqual(set(m['pages']), {0x11FB1000, 0x0BBDF000, 0xF900C000})

    def test_changes_nothing_when_the_start_is_not_right(self):
        for options in ({'words': {'11FB1990': HOOK}}, {'alive': 0}, {'hook': '11E04000'},
                        {'hook': ''}, {'hook': '11EFE008'}):
            code, out, m = self.finish(self.start(**options))
            self.assertNotEqual(code, 0)
            self.assertIn('ABORT', out)
            self.assertEqual((m['log'], m['radio']), ([], []))

    def test_undoes_everything_after_a_failure(self):
        for options in ({'tune_fails': 1}, {'dies': 1}):
            code, out, m = self.finish(self.start(**options))
            self.assertEqual((code, m['w']['11FB1990'], m['radio'][-1]), (1, 0x62A8, '--restore'), out)
            self.assertIn('radio restored', out)

    def test_undoes_everything_when_killed(self):
        for number in (signal.SIGTERM, signal.SIGINT):
            process = self.start()
            for _ in range(400):
                time.sleep(0.01)
                try:
                    with open(self.dir.name + '/mem') as f:
                        if json.load(f)['radio']:
                            break
                except ValueError:
                    pass
            process.send_signal(number)
            _, out, m = self.finish(process)
            self.assertEqual((m['w']['11FB1990'], m['radio'][-1]), (0x62A8, '--restore'), out)


if __name__ == '__main__':
    unittest.main()
