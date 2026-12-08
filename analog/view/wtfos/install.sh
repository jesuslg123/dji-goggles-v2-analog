#!/bin/sh
# Install analog-vrx viewer & CLI tools onto DJI Goggles V2 with wtfos.
# Uses wtfos-modloader's /opt/etc/preload.d/dji_gls_wm150/ directory so dji_gls_wm150
# loads libanalog_view.so cleanly at boot without triggering /dev/watchdog.
set -e
DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$DIR/dist"
ADB="${ADB:-adb}"
[ -n "$ADB_SERIAL" ] && ADB="$ADB -s $ADB_SERIAL"

[ -f "$DIST/libanalog_view.so" ] || { echo "Run analog/view/build.sh first"; exit 1; }

$ADB shell "mkdir -p /opt/etc/preload.d/dji_gls_wm150 /opt/share/applications /blackbox"
$ADB push "$DIST/libanalog_view.so" /opt/etc/preload.d/libanalog_view.so
$ADB shell "chmod 755 /opt/etc/preload.d/libanalog_view.so && ln -sf /opt/etc/preload.d/libanalog_view.so /opt/etc/preload.d/dji_gls_wm150/libanalog_view.so"
$ADB shell "[ -f /opt/lib/libmenu_hook.so ] && ln -sf /opt/lib/libmenu_hook.so /opt/etc/preload.d/dji_gls_wm150/libmenu_hook.so || true"
$ADB push "$DIR/wtfos/analog-vrx.desktop" /opt/share/applications/analog-vrx.desktop
$ADB push "$DIST/analog_tune" /blackbox/analog_tune
$ADB push "$DIST/stream_consumer" /blackbox/stream_consumer
$ADB shell "chmod +x /blackbox/analog_tune /blackbox/stream_consumer"

echo "Installed analog-vrx into /opt/etc/preload.d/dji_gls_wm150/."
echo "Optional config before reboot:"
echo "  echo snap > /blackbox/analog_view.mailbox       # or vring:0B6DA000"
echo "  echo R1   > /blackbox/analog_view.ch"
echo "Reboot the goggles so wtfos-modloader loads libanalog_view.so cleanly."
