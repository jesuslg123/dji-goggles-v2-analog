# SPDX-License-Identifier: GPL-2.0-only
"""Made-up goggles for the live panel: a folder with the files that the panel reads, changed four times a second.

The panel's real shell script runs over it, in this computer's shell. The numbers are invented around the ones measured
on 2026-12-28, in a cycle of 90 s: signal, a body in the way, signal, no signal for 12 s.
"""
import random
import shutil
import tempfile
import threading
import time
from pathlib import Path

UI, ADBD = 412, 301
THREADS = [(412, "dji_gls_wm150_o", 3.0), (640, "analog_view", 26.5), (641, "Compositor", 6.0), (655, "dji osd (main)", 4.5)]
OTHERS = [(1, "init", 0.1), (88, "ksoftirqd/0", 1.2), (301, "adbd", 0.2), (350, "dji_hg", 2.5), (377, "logd", 0.6)]


class Goggles:
    def __init__(self, run=True):
        self.root = Path(tempfile.mkdtemp(prefix="live_panel_"))
        self.rnd = random.Random(1)
        self.t, self.up, self.stopped = 0.0, 1000.0, threading.Event()
        self.open = True                    # Analog
        self.ticks = {pid: 1000.0 for pid, *_ in THREADS + OTHERS}
        self.cpu = [50000.0, 0, 20000.0, 80000.0]
        self.count = dict.fromkeys(("slots", "lost", "relocks", "losses", "published"), 0)
        self.step(1.0)
        self.thread = threading.Thread(target=self.loop, daemon=True)
        if run:
            self.thread.start()

    def command(self, shell="/bin/sh"):
        from panel import DEVICE
        return [shell, "-c", DEVICE.replace("ROOT", str(self.root)).strip()]

    def put(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def phase(self):
        t = self.t % 90
        return "walk" if 30 <= t < 42 else "none" if 66 <= t < 78 else "good"

    def step(self, dt):
        r, phase = self.rnd, self.phase()
        self.t += dt
        self.up += dt
        extra = {"good": 0, "walk": 2, "none": 10}[phase] if self.open else -26
        busy = 0.0
        for pid, name, load in THREADS + OTHERS:
            load = max(0.0, load + (extra if name == "analog_view" else 0)) * r.uniform(0.94, 1.06)
            self.ticks[pid] += load * dt
            busy += load
        self.cpu[0] += busy * dt * 0.8
        self.cpu[2] += busy * dt * 0.2
        self.cpu[3] += (100 - busy) * dt
        self.put("proc/uptime", f"{self.up:.2f} 800.00\n")
        self.put("proc/stat", "cpu  {:.0f} {:.0f} {:.0f} {:.0f} 0 0 0 0 0 0\nintr 1\n".format(*self.cpu))
        self.put("proc/meminfo", f"MemTotal: 400000 kB\nMemFree: 60000 kB\nMemAvailable:   {140000 + r.randrange(900)} kB\n")
        self.put("proc/self/stat", self.stat(999, "sh", self.up * 0.2))
        for pid, name, _ in OTHERS + THREADS[:1]:
            total = sum(self.ticks[p] for p, *_ in THREADS) if pid == UI else self.ticks[pid]
            self.put(f"proc/{pid}/stat", self.stat(pid, name, total))
            self.put(f"proc/{pid}/comm", name + "\n")
        for pid, name, _ in THREADS:
            self.put(f"proc/{UI}/task/{pid}/stat", self.stat(pid, name, self.ticks[pid]))
        if self.open:
            self.stats(dt, phase)

    @staticmethod
    def stat(pid, name, ticks):
        return f"{pid} ({name}) S 1 1 0 0 -1 0 0 0 0 0 {int(ticks * 0.8)} {int(ticks) - int(ticks * 0.8)} 0 0 20 0 1 0 5\n"

    def stats(self, dt, phase):
        r, c = self.rnd, self.count
        signal = phase != "none"
        if signal:
            c["slots"] += int(14660 * dt)
            c["published"] += int(60 * dt)
        if phase == "walk" and r.random() < 0.5:
            c["relocks"] += r.randrange(4)
        if phase == "walk" and r.random() < 0.04:
            c["losses"] += 1
        power = {"good": 900000, "walk": 150000, "none": 4000}[phase] * r.uniform(0.8, 1.2)
        rate = 7.68 * r.uniform(0.998, 1.002)
        self.put("blackbox/analog_view.stats",
                 f"draw=dsp slots={c['slots']} waiting=1 bad=0 left_out=0 own_rows=0 line_us=40.{r.randrange(3)} longest_us=40.9 "
                 f"src=dsp std=NTSC fs=7680000 rate={rate:.2f}MB/s (exp 7.68) fields={r.uniform(59.8, 60.1) if signal else 0:.1f}/s "
                 f"votes=0/60 published={c['published']} presented={c['published']} dropped=0 skipped=0 lost=0 overruns=0 "
                 f"relocks={c['relocks']} locked={int(signal)} color=1 clines=9 losses={c['losses']} lv=1 tip=-9000 blank=-3000 "
                 f"thr=-6000 push_errors=0 cycle=0 returned=0 pending=0 busy_drops=0 power={power:.0f} hold=1 holds=1 lows=0 blinds=0\n")

    def loop(self):
        last = time.monotonic()
        while not self.stopped.wait(0.25):
            now = time.monotonic()
            self.step(now - last)
            last = now

    def close(self):
        self.stopped.set()
        if self.thread.is_alive():
            self.thread.join()
        shutil.rmtree(self.root, ignore_errors=True)
