#!/bin/sh
# Install analog-vrx viewer & CLI tools onto DJI Goggles V2 with wtfos.
# Avoids manually killing dji_gls_wm150_original (which triggers /dev/watchdog).
set -e
DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$DIR/dist"

[ -f "$DIST/libanalog_view.so" ] || { echo "Run analog/view/build.sh first"; exit 1; }

adb shell "mkdir -p /opt/lib /opt/etc/modloader.d /blackbox"
adb push "$DIST/libanalog_view.so" /opt/lib/libanalog_view.so
adb push "$DIR/wtfos/analog-vrx.json" /opt/etc/modloader.d/analog-vrx.json
adb push "$DIST/analog_tune" /blackbox/analog_tune
adb push "$DIST/stream_consumer" /blackbox/stream_consumer
adb shell "chmod +x /blackbox/analog_tune /blackbox/stream_consumer"

echo "Installed analog-vrx. Configure mode before rebooting, e.g.:"
echo "  adb shell 'echo vring:0B6DA000 > /blackbox/analog_view.mailbox'"
echo "  adb shell 'echo R1 > /blackbox/analog_view.ch'"
echo "Then reboot the goggles so wtfos-modloader loads libanalog_view.so cleanly."
