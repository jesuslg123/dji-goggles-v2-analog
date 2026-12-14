#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Read-only fast sampler of the RF configuration ring, to time the search hops (test P0b).
#
# Reads an 8 KB slice of the 0xF8000000 region (offset 0xA000, where the RF config records
# live) as fast as the shell allows, for DURATION seconds, and stamps every read with the uptime.
# Only a region that bin/sdrs_log itself dumps is read. Output (gzipped at the end):
#   times.txt       one uptime value (seconds, 10 ms resolution) per sample
#   slices.bin.gz   the 8192-byte slices, concatenated, in the same order
# Summarise on the PC with hopsum.py.
#
# Usage: hoploop.sh [duration_s=60] [outdir=/blackbox/iq_p0b]
DURATION=${1:-60}
OUT=${2:-/blackbox/iq_p0b}
case "$OUT" in
    /blackbox/*) ;;
    *) echo "outdir must be under /blackbox"; exit 1 ;;
esac
busybox rm -rf "$OUT"; busybox mkdir -p "$OUT"
SKIP=$((0xF8000 * 4 + 40))        # 0xF800A000 in 1 KB units
read start rest < /proc/uptime
END=$(( ${start%.*} + DURATION ))
n=0
while [ $n -lt 20000 ]; do
    read up rest < /proc/uptime
    [ ${up%.*} -ge $END ] && break
    echo $up >> $OUT/times.txt
    busybox dd if=/dev/fmem bs=1024 skip=$SKIP count=8 2>/dev/null >> $OUT/slices.bin
    n=$((n + 1))
    usleep 4000     # without it the loop runs at ~140 Hz and hogs the only CPU core
done
busybox gzip -f $OUT/slices.bin
echo "$n samples" > $OUT/DONE
