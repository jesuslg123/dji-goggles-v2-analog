#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# iq_probe.sh: snapshot the radio DSP memories while the radio is receiving, to find
# where the IQ samples live. Runs ON THE GOGGLES (adb shell, root via wtfos).
#
# READ-ONLY: it only reads physical memory through /dev/fmem, the same way the stock
# tools do (bin/sdrs_log dumps these exact regions with "busybox dd if=/dev/fmem";
# bin/dump_p1_bw.sh reads DDR the same way).
#
# Caution [S]: the stock tool only reads the DSP-internal regions (0xF8..-0xFA..)
# AFTER a DSP has crashed. Reading them while the DSPs run has not been tried; it
# could disturb the link or, worst case, hang the bus until reboot. Start with one
# small region:   REGIONS="F8000000:64" iq_probe.sh 1
#
# Usage:  iq_probe.sh [snapshots] [outdir]
#   snapshots  number of back-to-back snapshots (default 2; >=2 lets the analyzer
#              tell live buffers from static tables)
#   outdir     default /blackbox/iqprobe
#   REGIONS    env override, "HEXADDR:KB HEXADDR:KB ..."
#   SET        env: "dsp" (default, DSP-internal memories only, ~1.7 MB per snapshot)
#                   "all" (adds the DDR regions from sdrs_log, ~15 MB per snapshot)
#
# Then on the PC:  adb pull /blackbox/iqprobe  and run iq_find on the files.

N=${1:-2}
OUT=${2:-/blackbox/iqprobe}
BB=busybox

# Region table copied from bin/sdrs_log (name dsp_mem_<ADDR>_<KB>.bin, dd bs=1K).
DSP_REGIONS="F8000000:64 F8800000:512 F9000000:512 FAC52000:88 FAD40000:512 FFFC0000:16"
DDR_REGIONS="0B6DA000:5120 118FF000:4 11A00000:4100 11F00000:4096"

if [ -z "$REGIONS" ]; then
    if [ "$SET" = "all" ]; then
        REGIONS="$DSP_REGIONS $DDR_REGIONS"
    else
        REGIONS="$DSP_REGIONS"
    fi
fi

if [ ! -e /dev/fmem ]; then
    echo "no /dev/fmem on this device" >&2
    exit 1
fi

$BB mkdir -p "$OUT" || exit 1
{
    echo "date: $(date)"
    echo "uptime: $(cat /proc/uptime)"
    echo "regions: $REGIONS"
    echo "snapshots: $N"
    echo "build: $(getprop ro.build.display.id) $(getprop dji.build.version)"
} > "$OUT/info.txt"

i=0
while [ $i -lt $N ]; do
    for r in $REGIONS; do
        addr=${r%%:*}
        kb=${r##*:}
        # The device shell does 32-bit signed arithmetic: 0xF8000000/1024 goes negative.
        # Drop the low 3 hex digits (all region addresses are 4 KB aligned) and scale.
        skip=$((0x${addr%???} * 4))
        f="$OUT/s${i}_dsp_mem_${addr}_${kb}.bin"
        $BB dd if=/dev/fmem of="$f" bs=1024 skip=$skip count=$kb 2>/dev/null
        if [ ! -s "$f" ]; then
            echo "read failed: $addr ($kb KB)" >&2
        fi
    done
    echo "snapshot $i done"
    i=$((i + 1))
done
sync
echo "files in $OUT"
