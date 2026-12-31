#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Read-only. How is the IQ buffer (0xFAD76780, 301184 bytes) updated? Reads 4 KB windows spread over it, many
# times, printing a checksum per window with a timestamp. Windows that change between reads are being written.
# Only the 0xFAD40000 region (which bin/sdrs_log itself dumps) is read.
#
# Usage: wptr.sh [rounds=200]
ROUNDS=${1:-200}
BASE=$((0xFAD76))          # 4 KB units
r=0
while [ $r -lt $ROUNDS ]; do
    read up rest < /proc/uptime
    line="$up"
    for j in 0 8 16 24 32 40 48 56 64 70; do
        c=$(busybox dd if=/dev/fmem bs=4096 skip=$((BASE + j)) count=1 2>/dev/null | busybox cksum)
        line="$line ${c%% *}"
    done
    echo "$line"
    r=$((r + 1))
done
