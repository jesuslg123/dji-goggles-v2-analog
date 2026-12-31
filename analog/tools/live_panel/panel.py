#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""A page on this computer with the load of each core of the goggles, once a second. It only reads.

usage: panel.py [--simulate] [--port N] [--start]

  --simulate   made-up goggles, to try the page; adb is not used
  --port N     default 8017
  --start      connect at once; otherwise the page has a Start button

ADB and ADB_SERIAL choose the adb program and the device, as in health.py.

One `adb shell` stays open. The computer asks for each reading through its input, so the shell sleeps in between, starts no
program for a reading, and ends by itself when the cable or this program goes away. The list of threads does start one (`cat`).
"""
import argparse
import http.server
import json
import os
import re
import shlex
import subprocess
import threading
import time
from collections import deque
from pathlib import Path

HERE = Path(__file__).resolve().parent
KEEP = 3600            # readings kept: one hour
SILENCE = 6.0          # seconds without an answer before the connection is dropped
RETRY = 5.0
THREAD_GAP = 3.0       # seconds between the two readings that make a list of threads
STILL = 5              # equal texts in a row before the video counts as stopped; the viewer writes once a second
LINE_US = {"NTSC": 63.556, "PAL": 64.0}
HZ = 100               # ticks per second of /proc on these goggles, as health.py takes it

# Runs on the goggles. Only shell built-ins, except `cat` for the threads. /proc/self is the shell: a redirection does not fork.
DEVICE = r"""
find_() { u=; a=
for d in ROOT/proc/[0-9]*; do n=; read -r n < $d/comm
case $n in dji_gls_wm150_o*) u=${d##*/};; adbd) a=${d##*/};; esac; done; }
{ find_; echo "@H"
while read -r k; do case $k in
s*) t=; c=; v=; s=; b=; m=
read -r t < ROOT/proc/uptime; read -r c < ROOT/proc/stat; read -r s < ROOT/proc/self/stat
[ -n "$a" ] && read -r b < ROOT/proc/$a/stat
{ read -r m; read -r m; read -r m; } < ROOT/proc/meminfo
read -r v < ROOT/blackbox/analog_view.stats
[ -n "$u" ] && [ -d ROOT/proc/$u ] || u=
echo "@T $t"; echo "@C $c"; echo "@S $s"; echo "@A $b"; echo "@M $m"; echo "@V $v"; echo "@U $u"; echo "@E";;
f*) find_;;
t*) echo "@P"; read -r t < ROOT/proc/uptime; echo "@T $t"; cat ROOT/proc/[0-9]*/stat ROOT/proc/${u:-none}/task/*/stat; echo "@Q";;
q*) exit;;
esac; done; } 2>/dev/null
"""


def number(text):
    m = re.match(r"-?\d+(\.\d+)?", text or "")
    return float(m.group()) if m else None


def fields(text):
    """`a=1 b=2.5/s` as text by name."""
    return dict(re.findall(r"(\w+)=(\S+)", text or ""))


def ticks(stat, children=False):
    """User and system ticks of a /proc/.../stat line; the name may hold spaces and brackets."""
    part = stat.rpartition(")")[2].split()
    if len(part) < 15:
        return None
    return sum(map(int, part[11:15 if children else 13]))


class Reader:
    """Turns two raw readings into one line of the page. Counters that go back mean a new viewer or a restart."""

    def __init__(self):
        self.last, self.same, self.cost = None, 0, deque(maxlen=61)

    def read(self, raw, wall):
        now = {"up": number(raw.get("T")), "v": raw.get("V", "").strip(), "f": fields(raw.get("V"))}
        cpu = raw.get("C", "").split()
        now["cpu"] = [int(x) for x in cpu[1:9]] if cpu[:1] == ["cpu"] else None
        own = [ticks(raw.get("S", ""), True), ticks(raw.get("A", ""))]
        now["own"] = own[0] + (own[1] or 0) if own[0] is not None else None
        old, f = self.last, now["f"]
        restarted = bool(old and now["up"] is not None and old["up"] is not None and now["up"] < old["up"])
        if restarted:
            old, self.same = None, 0
            self.cost.clear()
        if now["v"]:        # empty: we came while the viewer was writing it
            self.same = self.same + 1 if old and now["v"] == old["v"] else 0
        elif old:
            now["v"], now["f"] = old["v"], old["f"]
            f = now["f"]
        out = {"at": round(wall, 2), "up": now["up"], "ui": bool(raw.get("U", "").strip()), "restarted": restarted}
        out["cpu"] = None
        if old and old["cpu"] and now["cpu"]:
            used = [b - a for a, b in zip(old["cpu"], now["cpu"])]
            if sum(used) > 0:
                out["cpu"] = round(100 * (1 - (used[3] + used[4]) / sum(used)), 1)
        if now["own"] is not None and now["up"] is not None:
            self.cost.append((now["up"], now["own"]))
        out["cost"] = None
        if len(self.cost) > 10:
            (t0, c0), (t1, c1) = self.cost[0], self.cost[-1]
            out["cost"] = round(100 * (c1 - c0) / HZ / (t1 - t0), 2) if t1 > t0 and c1 >= c0 else None
        mem = raw.get("M", "").split()
        out["mem"] = round(int(mem[1]) / 1024, 1) if len(mem) > 1 and mem[0] == "MemAvailable:" else None

        video = bool(f) and self.same < STILL
        out["video"] = video
        for name in ("std", "src"):
            out[name] = f.get(name) if video else None
        out["draw"] = f.get("draw", "linux") if video else None
        for name in ("fields", "rate", "power", "line_us", "longest_us", "locked", "hold"):
            out[name] = number(f.get(name)) if video else None
        m = re.search(r"\(exp ([\d.]+)\)", now["v"])
        out["rate_exp"] = float(m.group(1)) if video and m else None
        out["line_max"] = LINE_US.get(f.get("std")) if video else None
        # Growth since the reading before.
        for name in ("slots", "bad", "left_out", "lost", "skipped", "overruns", "relocks", "losses"):
            a, b = number(old["f"].get(name)) if old else None, number(f.get(name))
            out[name] = int(b - a) if video and a is not None and b is not None and b >= a else None
        self.last = now
        return out


class Threads:
    """CPU by thread, from two readings."""

    def __init__(self):
        self.last = None

    @staticmethod
    def parse(lines):
        use = {}
        for line in lines:      # the UI's own process comes first, with all its threads; its main thread then replaces it
            pid, _, rest = line.partition(" (")
            t = ticks(line)
            if pid.isdigit() and t is not None:
                use[pid] = (rest.rpartition(")")[0], t)
        return use

    def read(self, up, lines):
        now, old = (up, self.parse(lines)), self.last
        self.last = now
        if not old or up is None or old[0] is None or up <= old[0]:
            return None
        rows = []
        for pid, (name, t) in now[1].items():
            before = old[1].get(pid)
            if before and before[0] == name and t > before[1]:
                rows.append({"id": pid, "name": name, "cpu": round(100 * (t - before[1]) / HZ / (up - old[0]), 1)})
        return sorted(rows, key=lambda r: -r["cpu"])[:12]


class Panel:
    def __init__(self, command, simulated=False):
        self.command, self.simulated = command, simulated
        self.lock = threading.RLock()
        self.rows, self.marks, self.next = deque(maxlen=KEEP), [], 0
        self.on, self.state, self.detail = False, "stopped", ""
        self.threads, self.threads_at, self.want_threads, self.auto = [], None, 0, False
        self.wake = threading.Event()
        self.proc = None
        threading.Thread(target=self.run, daemon=True).start()

    # What the page asks for
    def do(self, what, value):
        with self.lock:
            if what == "start":
                self.on = True
            elif what == "stop":
                self.on = False
            elif what == "threads":
                self.want_threads = 2
            elif what == "auto":
                self.auto = bool(value)
            elif what == "mark":
                self.mark(str(value or "").strip()[:60] or f"Mark {len(self.marks) + 1}")
            elif what == "unmark":
                self.marks = [m for m in self.marks if m["id"] != value]
            elif what == "clear":
                self.rows.clear()
                self.marks = []
            else:
                return False
        self.wake.set()
        return True

    def mark(self, name):
        self.next += 1
        self.marks.append({"id": self.next, "at": round(time.time(), 2), "name": name})

    def view(self, after):
        with self.lock:
            return {"rows": [r for r in self.rows if r["at"] > after], "first": self.rows[0]["at"] if self.rows else None,
                    "marks": self.marks, "on": self.on, "state": self.state, "detail": self.detail, "simulated": self.simulated,
                    "threads": self.threads, "threads_at": self.threads_at, "auto": self.auto,
                    "threads_busy": self.want_threads > 0, "now": time.time()}

    def say(self, state, detail=""):
        with self.lock:
            self.state, self.detail = state, detail

    def run(self):
        reader = Reader()
        while True:
            if not self.on:
                self.say("stopped")
                self.wake.wait()
                self.wake.clear()
                continue
            self.say("connecting", self.detail)
            try:
                why = self.session(reader)
            except (OSError, ValueError) as e:
                why = str(e)
            if self.on:
                self.say("no answer", why)
                self.wake.wait(RETRY)
                self.wake.clear()

    def session(self, reader):
        """One open shell, until it ends, falls silent or is stopped. Returns why."""
        p = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             text=True, errors="replace", bufsize=1)
        self.proc = p
        lines, more, errors = deque(), threading.Event(), deque(maxlen=5)

        def pump():
            for line in p.stdout:
                lines.append(line.replace("\0", "").rstrip("\r\n"))
                more.set()
            lines.append(None)
            more.set()

        def pump_errors():
            for line in p.stderr:
                errors.append(line.strip())

        threading.Thread(target=pump, daemon=True).start()
        gather = threading.Thread(target=pump_errors, daemon=True)
        gather.start()

        def until(end):
            """Lines up to `end`. None: the shell ended or did not answer in time."""
            got, limit = [], time.monotonic() + SILENCE
            while self.on:
                while lines:
                    line = lines.popleft()
                    if line is None:
                        return None
                    if line == end:
                        return got
                    got.append(line)
                left = limit - time.monotonic()
                if left <= 0:
                    return None
                more.wait(min(left, 0.2))
                more.clear()
            return None

        def ask(what):
            p.stdin.write(what + "\n")
            p.stdin.flush()

        # Two lists of threads far apart would show a mean of the time in between.
        threads, due, count = Threads(), 0.0, 0
        try:
            if until("@H") is None:
                return self.reason(p, gather, errors)
            tick = time.monotonic()
            while self.on:
                ask("s")
                got = until("@E")
                if got is None:
                    return self.reason(p, gather, errors)
                row = reader.read({x[1]: x[3:] for x in got if x[:1] == "@" and len(x) > 1}, time.time())
                with self.lock:
                    if row["restarted"]:
                        self.mark("Goggles restarted")
                    self.rows.append(row)
                self.say("live")
                count += 1
                if not row["ui"] and count % 10 == 0:
                    ask("f")
                if self.auto and not self.want_threads and time.monotonic() - due >= 10 - THREAD_GAP:
                    self.want_threads = 1 if threads.last else 2
                    due = 0.0
                if self.want_threads and time.monotonic() - due >= THREAD_GAP:
                    if self.want_threads == 2:
                        threads.last = None
                    ask("t")
                    got = until("@Q")
                    if got is None:
                        return self.reason(p, gather, errors)
                    up = next((number(x[3:]) for x in got if x.startswith("@T ")), None)
                    top = threads.read(up, [x for x in got if x[:1] != "@"])
                    due = time.monotonic()
                    with self.lock:
                        self.want_threads -= 1
                        if top is not None:
                            self.threads, self.threads_at = top, time.time()
                tick = max(tick + 1.0, time.monotonic() + 0.2)      # late: skip, do not catch up
                while self.on and time.monotonic() < tick:
                    time.sleep(min(0.1, max(0.0, tick - time.monotonic())))
            return "stopped"
        except BrokenPipeError:
            return self.reason(p, gather, errors)
        finally:
            self.close(p)

    def reason(self, p, gather, errors):
        ended = p.poll() is not None
        if ended:
            gather.join(1)
        return " ".join(errors) or ("the connection ended" if ended else "the goggles do not answer")

    def close(self, p=None):
        p = p or self.proc
        if not p:
            return
        try:
            p.stdin.close()     # the shell on the goggles reads the end of its input and leaves
        except OSError:
            pass
        try:
            p.wait(2)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


def handler(panel, port):
    hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}

    class Handler(http.server.BaseHTTPRequestHandler):
        def answer(self, code, body=b"", kind="application/json"):
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Security-Policy", "default-src 'self' 'unsafe-inline'; img-src data:; frame-ancestors 'none'")
            self.end_headers()
            self.wfile.write(body)

        def allowed(self):
            """Only this page: another web site open in the browser must not reach it."""
            origin = self.headers.get("Origin")
            return self.headers.get("Host") in hosts and (origin is None or origin.removeprefix("http://") in hosts)

        def do_GET(self):
            path, _, query = self.path.partition("?")
            if not self.allowed():
                self.answer(403)
            elif path == "/":
                self.answer(200, (HERE / "index.html").read_bytes(), "text/html; charset=utf-8")
            elif path == "/data":
                after = number(query.removeprefix("after=")) or 0
                self.answer(200, json.dumps(panel.view(after)).encode())
            else:
                self.answer(404)

        def do_POST(self):
            size = int(number(self.headers.get("Content-Length")) or 0)
            if not self.allowed() or self.headers.get("Content-Type") != "application/json" or not 0 < size < 4096:
                return self.answer(403)
            try:
                asked = json.loads(self.rfile.read(size))
                ok = panel.do(asked.get("do"), asked.get("value"))
            except (ValueError, AttributeError):
                ok = False
            self.answer(200 if ok else 400, b"{}")

        def log_message(self, *_):
            pass

    return Handler


def adb_command():
    adb = shlex.split(os.environ.get("ADB", "adb"))
    if os.environ.get("ADB_SERIAL"):
        adb += ["-s", os.environ["ADB_SERIAL"]]
    return adb + ["shell", DEVICE.replace("ROOT", "").strip()]


def serve(panel, port):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), http.server.BaseHTTPRequestHandler)
    server.daemon_threads = True
    server.RequestHandlerClass = handler(panel, server.server_address[1])
    return server


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--simulate", action="store_true")
    ap.add_argument("--port", type=int, default=8017)
    ap.add_argument("--start", action="store_true")
    args = ap.parse_args()
    fake = None
    if args.simulate:
        from simulate import Goggles
        fake = Goggles()
    panel = Panel(fake.command() if fake else adb_command(), simulated=bool(fake))
    server = serve(panel, args.port)
    if args.start:
        panel.do("start", None)
    print(f"http://127.0.0.1:{server.server_address[1]}/" + ("  (simulated goggles)" if fake else ""), flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        panel.on = False
        panel.close()
        if fake:
            fake.close()


if __name__ == "__main__":
    main()
