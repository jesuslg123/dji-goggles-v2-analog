#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The live panel against simulated goggles: its real shell script runs in this computer's shells."""
import http.client
import json
import re
import shutil
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import panel
import simulate


def wait(true, seconds=12):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if true():
            return True
        time.sleep(0.05)
    return False


class Script(unittest.TestCase):
    def test_only_reads(self):
        code = re.sub(r"2>/dev/null", "", panel.DEVICE)
        self.assertNotRegex(code, r">")
        self.assertNotRegex(code, r"\b(insmod|rm|mv|cp|touch|dd|kill|reboot|setprop|chmod|mount|fmem|devmem)\b")
        paths = set(re.findall(r"ROOT/([\w$.\[\]*/{}:-]+)", code))
        self.assertTrue(all(p.startswith("proc/") or p == "blackbox/analog_view.stats" for p in paths), paths)

    def test_shells(self):
        """The same readings in every shell at hand, and it leaves at the end of its input."""
        fake = simulate.Goggles(run=False)
        self.addCleanup(fake.close)
        found = [s for s in map(shutil.which, ("sh", "dash", "ksh", "bash", "mksh")) if s]
        answers = {subprocess.run(fake.command(s), input="s\nnonsense\nt\ns\n", capture_output=True, text=True, timeout=10).stdout for s in found}
        self.assertEqual(len(answers), 1)
        lines = answers.pop().splitlines()
        self.assertEqual((lines.count("@E"), lines.count("@Q")), (2, 1))
        self.assertIn(f"@U {simulate.UI}", lines)

    def test_no_process_per_reading(self):
        """With an empty PATH only built-ins work: the readings must still be complete."""
        fake = simulate.Goggles(run=False)
        self.addCleanup(fake.close)
        out = subprocess.run(fake.command("/bin/dash" if shutil.which("dash") else "/bin/sh"), input="s\n", capture_output=True,
                             text=True, timeout=10, env={"PATH": "/none"}).stdout
        for part in ("@C cpu ", "@S 999 ", "@A 301 ", "@M MemAvailable", "@V draw=dsp"):
            self.assertIn(part, out)


class Reading(unittest.TestCase):
    STATS = "draw=dsp slots=%d bad=0 left_out=0 line_us=40.0 longest_us=40.9 src=dsp std=NTSC rate=7.68MB/s (exp 7.68) fields=60.0/s lost=%d relocks=2 locked=1 power=%d"

    def raw(self, up, busy, idle, v="", own=0):
        stat = f"9 (a) b) S 1 1 0 0 -1 0 0 0 0 0 {own} 0 0 0 20"
        return {"T": f"{up} 1.0", "C": f"cpu {busy} 0 0 {idle} 0 0 0 0 0", "V": v, "U": "412", "S": stat, "A": stat, "M": "MemAvailable: 2048 kB"}

    def test_numbers(self):
        r = panel.Reader()
        first = r.read(self.raw(10, 100, 100, self.STATS % (1000, 3, 7)), 1)
        self.assertEqual((first["cpu"], first["slots"]), (None, None))
        row = r.read(self.raw(11, 145, 155, self.STATS % (15000, 5, 8)), 2)
        self.assertEqual((row["cpu"], row["slots"], row["lost"], row["line_us"], row["fields"], row["rate_exp"], row["mem"]),
                         (45.0, 14000, 2, 40.0, 60.0, 7.68, 2.0))

    def test_empty_file_is_not_a_stop(self):
        r = panel.Reader()
        r.read(self.raw(10, 0, 0, self.STATS % (10, 0, 1)), 1)
        self.assertTrue(r.read(self.raw(11, 1, 1, ""), 2)["video"])
        self.assertEqual(r.read(self.raw(12, 2, 2, self.STATS % (30, 0, 2)), 3)["slots"], 20)

    def test_old_file_is_no_video(self):
        r = panel.Reader()
        rows = [r.read(self.raw(i, i, i, self.STATS % (10, 0, 1)), i) for i in range(1, 9)]
        self.assertEqual([x["video"] for x in rows], [True] * 5 + [False] * 3)
        self.assertIsNone(rows[-1]["line_us"])

    def test_restart_and_new_viewer(self):
        r = panel.Reader()
        r.read(self.raw(500, 9000, 9000, self.STATS % (9000, 9, 1)), 1)
        row = r.read(self.raw(20, 10, 10, self.STATS % (50, 0, 2)), 2)
        self.assertEqual((row["restarted"], row["cpu"], row["slots"]), (True, None, None))
        self.assertIsNone(r.read(self.raw(21, 20, 20, self.STATS % (5, 0, 3)), 3)["slots"])

    def test_cost(self):
        r = panel.Reader()
        rows = [r.read(self.raw(i, i, i, own=i), i) for i in range(1, 15)]
        self.assertIsNone(rows[9]["cost"])
        self.assertEqual(rows[-1]["cost"], 2.0)      # the shell and adbd, one tick a second each

    def test_threads(self):
        line = "%d (%s) S 1 1 0 0 -1 0 0 0 0 0 %d 0 0 0 20 0"
        t = panel.Threads()
        self.assertIsNone(t.read(1.0, [line % (412, "ui", 900), line % (412, "ui", 10), line % (640, "a (b)", 0)]))
        rows = t.read(3.0, [line % (412, "ui", 990), line % (412, "ui", 12), line % (640, "a (b)", 54), "cat: gone"])
        self.assertEqual([(r["name"], r["cpu"]) for r in rows], [("a (b)", 27.0), ("ui", 1.0)])


