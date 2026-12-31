#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mode_load.py on made-up goggles: its own shell script runs here, over a made-up /proc whose counters grow in each `sleep`."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).with_name("mode_load.py")
UI, VIEWER, OSD = 536, 561, 700
# ticks in each window of 10 s: 100 are 10 %
THREADS = {UI: 70, VIEWER: 260, OSD: 3}
PROGRAMS = {UI: ("dji_gls_wm150_o", 333, 9), 482: ("dji_hg (x) 1", 14, 9), 251: ("adbd", 8, 9), 3: ("ksoftirqd/0", 20, 0)}
CPU = (300, 0, 100, 540, 0, 10, 50, 0)

FAKE = '''#!{python}
import json, os, sys
from pathlib import Path
root, name = Path({root!r}), Path(sys.argv[0]).name
state = json.loads((root / "state").read_text())
def write():
    n = state["n"]
    def put(path, text):
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_text(text + "\\n")
    def stat(pid, name, ticks, size):
        return f"{{pid}} ({{name}}) S 1 1 0 0 -1 0 0 0 0 0 {{ticks - 5}} 5 9999 9999 20 0 1 0 5 {{size}} 7"
    put("proc/uptime", f"{{100 + 10*n}}.00 5.00")
    put("proc/stat", "cpu  " + " ".join(str(1000 + n*v) for v in {cpu}))
    for pid, (name_, ticks, size) in {programs}.items():
        put(f"proc/{{pid}}/stat", stat(pid, name_, 100 + n*ticks, size))
    for tid, ticks in {threads}.items():
        put(f"proc/{ui}/task/{{tid}}/stat", stat(tid, "dji_gls_wm150_o", 100 + n*ticks, 9))
        put(f"proc/{ui}/task/{{tid}}/status", f"Name: x\\nvoluntary_ctxt_switches:\\t{{n*600}}\\nnonvoluntary_ctxt_switches:\\t9")
    put("blackbox/analog_view.stats", f"fields={{0 if state['frozen'] else n*600}}")
    put("blackbox/analog_view.log", "analog_view: standby (select 'Analog')\\n" + state["log"][min(n, len(state["log"]) - 1)])
if name == "ps":
    print("root 536 1 9 9 0 0 S /system/bin/dji_gls_wm150_original -g")
elif name == "sleep":
    state["n"] += 1
    (root / "state").write_text(json.dumps(state)); write()
elif name == "logcat":
    print("I video_chnl_mgr: setNextVideoChannel, racing => av_in")
elif name == "adb":
    write()
    os.environ["PATH"] = str(root / "bin") + ":" + os.environ["PATH"]
    os.execvp("sh", ["sh", "-c", sys.argv[-1]])
'''
ON, OFF = "analog_view: Analog menu trigger -> analog ON", "analog_view: plane released, DJI mode restored, back to standby"


class ModeLoad(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        (self.root / "bin").mkdir()
        text = FAKE.format(python=sys.executable, root=str(self.root), cpu=CPU, programs=PROGRAMS, threads=THREADS, ui=UI)
        for name in ("adb", "ps", "sleep", "logcat"):
            (self.root / "bin" / name).write_text(text)
            (self.root / "bin" / name).chmod(0o755)

    def tearDown(self):
        self.dir.cleanup()

    def run_tool(self, mode, log=(OFF,), frozen=False):
        (self.root / "state").write_text(json.dumps({"n": 0, "log": log, "frozen": frozen}))
        env = {**os.environ, "ADB": str(self.root / "bin/adb"), "MODE_LOAD_ROOT": str(self.root), "MODE_LOAD_SAVED": str(self.root / "saved")}
        env.pop("ADB_SERIAL", None)
        return subprocess.run([sys.executable, "-B", str(TOOL), mode], env=env, capture_output=True, text=True, timeout=60)

    def saved(self):
        return json.loads((self.root / "saved").read_text()) if (self.root / "saved").exists() else {}

    def test_shares(self):
        got = self.run_tool("viewer", (ON,))
        self.assertEqual(got.returncode, 0, got.stderr)
        windows = self.saved()["viewer"]
        self.assertEqual(len(windows), 3)
        for w in windows:
            self.assertEqual(w, {"CPU busy": 46.0, "DJI's program": 33.3, "  its main thread": 7.0, "  its busiest other thread": 26.0,
                                 "  its other threads": 0.3, "adb, the measuring itself": 0.8, "other programs": 1.4, "kernel threads": 2.0,
                                 "interrupts": 6.0, "not explained": 2.5, "wake-ups/s of the main thread": 60.0})
        self.assertIn("racing => av_in", got.stdout)

    def test_side_by_side_and_again(self):
        for mode, log in (("menu", OFF), ("avin", OFF), ("viewer", ON), ("menu", OFF)):
            self.assertEqual(self.run_tool(mode, (log,)).returncode, 0)
        self.assertEqual({m: len(w) for m, w in self.saved().items()}, {"menu": 6, "avin": 3, "viewer": 3})
        out = self.run_tool("table").stdout
        for text in ("menu (6)", "avin (3)", "viewer (3)", "46.0  (46.0-46.0)"):
            self.assertIn(text, out)

    def test_wrong_mode_is_not_saved(self):
        for mode, log, frozen in (("viewer", (OFF,), False), ("menu", (ON,), False), ("avin", (ON,), False),
                                  ("viewer", (ON, ON, ON, OFF), False), ("viewer", (ON,), True)):
            got = self.run_tool(mode, log, frozen)
            self.assertNotEqual(got.returncode, 0)
            self.assertIn("othing saved", got.stderr)
            self.assertEqual(self.saved(), {})

    def test_only_reads(self):
        script = TOOL.read_text().split('SAMPLE = r"""')[1].split('"""')[0]
        self.assertNotIn(">", script.replace("2>/dev/null", "").replace("=>", ""))
        for word in ("kill", "setprop", "insmod", "rm ", "tee", "mount", "devmem", "dd "):
            self.assertNotIn(word, script)


if __name__ == "__main__":
    unittest.main()
