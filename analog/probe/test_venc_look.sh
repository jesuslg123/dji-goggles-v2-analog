#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# venc_look on a file, and venc_look.sh with a made-up adb.
set -eu
cd "$(dirname "$0")/.."
D=build/venc; rm -rf $D; mkdir -p $D/view/dist $D/probe
${CC:-cc} -Wall -Wextra -DVENC_MEM='"build/venc/mem"' -DVENC_PAGE=0u -o $D/look probe/venc_look.c
page() { python3 -c "import sys;b=bytearray(4096);b[0x400:0x404]=int(sys.argv[1],16).to_bytes(4,'little');open('$D/mem','wb').write(b)" "$1"; }
want() { echo "$2" | grep -q "$1" || { echo "FAIL: no '$1' in: $2"; exit 1; }; }
page 02c801e0; want "712x480.*can read" "$($D/look --read-once)"
page 02c80240; want "712x576.*can read" "$($D/look --read-once)"
page 0; want "no answer" "$($D/look --read-once)"
page ffffffff; want "no answer" "$($D/look --read-once)"
if $D/look >/dev/null 2>&1; then echo "FAIL: reads without being told to"; exit 1; fi
[ "$(grep -c 'PROT_WRITE\|O_RDWR' probe/venc_look.c)" = 0 ] || { echo "FAIL: it can write"; exit 1; }

cp probe/venc_look.sh $D/probe/; touch $D/view/dist/venc_look
cat > $D/adb <<'A'
#!/bin/sh
echo "$*" >> "$LOG"
case "$*" in
*getprop*) echo "$VERSION" ;;
*uptime*) n=$(cat "$LOG.n" 2>/dev/null || echo 0); echo $((n + 1)) > "$LOG.n"
          if [ "$n" = 0 ]; then echo 500; else echo "$AFTER"; fi ;;
*--read-once*) echo "value" ;;
esac
A
printf '#!/bin/sh\n' > $D/sleep; chmod +x $D/adb $D/sleep
run() { # version, uptime afterwards, mode
    rm -f $D/log $D/log.n
    PATH="$PWD/$D:$PATH" ADB="$PWD/$D/adb" LOG="$PWD/$D/log" VERSION=$1 AFTER=$2 sh $D/probe/venc_look.sh $3 2>&1 || true
}
want "still run" "$(run 10.05.20.64 515 read)"
want "restarted" "$(run 10.05.20.64 9 read)"
want "stopped answering" "$(run 10.05.20.64 '' read)"
want "not '9.9'" "$(run 9.9 515 read)"
grep -q -- --read-once $D/log && { echo "FAIL: reads on another firmware"; exit 1; }
run 10.05.20.64 515 look >/dev/null
grep -qE -- "--read-once|push|/dev/mem" $D/log && { echo "FAIL: look touches the hardware"; exit 1; }
run 10.05.20.64 515 "" >/dev/null
[ ! -f $D/log ] || { echo "FAIL: talks to the goggles without a mode"; exit 1; }
echo "venc_look passed"