class Whole(unittest.TestCase):
    def setUp(self):
        self.fake = simulate.Goggles()
        self.panel = panel.Panel(self.fake.command(), simulated=True)
        self.server = panel.serve(self.panel, 0)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def tearDown(self):
        self.panel.do("stop", None)
        self.server.shutdown()
        self.server.server_close()
        self.panel.close()
        self.fake.close()

    def ask(self, method, path, body=None, **headers):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        c.request(method, path, body, {k.replace("_", "-"): v for k, v in headers.items()})
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, data

    def do(self, what, value=None, **headers):
        return self.ask("POST", "/do", json.dumps({"do": what, "value": value}), **({"Content_Type": "application/json"} | headers))[0]

    def data(self):
        return json.loads(self.ask("GET", "/data?after=0")[1])

    def test_whole(self):
        self.assertEqual(self.data()["state"], "stopped")
        self.assertIsNone(self.panel.proc)                       # nothing touches the goggles before Start
        self.assertEqual(self.do("start"), 200)
        self.assertTrue(wait(lambda: len(self.data()["rows"]) >= 3))
        self.do("mark", "new viewer")
        self.do("threads")
        self.assertTrue(wait(lambda: self.data()["threads"]))
        d = self.data()
        self.assertEqual((d["state"], d["marks"][0]["name"], d["threads"][0]["name"]), ("live", "new viewer", "analog_view"))
        self.assertTrue(20 < d["rows"][-1]["cpu"] < 70)
        first = self.panel.proc
        first.kill()                                             # the cable is pulled
        self.assertTrue(wait(lambda: self.panel.proc is not first and self.data()["state"] == "live"))
        self.do("stop")
        self.assertTrue(wait(lambda: self.panel.proc.poll() is not None))   # no shell left behind
        self.assertEqual(self.data()["state"], "stopped")

    def test_doors(self):
        self.assertEqual(self.server.server_address[0], "127.0.0.1")
        self.assertEqual(self.ask("GET", "/")[0], 200)
        self.assertEqual(self.ask("GET", "/panel.py")[0], 404)
        self.assertEqual(self.ask("GET", "/data", Host="evil.example")[0], 403)
        self.assertEqual(self.do("start", Origin="http://evil.example"), 403)
        self.assertEqual(self.do("start", Content_Type="text/plain"), 403)
        self.assertEqual(self.do("shell", "reboot"), 400)
        self.assertFalse(self.panel.on)


class Silence(unittest.TestCase):
    def test_no_adb_and_no_answer(self):
        for command, why in ((["/none/adb"], "No such file"), (["/bin/sh", "-c", "echo no devices >&2; exit 1"], "no devices"),
                             (["/bin/sh", "-c", "exec sleep 60"], "do not answer")):
            old, panel.SILENCE = panel.SILENCE, 0.5
            p = panel.Panel(command)
            p.do("start", None)
            self.assertTrue(wait(lambda: p.view(0)["state"] == "no answer", 4), command)
            self.assertIn(why, p.view(0)["detail"])
            p.do("stop", None)
            panel.SILENCE = old


if __name__ == "__main__":
    unittest.main(warnings="ignore")
