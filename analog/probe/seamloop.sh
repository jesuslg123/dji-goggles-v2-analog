#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Read-only. Dumps the 512 KB region 0xFAD40000 (IQ buffer at +0x36780) with different dd block sizes,
# to see whether the seams (phase jumps) in the copy depend on how the copy is made.
# Each dump: seam_<bs>_<n>.bin, with uptime before/after in seam_<bs>_<n>.t.
#
# Usage: seamloop.sh [rounds=4] [outdir=/blackbox/iq_seam]
ROUNDS=${1:-4}
OUT=${2:-/blackbox/iq_seam}
case "$OUT" in
    /blackbox/*) ;;
    *) echo "outdir must be under /blackbox"; exit 1 ;;
esac
busybox rm -rf "$OUT"; busybox mkdir -p "$OUT"
BASE_K=$((0xFAD40 * 4))   # in 1 KB units: the shell has 32-bit arithmetic, 0xFAD40000 overflows
n=0
while [ $n -lt $ROUNDS ]; do
    for bs in 1024 2048 4096; do   # 65536 and up reboots the goggles
        count=$((524288 / bs))
        read a rest < /proc/uptime
        busybox dd if=/dev/fmem of=$OUT/seam_${bs}_$n.bin bs=$bs skip=$((BASE_K / (bs / 1024))) count=$count 2>/dev/null
        read b rest < /proc/uptime
        echo "$a $b" > $OUT/seam_${bs}_$n.t
        usleep 300000
    done
    n=$((n + 1))
done
echo done > $OUT/DONE
