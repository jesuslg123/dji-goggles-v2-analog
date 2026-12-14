#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Uninstall analog-vrx from DJI Goggles V2.
set -e
ADB="${ADB:-adb}"
[ -n "$ADB_SERIAL" ] && ADB="$ADB -s $ADB_SERIAL"
$ADB shell "rm -f /opt/etc/preload.d/dji_gls_wm150/libanalog_view.so /opt/etc/preload.d/libanalog_view.so /opt/share/applications/analog-vrx.desktop /blackbox/analog_view.mailbox /blackbox/analog_view.ch /blackbox/analog_view.start /blackbox/analog_view.stop"
echo "Uninstalled analog-vrx. Reboot the goggles to restore stock GUI."
