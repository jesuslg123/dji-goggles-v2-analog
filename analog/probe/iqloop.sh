#!/system/bin/sh
# Read-only loop: every ~2 s dump RF config records (0xF8000000, 64 KB) and the IQ buffer region (0xFAD40000, 512 KB).
OUT=/blackbox/iqloop
busybox rm -rf $OUT; busybox mkdir -p $OUT
i=0
while [ $i -lt 45 ]; do
    t=$((100 + i))
    cat /proc/uptime > $OUT/t${t}_uptime.txt
    busybox dd if=/dev/fmem of=$OUT/t${t}_F8000000.bin bs=1024 skip=$((0xF8000 * 4)) count=64 2>/dev/null
    busybox dd if=/dev/fmem of=$OUT/t${t}_FAD40000.bin bs=1024 skip=$((0xFAD40 * 4)) count=512 2>/dev/null
    logcat -d | grep "V5 fSINR" | tail -1 > $OUT/t${t}_log.txt
    i=$((i + 1))
    sleep 2
done
echo done > $OUT/DONE
