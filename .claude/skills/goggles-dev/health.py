#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Health of the analog viewer on connected goggles. Only reads. usage: health.py [SECONDS]   (default 10, 2 to 30)

Prints which viewer is loaded, whether both DSPs run, the video counters, memory, and CPU by thread.
"""
import os
import shlex
import subprocess
import sys

LIB = "/opt/etc/preload.d/libanalog_view.so"
SAMPLE = r"""
set -- $(ps | grep dji_gls_wm150_original | grep -v grep); p=$2
[ -n "$p" ] || { echo "E no DJI UI"; exit; }
echo "I $(ls -i LIB)"; grep LIB_NAME /proc/$p/maps | sed 's/^/L /'
echo "S source $(cat /blackbox/analog_view.mailbox 2>/dev/null), channel $(cat /blackbox/analog_view.ch 2>/dev/null)"
echo "S loader $(ps | grep -c '/blackbox/analog_dsp$'), kernel module $(grep -c '^analog_dma ' /proc/modules)"
for i in 1 2; do
echo "T $(cat /proc/uptime)"; grep '^cpu ' /proc/stat
echo M $(grep -E '^(MemAvailable|SUnreclaim)' /proc/meminfo) UI: $(grep -E 'VmRSS|Threads' /proc/$p/status) files $(ls /proc/$p/fd | wc -l)
echo "V $(cat /blackbox/analog_view.stats 2>/dev/null)"
cat /proc/$p/task/*/stat 2>/dev/null | sed 's/^/H /'; cat /proc/[0-9]*/stat 2>/dev/null | sed 's/^/P /'
[ $i = 1 ] && sleep SECONDS_
done
tail -n 200 /blackbox/analog_view.log | grep -E 'analog_dsp:|DSP|DSPs|dsp drawing' | tail -n 4 | sed 's/^/G /'
"""


def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 10
    if not 2 <= seconds <= 30:
        sys.exit(__doc__)
    script = SAMPLE.replace("LIB_NAME", LIB.rsplit("/", 1)[1]).replace("LIB", LIB).replace("SECONDS_", str(seconds))
    adb = shlex.split(os.environ.get("ADB", "adb"))
    if os.environ.get("ADB_SERIAL"):
        adb += ["-s", os.environ["ADB_SERIAL"]]
    try:
        out = subprocess.run(adb + ["shell", script], capture_output=True, text=True, timeout=seconds + 25)
    except subprocess.TimeoutExpired:
        sys.exit("the goggles did not answer in time; a shell of this check may still run there: look at ps")
    inode, loaded, samples = None, set(), []
    for line in out.stdout.replace("\r", "").replace("\0", "").splitlines():
        kind, _, rest = line.partition(" ")
        if kind == "E":
            sys.exit(rest)
        elif kind == "I":
            inode = rest.split()[0] if rest else None
        elif kind == "L":
            loaded.add(rest.split()[4])
        elif kind == "S":
            print(rest)
        elif kind == "T":
            samples.append({"at": float(rest.split()[0]), "use": {}})
        elif kind == "cpu":
            samples[-1]["cpu"] = [int(v) for v in rest.split()[:8]]
        elif kind in ("M", "V"):
            samples[-1][kind] = rest
        elif kind in ("H", "P") and ")" in rest:
            head, tail = rest.rsplit(")", 1)
            pid, name = head.split(" (", 1)
            # The main thread has the number of the process: keep them apart.
            samples[-1]["use"][pid + (" thread" if kind == "H" else "")] = (name, sum(map(int, tail.split()[11:13])))
        elif kind == "G":
            print("log:", rest)
    if len(samples) != 2 or "cpu" not in samples[1]:
        sys.exit("no complete answer from the goggles: " + (out.stderr.strip() or "is one device connected?"))
    print("viewer:", "NOT LOADED" if not loaded else "the installed one" if loaded == {inode} else "STALE, reboot to load the installed one")
    a, b = samples
    for s in samples:
        print(f"\nat {s['at']:.0f} s\n  {s['M']}\n  {s['V'] or 'no video statistics'}")
    used = [y - x for x, y in zip(a["cpu"], b["cpu"])]
    print(f"\nCPU busy {100*(1 - (used[3] + used[4])/sum(used)):.1f} %, by thread (a process also counts its threads):")
    span = b["at"] - a["at"]
    rows = sorted(((v[1] - a["use"].get(p, (0, 0))[1], p, v[0]) for p, v in b["use"].items()), reverse=True)
    for ticks, pid, name in rows[:8]:
        print(f"  {ticks/span:5.1f} %  {pid:<12} {name}")


if __name__ == "__main__":
    main()
