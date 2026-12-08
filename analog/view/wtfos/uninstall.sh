#!/bin/sh
# Uninstall analog-vrx from DJI Goggles V2.
set -e
adb shell "rm -f /opt/etc/modloader.d/analog-vrx.json /opt/lib/libanalog_view.so /blackbox/analog_view.mailbox /blackbox/analog_view.ch /blackbox/analog_view.stop"
echo "Uninstalled analog-vrx. Reboot the goggles to restore stock GUI."
