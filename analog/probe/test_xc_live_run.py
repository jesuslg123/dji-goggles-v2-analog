#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run xc_live_run.sh on the PC against fake goggles: files instead of memory, DSP and viewer."""
import json, os, signal, stat, subprocess, sys, tempfile, threading, time, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ENTRY, STATE, MAIL = '11AB1480', 'F88142A0', '0BBDF1'

FAKE = '''#!%s
import fcntl, json, os, sys
root = os.path.dirname(os.path.abspath(__file__)); name = os.path.basename(sys.argv[0])
lock = open(root + '/lock', 'w'); fcntl.flock(lock, fcntl.LOCK_EX)
m = json.load(open(root + '/mem')); w = m['w']
get = lambda a: w.get('%%X' %% a, 0)
def put(a, v): w['%%X' %% a] = v
L, STOP, DONE = 0x0BBDF14C, 0x0BBDF150, 0x0BBDF154
def second():
    if m['starts2'] and get(0x11FB1990) != 0x62A8 and get(0x0BBDF184) == 1: put(0x0BBDF184, 2)
def step():
    if get(0x0BBDF184) == 2 and get(0x0BBDF190) and m['ends2']: put(0x0BBDF19C, 1)
    if m['running']:
        if get(STOP) or (m['dies'] and get(L) > m['dies']):
            m['running'] = 0; put(DONE, 1)
            if not m['leaves_parked']: put(0xF88142A0, 0x40000)
        else: put(L, get(L) + 1)
    elif m['starts'] and get(0x11AB1480) != 0x39D4 and get(0x0BBDF148) and not get(DONE):
        m['running'] = 1; put(L, 1); put(0xF88142A0, 0x20000)
if name == 'mempoke':
    a = int(sys.argv[1], 16); m['log'].append([a, int(sys.argv[2], 16)]); put(a, int(sys.argv[2], 16)); step()
elif name == 'memdump':
    if m['running']: open(root + '/uptime', 'w').write('%%d.5 1.0\\n' %% get(L))
    step(); base = int(sys.argv[1], 16)
    for a in range(base, base + 4096, 16):
        print('%%08x ' %% a + ' '.join('%%02x' %% b for i in range(4) for b in get(a + 4 * i).to_bytes(4, 'little')) + ' ')
elif name == 'analog_tune':
    m['radio'].append(sys.argv[1]); second()
    if m['tune_fails'] and sys.argv[1] == 'R1': json.dump(m, open(root + '/mem', 'w')); sys.exit(1)
json.dump(m, open(root + '/mem', 'w'))
''' % sys.executable


