# SPDX-License-Identifier: GPL-2.0-only
"""Rank persistent processes from two Linux /proc snapshots. No writes on target."""
import argparse
from pathlib import Path
import subprocess

# Use shell builtins, avoiding one fork per process on the single A7.
SNAPSHOT = """snapshot() {
    read -r line < /proc/stat || exit 1
    echo "$line"
    for f in /proc/[0-9]*/stat; do
        if read -r line 2>/dev/null < "$f"; then echo "$line"; fi
    done
}
snapshot
sleep 10
snapshot
"""


def parse(text):
    samples = []
    for line in text.splitlines():
        if line.startswith('cpu '):
            ticks = list(map(int, line.split()[1:9]))
            if len(ticks) != 8:
                raise ValueError('incomplete cpu counters')
            tasks = {}
            samples.append((sum(ticks), ticks[3], tasks))
        elif samples and line[:1].isdigit():
            pid, _, tail = line.partition(' (')
            if not pid.isdigit():
                continue
            name, _, rest = tail.rpartition(') ')
            fields = rest.split()
            if len(fields) < 20:
                raise ValueError('short process record')
            # stat fields 14, 15 and 22. Exclude waited-for child CPU.
            key = (int(pid), int(fields[19]), name)
            tasks[key] = int(fields[11]) + int(fields[12])
    if len(samples) != 2 or not all(r[2] for r in samples):
        raise ValueError('need two nonempty snapshots')
    return samples


def thread_snapshot(pid):
    if pid <= 0:
        raise ValueError('expected a positive PID')
    return SNAPSHOT.replace('/proc/[0-9]*/stat', f'/proc/{pid}/task/[0-9]*/stat')


def report(samples, threads=False):
    (start, idle, before), (end, idle_end, after) = samples
    total = end - start
    if total <= 0 or not 0 <= idle_end - idle <= total:
        raise ValueError('invalid CPU interval')
    busy = total - (idle_end - idle)
    deltas = [(after[k] - before[k], k) for k in before.keys() & after.keys()]
    if any(d < 0 for d, _ in deltas):
        raise ValueError('process counter decreased')
    if threads:
        print(f'matched threads {len(deltas)}  CPU {100*sum(d for d, _ in deltas)/total:.2f}%')
    else:
        print(f'non-idle {100*busy/total:.2f}%  matched {len(deltas)}  '
              f'unattributed {100*(busy-sum(d for d, _ in deltas))/total:.2f}%')
    for delta, (pid, _, name) in sorted(deltas, reverse=True):
        if delta:
            print(f'{100*delta/total:6.2f}% {pid:6d} {name}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--file', type=Path, help='replay a saved pair of snapshots')
    source.add_argument('--adb-serial', help='authorized device, read-only 10 s sample')
    parser.add_argument('--threads', type=int, metavar='PID',
                        help='sample one process by thread, or replay its thread stat file')
    args = parser.parse_args()
    if args.threads is not None and args.threads <= 0:
        parser.error('expected a positive PID')
    if args.file:
        text = args.file.read_text()
    else:
        script = thread_snapshot(args.threads) if args.threads else SNAPSHOT
        text = subprocess.check_output(['adb', '-s', args.adb_serial, 'shell', script],
                                       text=True, timeout=30)
    report(parse(text), threads=args.threads is not None)


if __name__ == '__main__':
    main()
