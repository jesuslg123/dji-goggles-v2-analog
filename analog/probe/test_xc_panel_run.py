#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run xc_panel_run.sh on the PC against fake goggles, DSP and viewer."""
import os, signal, threading, time, unittest

import test_xc_core1 as base

HERE = os.path.dirname(os.path.abspath(__file__))
HOOK = 0x11EFC000


class Panel(base.Script):
    # The inherited helpers run another script here; its own cases are not repeated.
    test_full_run = test_undoes_everything_after_a_failure = None
    test_changes_nothing_when_the_start_is_not_right = test_undoes_everything_when_killed = None

    def go(self, viewer='good', hook='11EFC000', seconds='1', source='snap', **options):
        """Like start(), with a viewer that answers through its files."""
        import subprocess
        self.close_viewer()             # the one before would answer in this run's files
        base.Script.start(self, hook='', **options).communicate()     # makes the files, then aborts
        root = self.dir.name
        self.path = lambda name: root + '/analog_view.' + name
        if source:
            self.put('mailbox', source + '\n')
        self.put('log', 'panel: push rc=0 shared=1\nback to standby\n')
        self.end = False
        self.viewer = threading.Thread(target=self.view, args=(viewer,), daemon=True)
        self.viewer.start()
        self.addCleanup(self.close_viewer)
        env = dict(os.environ, XC_TOOLS=root, XC_BLACKBOX=root, XC_NAP='0.05')
        return subprocess.Popen(['sh', HERE + '/xc_panel_run.sh', hook, seconds], env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    viewer = None

    def close_viewer(self):
        self.end = True
        if self.viewer:
            self.viewer.join()

    def put(self, name, text, mode='w'):
        with open(self.path(name), mode) as f:
            f.write(text)

    def get(self, name):
        with open(self.path(name)) as f:
            return f.read()

    def view(self, kind):
        on = False
        while not self.end:
            time.sleep(0.01)
            if not on and os.path.exists(self.path('start')):
                os.unlink(self.path('start'))
                on = self.get('mailbox') == 'panel\n'
                self.put('log', f'panel: push rc=0 shared={int(kind != "ion")}\n', 'a')
            if on and kind != 'deaf' and os.path.exists(self.path('off')):
                os.unlink(self.path('off'))
                on = False
                self.put('log', 'back to standby\n', 'a')

    def undone(self, out, m):
        self.assertEqual((m['w']['11FB1990'], m['radio'][-1], self.get('mailbox')),
                         (0x62A8, '--restore', 'snap\n'), out)
        for name in ('start', 'off'):
            self.assertFalse(os.path.exists(self.path(name)), name)

    def test_good_run(self):
        code, out, m = self.finish(self.go())
        self.assertEqual(code, 0, out)
        self.assertIn('painted entry=a8 62 00 00 counter=01 00 00 00', out)
        self.assertEqual(m['log'][:3], [[0x0BBDF180, 0], [0x11FB1990, HOOK], [0x11FB1990, 0x62A8]])
        self.assertEqual(m['radio'], ['R1', '--restore'])
        self.assertLessEqual(set(m['pages']), {0x11FB1000, 0x0BBDF000, 0xF900C000, 0x0BA0F000,
                                              0x0BA10000, 0x0BA1B000, 0x0BA1C000})
        self.undone(out, m)

    def test_no_dsp_code_without_the_shared_frame(self):
        code, out, m = self.finish(self.go(viewer='ion'))
        self.assertEqual(code, 1)
        self.assertNotIn([0x11FB1990, HOOK], m['log'])
        self.undone(out, m)

    def test_failures(self):
        for options in ({'tune_fails': 1}, {'viewer': 'deaf'}):
            _, out, m = self.finish(self.go(**options))
            self.undone(out, m)
        self.assertTrue(os.path.exists(self.path('stop')))

    def test_changes_nothing_when_the_start_is_not_right(self):
        for options in ({'words': {'11FB1990': HOOK}}, {'alive': 0}, {'hook': '11E04000'},
                        {'seconds': '31'}, {'seconds': ''}, {'source': None}):
            code, out, m = self.finish(self.go(**options))
            self.assertNotEqual(code, 0)
            self.assertEqual((m['log'], m['radio']), ([], []), out)

    def test_killed(self):
        process = self.go(seconds='30')
        for _ in range(300):
            time.sleep(0.01)
            if self.get('log').count('panel') > 1:
                break
        time.sleep(0.2)
        process.send_signal(signal.SIGTERM)
        _, out, m = self.finish(process)
        self.undone(out, m)


if __name__ == '__main__':
    unittest.main()