class Goggles:
    all = []

    def __init__(self, viewer=None, **options):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        self.second = options.pop('second', False)
        self.all.append(self)
        self.mem = dict(w={ENTRY: 0x39D4, '11FB1990': 0x62A8, STATE: 0x4000B, '0BBDF14C'.lstrip('0'): 99}, log=[], radio=[],
                        running=0, dies=0, starts=1, leaves_parked=0, tune_fails=0, starts2=1, ends2=1)
        entry = options.pop('entry', None)
        if entry:
            self.mem['w'][ENTRY] = entry
        self.mem.update(options)
        self.write('mem', json.dumps(self.mem))
        for name in ('mempoke', 'memdump', 'analog_tune'):
            self.program(name, FAKE)
        self.program('stream_consumer', '#!/bin/sh\necho dsp: attached\ntrap "echo dsp: done; exit 0" TERM\n'
                     'while :; do sleep 0.05; done\n')
        self.write('uptime', '1.0 1.0\n')
        self.write('stat', 'cpu  1 2 3 4\n')
        self.write('analog_view.mailbox', 'snap\n')
        self.write('analog_view.ch', 'R1 1\n')
        self.write('analog_view.log', 'attached to XC4500 records\nback to standby\n')
        self.end = False
        if viewer:
            self.thread = threading.Thread(target=self.view, args=(viewer,), daemon=True)
            self.thread.start()

    def path(self, name):
        return os.path.join(self.root, name)

    def write(self, name, text, mode='w'):
        with open(self.path(name), mode) as f:
            f.write(text)

    def read(self, name):
        with open(self.path(name)) as f:
            return f.read()

    def program(self, name, text):
        self.write(name, text)
        os.chmod(self.path(name), 0o755)

    def view(self, kind):
        """The viewer: 'new' knows dsp and .off, 'old' only .start and .stop."""
        while not self.end:
            time.sleep(0.01)
            if not os.path.exists(self.path('analog_view.start')):
                continue
            os.unlink(self.path('analog_view.start'))
            if kind == 'new':
                self.source = self.read('analog_view.mailbox') + self.read('analog_view.ch')
                if self.second:     # the viewer tunes the radio before it takes the source
                    subprocess.run([self.path('analog_tune'), 'R1'], check=True)
                self.write('analog_view.log', 'attached to XC4500 records\n', 'a')
            leave = ('analog_view.off', 'analog_view.stop') if kind == 'new' else ('analog_view.stop',)
            while not self.end and not any(os.path.exists(self.path(f)) for f in leave):
                time.sleep(0.01)
            self.left = True
            if kind == 'new':
                os.unlink(self.path('analog_view.off'))
                self.write('analog_view.log', 'back to standby\n', 'a')

    def start(self, *args):
        env = dict(os.environ, XC_TOOLS=self.root, XC_BLACKBOX=self.root, XC_OUT=self.root,
                   XC_PROC=self.root, XC_NAP='0.1')
        return subprocess.Popen(['sh', os.path.join(HERE, 'xc_live_run.sh'), *args], env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def run(self, *args):
        p = self.start(*args)
        out = p.communicate(timeout=60)[0]
        self.end = True
        self.after = json.loads(self.read('mem'))
        return p.returncode, out


class Test(unittest.TestCase):
    def tearDown(self):
        for g in Goggles.all:
            g.end = True
            if hasattr(g, 'thread'):
                g.thread.join()
            g.dir.cleanup()
        Goggles.all.clear()

    def restored(self, g, parked=False):
        a = g.after
        self.assertEqual(a['w'][ENTRY], 0x39D4)
        self.assertEqual(a['w'][STATE] >> 16, 4)
        self.assertEqual(a['running'], 0)
        self.assertEqual(a['radio'][-1], '--restore')
        self.assertEqual(g.read('analog_view.mailbox'), 'snap\n')
        self.assertEqual(g.read('analog_view.ch'), 'R1 1\n')
        self.assertFalse(os.path.exists(g.path('analog_view.off')))
        self.assertFalse(os.path.exists(g.path('analog_view.start')))
        self.assertEqual(a['w']['11FB1990'], 0x62A8)
        known = {0x11AB1480, 0xF88142A0, *range(0x0BBDF140, 0x0BBDF168, 4)}
        if g.second:
            self.assertEqual((a['w']['BBDF184'], a['w']['BBDF190']), (0, 1))
            known |= {0x11FB1990, *range(0x0BBDF180, 0x0BBDF1A4, 4)}
        self.assertLessEqual({x for x, _ in a['log']}, known)

    def test_decoder(self):
        g = Goggles()
        code, out = g.run('decoder', '11EF9000', '4')
        self.assertEqual(code, 0, out)
        self.assertIn('loop running, entry restored', out)
        self.assertNotIn('LOOP STOPPED', out)
        self.assertEqual(g.after['radio'], ['R1', '--restore'])
        self.assertIn('dsp: done', g.read('xc_live.txt'))
        self.restored(g)

    def test_viewer(self):
        g = Goggles('new')
        code, out = g.run('viewer', '11EF9000', '4')
        self.assertEqual(code, 0, out)
        self.assertEqual(g.source, 'dsp\nR1\n')
        self.assertNotIn('DID NOT LEAVE', out)
        self.restored(g)

    def test_second_core_draws(self):
        g = Goggles('new', second=True)
        code, out = g.run('viewer', '11EF9000', '4', '11E98000')
        self.assertEqual(code, 0, out)
        self.assertIn('second loop started, entry restored', out)
        self.assertNotIn('HAS NOT ENDED', out)
        self.assertIn('picture', out)
        self.assertEqual(g.after['radio'], ['R1', '--restore'])
        self.restored(g)
        # It is armed before the viewer starts, and set free before the first core's loop starts.
        log = [tuple(x) for x in g.after['log']]
        self.assertLess(log.index((0x0BBDF184, 1)), log.index((0x11FB1990, 0x11E98000)))
        self.assertLess(log.index((0x11FB1990, 0x62A8)), log.index((0x11AB1480, 0x11EF9000)))

    def test_second_core_fails(self):
        for options, text in (({'starts2': 0}, 'SECOND LOOP DID NOT START'), ({'ends2': 0}, 'SECOND LOOP HAS NOT ENDED')):
            g = Goggles('new', second=True, **options)
            code, out = g.run('viewer', '11EF9000', '2', '11E98000')
            self.assertEqual(code, 0, out)      # the viewer goes on by itself
            self.assertIn(text, out)
            self.restored(g)

    def test_second_core_in_use(self):
        g = Goggles('new', second=True)
        g.mem['w']['11FB1990'] = 0x11E98000
        g.write('mem', json.dumps(g.mem))
        code, out = g.run('viewer', '11EF9000', '2', '11E98000')
        self.assertEqual((code, g.after['log'], g.after['radio']), (1, [], []), out)

    def test_old_viewer(self):
        g = Goggles('old')
        code, out = g.run('viewer', '11EF9000', '4')
        self.assertEqual(code, 1)
        self.assertIn('did not take the dsp source', out)
        self.assertTrue(g.left)
        self.assertNotIn([0x11AB1480, 0x11EF9000], g.after['log'])
        self.restored(g)

    def test_loop_does_not_start(self):
        g = Goggles(starts=0)
        code, out = g.run('decoder', '11EF9000', '4')
        self.assertEqual(code, 1)
        self.assertIn('did not start', out)
        self.restored(g)

    def test_loop_ends_early(self):
        g = Goggles(dies=6)
        code, out = g.run('decoder', '11EF9000', '20')
        self.assertIn('LOOP STOPPED', out)
        self.restored(g)

    def test_search_left_parked(self):
        g = Goggles(leaves_parked=1)
        out = g.run('decoder', '11EF9000', '2')[1]
        self.assertIn('search started again by Linux', out)
        self.restored(g)

    def test_tuning_fails(self):
        g = Goggles(tune_fails=1)
        self.assertEqual(g.run('decoder', '11EF9000', '2')[0], 1)
        self.assertNotIn([0x11AB1480, 0x11EF9000], g.after['log'])
        self.restored(g)

    def test_wrong_entry_touches_nothing(self):
        g = Goggles(entry=0x1234)
        code, out = g.run('viewer', '11EF9000', '2')
        self.assertEqual((code, g.after['log'], g.after['radio']), (1, [], []), out)

    def test_interrupted(self):
        for mode, viewer, more in (('decoder', None, ()), ('viewer', 'new', ()), ('viewer', 'new', ('11E98000',))):
            g = Goggles(viewer, second=bool(more))
            p = g.start(mode, '11EF9000', '60', *more)
            while 'loop running' not in p.stdout.readline():
                pass
            p.send_signal(signal.SIGHUP)  # a lost adb connection does not stop it
            time.sleep(0.5)
            self.assertIsNone(p.poll())
            p.send_signal(signal.SIGTERM)
            p.communicate(timeout=30)
            g.end = True
            g.after = json.loads(g.read('mem'))
            self.restored(g)

    def test_arguments(self):
        for args in ((), ('viewer', '11EF9000', '61'), ('viewer', '11EF9000', '0'), ('decoder', '', '5'), ('x', '1', '5'),
                     ('decoder', '11EF9000', '5', '11E98000'), ('viewer', '11EF9000', '5', '11E04000')):
            g = Goggles()
            self.assertEqual(g.run(*args)[0], 2)
            self.assertEqual(g.after['log'], [])


if __name__ == '__main__':
    unittest.main()
