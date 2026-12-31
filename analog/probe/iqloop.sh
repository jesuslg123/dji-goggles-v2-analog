#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Read-only loop. Every PERIOD seconds, COUNT times, dump:
#   0xFFFC0000  16 KB   CP status words (state, counter, mode, versions)
#   0xF8000000  64 KB   RF config records (tuned frequency, bandwidth, gain)
#   0xFAD40000 512 KB   region holding the IQ buffer (0xFAD76780)
# plus uptime and the last radio stats line from logcat. A random 0-1 s is added to every period: the
# radio's search cycle lasts 3.07 s, and a sampler with a steady period close to that locks onto one
# phase of it (P0 did, and never saw part of the cycle for minutes). Only regions that bin/sdrs_log itself
# dumps are read. Summarise the result on the PC with benchsum.py.
#
# Usage: iqloop.sh [count=45] [period_s=2] [outdir=/blackbox/iqloop]
COUNT=${1:-45}
PERIOD=${2:-2}
OUT=${3:-/blackbox/iqloop}
case "$OUT" in
    /blackbox/*) ;;
    *) echo "outdir must be under /blackbox"; exit 1 ;;
esac
busybox rm -rf "$OUT"; busybox mkdir -p "$OUT"
i=0
while [ $i -lt $COUNT ]; do
    t=$((100 + i))
    cat /proc/uptime > $OUT/t${t}_uptime.txt
    busybox dd if=/dev/fmem of=$OUT/t${t}_FFFC0000.bin bs=1024 skip=$((0xFFFC0 * 4)) count=16 2>/dev/null
    busybox dd if=/dev/fmem of=$OUT/t${t}_F8000000.bin bs=1024 skip=$((0xF8000 * 4)) count=64 2>/dev/null
    busybox dd if=/dev/fmem of=$OUT/t${t}_FAD40000.bin bs=1024 skip=$((0xFAD40 * 4)) count=512 2>/dev/null
    logcat -d | grep "V5 fSINR" | tail -1 > $OUT/t${t}_log.txt
    i=$((i + 1))
    sleep $PERIOD
    usleep $(( RANDOM % 1000 * 1000 ))   # 0-1 s jitter: the radio's search cycle is 3.07 s, a steady period near it locks the phase
done
echo done > $OUT/DONE
