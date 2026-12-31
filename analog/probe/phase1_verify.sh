#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# phase1_verify.sh: Run on the DJI Goggles V2 to verify Phase 1 (fixed RX-only tuning).
#
# Usage (on goggles via adb shell):
#   sh /blackbox/phase1_verify.sh R1
#
# Expects /blackbox/analog_tune to be pushed first.
# Dumps RF config registers (0xF8000000, 64 KB) before/after and 10 consecutive IQ dumps
# (0xFAD40000, 512 KB each) into /blackbox/phase1_verify/ for analysis on the Mac with
# rfcfg.py and iqan.py / finepsd.py.
set -e

CH="${1:-R1}"
OFFSET="${2:--2}"
OUT="/blackbox/phase1_verify"
TUNE="/blackbox/analog_tune"

[ -x "$TUNE" ] || { echo "error: $TUNE not found or not executable"; exit 1; }

mkdir -p "$OUT"
rm -f "$OUT"/*.bin "$OUT"/tune.log

echo "=== Phase 1 verification: channel=$CH offset=$OFFSET MHz ==="
busybox dd if=/dev/fmem bs=1024 skip=4063232 count=64 of="$OUT/rf_before.bin" 2>/dev/null

"$TUNE" "$CH" --offset "$OFFSET" | tee "$OUT/tune.log"
sleep 1

# Take 5 RF register snapshots spaced ~0.4 s apart to confirm zero channel hopping
for k in 1 2 3 4 5; do
    busybox dd if=/dev/fmem bs=1024 skip=4063232 count=64 of="$OUT/rf_after_${k}.bin" 2>/dev/null
    busybox usleep 400000 2>/dev/null || sleep 1
done

# Take 10 consecutive IQ dumps (0xFAD40000 = 4109568 * 1024, 512 KB)
for k in 01 02 03 04 05 06 07 08 09 10; do
    busybox dd if=/dev/fmem bs=1024 skip=4109568 count=512 of="$OUT/iq_${k}.bin" 2>/dev/null
    busybox usleep 200000 2>/dev/null || true
done

echo "Done. Pull with: adb pull $OUT analog/probe/captures/phase1_${CH}"
