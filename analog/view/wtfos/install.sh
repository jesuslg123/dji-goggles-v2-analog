#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Install analog-vrx viewer & CLI tools onto DJI Goggles V2 with wtfos.
# Uses wtfos-modloader's /opt/etc/preload.d/dji_gls_wm150/ directory so dji_gls_wm150
# loads libanalog_view.so cleanly at boot without triggering /dev/watchdog.
#
# usage: install.sh [--auto]
#   --auto   also choose the experimental automatic mode, where Analog starts both DSPs.
#            Without it the chosen video source stays as it is.
set -e
AUTO=
case "$1" in
    "") ;;
    --auto) AUTO=1 ;;
    *) echo "usage: $0 [--auto]"; exit 2 ;;
esac
DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$DIR/dist"
ADB="${ADB:-adb}"
[ -n "$ADB_SERIAL" ] && ADB="$ADB -s $ADB_SERIAL"
MODULE="$DIR/../build/analog_dma.ko"

for f in libanalog_view.so analog_tune stream_consumer analog_dsp analog_dsp.img analog_dsp_big.img; do
    [ -f "$DIST/$f" ] || { echo "$f is missing: run analog/view/build.sh first"; exit 1; }
done

sum() { { md5sum "$1" 2>/dev/null || md5 -r "$1"; } | cut -c1-32; }

# Copy beside the old file, check, then rename: the running UI may have the old one open.
put() {
    $ADB push "$1" "$2.new"
    got=$($ADB shell "chmod $3 $2.new && md5sum $2.new" | cut -c1-32)
    [ "$got" = "$(sum "$1")" ] || { $ADB shell "rm -f $2.new"; echo "the copy of $2 is wrong; the old file was kept"; exit 1; }
    $ADB shell "mv $2.new $2"
}

$ADB shell "mkdir -p /opt/etc/preload.d/dji_gls_wm150 /opt/share/applications /blackbox"
put "$DIST/libanalog_view.so" /opt/etc/preload.d/libanalog_view.so 755
$ADB shell "ln -sf /opt/etc/preload.d/libanalog_view.so /opt/etc/preload.d/dji_gls_wm150/libanalog_view.so"
put "$DIR/wtfos/analog-vrx.desktop" /opt/share/applications/analog-vrx.desktop 644
put "$DIST/analog_tune" /blackbox/analog_tune 755
put "$DIST/stream_consumer" /blackbox/stream_consumer 755
put "$DIST/analog_dsp" /blackbox/analog_dsp 755
put "$DIST/analog_dsp.img" /blackbox/analog_dsp.img 644
put "$DIST/analog_dsp_big.img" /blackbox/analog_dsp_big.img 644
if [ -f "$MODULE" ]; then
    put "$MODULE" /blackbox/analog_dma.ko 644
    put "$DIR/wtfos/S99analog_dma" /opt/etc/init.d/S99analog_dma 755
else
    echo "NOTE: analog/build/analog_dma.ko is not built, so the kernel module was not copied."
    echo "      'snap' needs it, and 'auto' falls back to it: run analog/kmod/build.sh and install again."
fi

# The top menu entry comes from wtfos-modloader's own library.
menu=$($ADB shell "[ -f /opt/lib/libmenu_hook.so ] && ln -sf /opt/lib/libmenu_hook.so /opt/etc/preload.d/dji_gls_wm150/libmenu_hook.so && echo yes" | tr -d '\r')
if [ "$menu" != yes ]; then
    echo "NOTE: /opt/lib/libmenu_hook.so is not there, so there will be no 'Analog' in the top menu."
    echo "      It comes with the wtfos-modloader package (seen in 0.2.2)."
fi

if [ -n "$AUTO" ]; then
    $ADB shell "echo auto > /blackbox/analog_view.mailbox"
fi
$ADB shell sync
source=$($ADB shell "cat /blackbox/analog_view.mailbox 2>/dev/null" | tr -d '\r')
channel=$($ADB shell "cat /blackbox/analog_view.ch 2>/dev/null" | tr -d '\r')

echo "Installed. Video source: ${source:-NOT CHOSEN}. Channel: ${channel:-NOT CHOSEN}."
[ -n "$source" ] || echo "  adb shell 'echo snap > /blackbox/analog_view.mailbox'   # or: auto"
[ -n "$channel" ] || echo "  adb shell 'echo R1 > /blackbox/analog_view.ch'"
echo "Reboot the goggles so wtfos-modloader loads the viewer."
