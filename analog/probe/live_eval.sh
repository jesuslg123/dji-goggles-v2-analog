#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Objective live evaluation: load a candidate analog_dma.ko on the Goggles (USB ADB only), record 3 s
# of the continuous FM stream of the tuned VTX into RAM tmpfs (/tmp/eval.raw, zero flash stall!)
# (RX-only, SILENT_IND restored right after), pull it and decode it on the Mac with cvbs_decoder.
#
#   live_eval.sh LABEL [FS_HZ=10240000] [pal|ntsc] [CHANNEL] [KO]
#
# Set ADB_SERIAL if more than one device is connected.
# Writes analog/build/eval/LABEL.raw and LABEL_{sheet,f1,f2,f3}.png (24-bit RGB PNG)
set -e
LABEL=${1:?label}
FS=${2:-10240000}
STD=${3:-ntsc}
CH=${4:-R1}
KO=${5:-}
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=$HERE/build/eval
mkdir -p "$OUT"
ADB="adb${ADB_SERIAL:+ -s $ADB_SERIAL}"
if [ -n "$KO" ]; then
    $ADB push "$KO" /tmp/analog_dma_eval.ko >/dev/null
    $ADB shell "rmmod analog_dma 2>/dev/null || true; insmod /tmp/analog_dma_eval.ko; dmesg | tail -2"
fi
$ADB push "$HERE/build/cap_fm" /tmp/cap_fm >/dev/null
$ADB shell "chmod 755 /tmp/cap_fm; /blackbox/analog_tune $CH >/dev/null 2>&1; sleep 1; /tmp/cap_fm 3 /tmp/eval.raw $FS 2>&1 | grep -v linker; /blackbox/analog_tune --restore 2>&1 | grep ok"
$ADB pull /tmp/eval.raw "$OUT/$LABEL.raw" >/dev/null
$ADB shell "rm -f /tmp/eval.raw /tmp/cap_fm /tmp/analog_dma_eval.ko"
"$HERE/build/fm_offline" "$OUT/$LABEL.raw" "$FS" "$STD" "$OUT/$LABEL"
