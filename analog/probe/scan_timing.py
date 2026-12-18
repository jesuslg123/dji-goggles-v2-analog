# SPDX-License-Identifier: GPL-2.0-only
"""Offline timing audit of scan_bringup.sh stats_*.txt or dmesg_stats.txt."""
import argparse
from pathlib import Path
import re

KEEPER = re.compile(
    r"scan_keeper (\d+|idle:\d+): (\d+) s, refreshes=(\d+) "
    r"\(run mean (\d+) ms max (\d+) ms\), polls=(\d+) .*>=60ms=(\d+)"
)
WINDOW = re.compile(
    r"\[\s*([\d.]+)\].*analog_fm: 30s pub=(\d+) fill=(\d+) sq_ms=(\d+) missed=(\d+)"
    r".*edge ms <\.8:(\d+) \.8-1\.2:(\d+) 1\.2-1\.8:(\d+) 1\.8-2\.5:(\d+) 2\.5-5:(\d+) >5:(\d+)"
)


def report(lines):
    previous = None
    for line in lines:
        keeper = KEEPER.search(line)
        if keeper:
            mode = keeper[1]
            seconds, attempts, mean, peak, polls, idle = map(int, keeper.groups()[1:])
            # t_last is set AFTER waitpid. There is no per-attempt timestamp.
            cooldown = 200 if mode.startswith("idle:") else int(mode)
            cycle = f"~{mean + cooldown}ms" if attempts else "n/a"
            yield (f"  {mode} ({seconds}s) attempts={attempts} mean/max={mean}/{peak}ms "
                   f"mean+cooldown={cycle} polls={polls} idle>=60ms={idle}")
            previous = None
            continue
        window = WINDOW.search(line)
        if not window:
            continue
        stamp = float(window[1])
        pub, fill, squelch, missed, *bins = map(int, window.groups()[1:])
        if not sum(bins) or not (pub + fill) or missed > pub:
            raise ValueError("invalid or empty slot counters")
        regular = 100 * bins[1] / sum(bins)
        # Compare only adjacent complete log windows. 'missed' is already in pub.
        elapsed = (stamp - previous) * 1000 if previous is not None else None
        previous = stamp
        delta = residual = "n/a"
        if elapsed is not None and 30000 - 10 <= elapsed <= 30000 + 100:
            excess = pub + fill - elapsed
            delta = f"{excess:+.1f}ms"
            residual = f"{excess - missed:+.1f}ms"
        yield (f"  t={stamp:.3f} regular={regular:.2f}% >=5ms={bins[-1]} "
               f"fill={fill}ms squelch={squelch}ms second_slot={missed} "
               f"stream={pub + fill}ms delta={delta} delta_minus_second={residual}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.logs:
        try:
            rows = list(report(path.read_text().splitlines()))
        except (OSError, ValueError) as error:
            parser.error(f"{path}: {error}")
        if not rows:
            parser.error(f"{path}: no timing records")
        print(path.name, *rows, sep="\n")


if __name__ == "__main__":
    main()
