#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Uninstall analog-vrx from DJI Goggles V2: all that install.sh copied, and the viewer's settings.
# The log stays, and so does the link to wtfos-modloader's menu library, which other mods may use.
set -e
ADB="${ADB:-adb}"
[ -n "$ADB_SERIAL" ] && ADB="$ADB -s $ADB_SERIAL"
V=/blackbox/analog_view
for f in /opt/etc/preload.d/dji_gls_wm150/libanalog_view.so /opt/etc/preload.d/libanalog_view.so \
         /opt/share/applications/analog-vrx.desktop /opt/etc/init.d/S99analog_dma \
         /blackbox/analog_dma.ko /blackbox/analog_tune /blackbox/stream_consumer /blackbox/analog_dsp \
         /blackbox/analog_dsp.img /blackbox/analog_dsp_big.img $V.scale $V.mailbox $V.ch $V.start $V.stop $V.off $V.stats; do
    $ADB shell "rm -f $f"
done
$ADB shell sync
echo "Uninstalled analog-vrx. Reboot the goggles to restore stock GUI."
