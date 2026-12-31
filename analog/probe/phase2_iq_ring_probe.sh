#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# phase2_iq_ring_probe.sh: Measure the exact end address of the live IQ ring starting at 0xFAD76780.
#
# Reads 352 KB from 0xFAD70000..0xFADC8000 (entirely inside the 4 MB Non-Secure baseband SRAM
# 0xFAB00000..0xFAF00000 -> safe against TZASC). Takes 6 snapshots spaced ~100 ms apart so
# ring_end.py on the Mac can locate the exact byte where live IQ stops changing.
set -e

OUT="/blackbox/phase2_ring"
mkdir -p "$OUT"
rm -f "$OUT"/*.bin

# 0xFAD70000 / 1024 = 4109760; 352 KB covers 0xFAD70000..0xFADC8000 (32 KB past 0xFADC0000)
for k in 1 2 3 4 5 6; do
    busybox dd if=/dev/fmem bs=1024 skip=4109760 count=352 of="$OUT/ring_${k}.bin" 2>/dev/null
    busybox usleep 100000 2>/dev/null || true
done

echo "Done. Pull with: adb pull $OUT analog/probe/captures/phase2_ring"
echo "Analyze with: python3 analog/probe/ring_end.py analog/probe/captures/phase2_ring/ring_*.bin"
