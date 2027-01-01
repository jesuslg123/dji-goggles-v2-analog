#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""CPU of the goggles in three modes, side by side. Only reads. usage: mode_load.py menu|avin|viewer|table

  menu     DJI's own screen, Analog closed
  avin     DJI's own AV IN, with nothing plugged in
  viewer   Analog with a picture
  table    what was measured so far; no goggles needed

The person puts the goggles in the mode, waits 10 s, and then this takes three windows of 10 s. Results go to
analog/build/mode_load.json; measuring a mode again adds to it, and deleting the file starts again. docs/mode-load.md has the steps.
"""
import json
import os
import shlex
import subprocess
import sys
from pathlib import Path

MODES = ("menu", "avin", "viewer")
WINDOWS, SECONDS = 3, 10
HZ = 100        # ticks per second of /proc on these goggles, as health.py takes it
SAVED = Path(__file__).resolve().parents[3] / "analog/build/mode_load.json"
# The main thread has the number of the process, so threads (H) and processes (P) keep apart. In health.py they do not.
SAMPLE = r"""
set -- $(ps | grep dji_gls_wm150_original | grep -v grep); p=$2
[ -n "$p" ] || { echo "E no DJI UI"; exit; }
echo "U $p"
log() { grep -E 'analog ON|analog OFF|back to standby|standby \(select' ROOT/blackbox/analog_view.log | tail -n 1; }
echo "B $(log)"
i=0
while :; do
echo "T $(cat ROOT/proc/uptime)"; echo "C $(grep '^cpu ' ROOT/proc/stat)"
echo "V $(cat ROOT/blackbox/analog_view.stats 2>/dev/null)"
cat ROOT/proc/$p/task/*/stat 2>/dev/null | sed 's/^/H /'
cat ROOT/proc/[0-9]*/stat 2>/dev/null | sed 's/^/P /'
grep -H '^voluntary' ROOT/proc/$p/task/*/status 2>/dev/null | sed 's/^/W /'
[ $i = WINDOWS_ ] && break
i=$((i+1)); sleep SECONDS_
done
echo "A $(log)"
logcat -d -t 3000 2>/dev/null | grep -E 'setNextVideoChannel, .*=>|gs_chnl_mgr: switch, .*=>' | tail -n 2 | sed 's/^/G /'
echo Z
"""
ROWS = ("CPU busy", "DJI's program", "  its main thread", "  its busiest other thread", "  its other threads", "adb, the measuring itself",
        "other programs", "kernel threads", "interrupts", "not explained")
WAKES = "wake-ups/s of the main thread"


def stat(line):
    """number, name, ticks, whether it is a kernel thread"""
    head, _, tail = line.rpartition(")")
    pid, name = head.split(" (", 1)
    part = tail.split()
    return int(pid), name, int(part[11]) + int(part[12]), part[20] == "0"


def parse(text):
    out = {"samples": [], "log": [], "done": False}
    for line in text.replace("\r", "").replace("\0", "").splitlines():
        kind, _, rest = line.partition(" ")
        now = out["samples"][-1] if out["samples"] else None
        if kind == "E":
            sys.exit(rest)
        elif kind == "U":
            out["ui"] = int(rest)
        elif kind in "BA" and kind:
            out[kind] = rest
        elif kind == "G":
            out["log"].append(rest)
        elif kind == "Z":
            out["done"] = True
        elif kind == "T":
            out["samples"].append({"at": float(rest.split()[0]), "threads": {}, "programs": {}, "wakes": {}, "video": ""})
        elif kind == "C":
            now["cpu"] = [int(v) for v in rest.split()[1:9]]
        elif kind == "V":
            now["video"] = rest
        elif kind in "HP" and ")" in rest:
            pid, *more = stat(rest)
            now["threads" if kind == "H" else "programs"][pid] = more
        elif kind == "W":
            path, _, count = rest.rpartition(":")
            now["wakes"][int(path.split("/task/")[1].split("/")[0])] = int(count)
    return out


def grown(a, b):
    """Ticks of each number that is in both, or new. A number used again by another program counts from zero."""
    return {p: (v[0], v[1] - (a[p][1] if p in a and a[p][0] == v[0] and a[p][1] <= v[1] else 0), v[2]) for p, v in b.items()}


def window(a, b, ui):
    span = (b["at"] - a["at"]) * HZ / 100      # ticks in one per cent
    cpu = [y - x for x, y in zip(a["cpu"], b["cpu"])]
    whole = sum(cpu) / 100
    programs, threads = grown(a["programs"], b["programs"]), grown(a["threads"], b["threads"])
    ours = programs.pop(ui)[1] / span
    main = threads.pop(ui)[1] / span
    rest = sorted((t[1] / span for t in threads.values()), reverse=True) or [0.0]
    adb = sum(t for name, t, _ in programs.values() if name == "adbd") / span
    kernel = sum(t for _, t, k in programs.values() if k) / span
    other = sum(t for name, t, k in programs.values() if not k and name != "adbd") / span
    busy, irq = 100 - (cpu[3] + cpu[4]) / whole, (cpu[5] + cpu[6]) / whole
    values = (busy, ours, main, rest[0], sum(rest[1:]), adb, other, kernel, irq, busy - ours - adb - other - kernel - irq)
    out = dict(zip(ROWS, (round(v, 2) for v in values)))
    if ui in a["wakes"] and ui in b["wakes"]:
        out[WAKES] = round((b["wakes"][ui] - a["wakes"][ui]) / (b["at"] - a["at"]), 1)
    return out


def check(got, mode):
    """The goggles must have been in the mode that the person named, all the time."""
    on = ["analog ON" in got.get(k, "") for k in "BA"]
    if on[0] != on[1]:
        sys.exit("Analog was opened or closed during the measurement: nothing saved")
    if on[0] != (mode == "viewer"):
        sys.exit(f"Analog is {'open' if on[0] else 'closed'}, so this is not `{mode}`: nothing saved")
    texts = [s["video"] for s in got["samples"]]
    if mode == "viewer" and any(x == y for x, y in zip(texts, texts[1:])):
        sys.exit("the viewer's statistics do not change, is there a picture? Nothing saved")


def measure(mode):
    root = os.environ.get("MODE_LOAD_ROOT", "")     # for the test
    script = SAMPLE.replace("ROOT", root).replace("WINDOWS_", str(WINDOWS)).replace("SECONDS_", str(SECONDS))
    adb = shlex.split(os.environ.get("ADB", "adb"))
    if os.environ.get("ADB_SERIAL"):
        adb += ["-s", os.environ["ADB_SERIAL"]]
    try:
        run = subprocess.run(adb + ["shell", script], capture_output=True, text=True, timeout=WINDOWS*SECONDS + 30)
    except subprocess.TimeoutExpired:
        sys.exit("the goggles did not answer in time; a shell of this check may still run there: look at ps")
    got = parse(run.stdout)
    if not got["done"] or len(got["samples"]) != WINDOWS + 1:
        sys.exit("no complete answer from the goggles: " + (run.stderr.strip() or "is one device connected?"))
    check(got, mode)
    s = got["samples"]
    return [window(a, b, got["ui"]) for a, b in zip(s, s[1:])], got["log"]


def table(saved):
    have = [m for m in MODES if saved.get(m)]
    print(f"{'% of the one core':34}" + "".join(f"{m + ' (' + str(len(saved[m])) + ')':>22}" for m in have))
    for row in (*ROWS, WAKES):
        line = f"{row:34}"
        for m in have:
            v = [w[row] for w in saved[m] if row in w]
            line += f"{(f'{sum(v)/len(v):.1f}  ({min(v):.1f}-{max(v):.1f})' if v else '-'):>22}"
        print(line)
    print("mean (least-most) of the windows, whose number is after the mode")


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in (*MODES, "table"):
        sys.exit(__doc__)
    path = Path(os.environ.get("MODE_LOAD_SAVED", SAVED))
    saved = json.loads(path.read_text()) if path.exists() else {}
    mode = sys.argv[1]
    if mode != "table":
        windows, log = measure(mode)
        saved.setdefault(mode, []).extend(windows)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(saved, indent=1))
        print("last changes of channel in DJI's log:", *(log or ["none found: ask the person which screen they see"]), sep="\n  ")
    if not saved:
        sys.exit("nothing measured yet")
    table(saved)


if __name__ == "__main__":
    main()
