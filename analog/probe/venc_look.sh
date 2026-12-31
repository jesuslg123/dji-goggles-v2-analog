#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Can Linux reach the video encoder? Run on the computer, with the person's go-ahead for that day.
#   venc_look.sh look    only reads files of the system: what Linux knows about the encoder and its clock
#   venc_look.sh read    ONE read of the encoder. MAY RESTART THE GOGGLES. Ask for exactly this first
# The steps, and what the answers mean: docs/dvr.md.
set -eu
cd "$(dirname "$0")/.."
ADB=${ADB:-adb}
BIN=view/dist/venc_look

on() { "$ADB" shell "$1" </dev/null | tr -d '\r'; }
up() { on 'cut -d. -f1 /proc/uptime' 2>/dev/null || true; }

case "${1:-}" in look | read) ;; *) sed -n '3,6p' "$0"; exit 2 ;; esac
version=$(on 'getprop dji.build.version')
[ "$version" = 10.05.20.64 ] || { echo "this is for firmware 10.05.20.64, not '$version'"; exit 1; }

if [ "$1" = look ]; then
    echo "== device tree: encoder nodes, and whether they are switched on"
    on 'for d in $(find /proc/device-tree/ -type d 2>/dev/null | grep -iE "venc|enc@|codec|fd20"); do
            echo "$d status=$(cat $d/status 2>/dev/null) compatible=$(cat $d/compatible 2>/dev/null)"; done'
    echo "== memory Linux has given to drivers"
    on 'grep -iE "fd2|enc|codec" /proc/iomem; true'
    echo "== clocks, if the system shows them"
    on 'grep -iE "enc|codec|vpu" /sys/kernel/debug/clk/clk_summary 2>/dev/null; true'
    echo "== interrupts"
    on 'grep -iE "enc|codec" /proc/interrupts; true'
    exit 0
fi

[ -f "$BIN" ] || { echo "build it first: sh analog/view/build.sh"; exit 1; }
before=$(up)
[ -n "$before" ] || { echo "the goggles do not answer"; exit 1; }
"$ADB" push "$BIN" /data/local/tmp/venc_look >/dev/null
on 'chmod 755 /data/local/tmp/venc_look; /data/local/tmp/venc_look --read-once 2>&1' || true
sleep 15 # a restart would show by now
after=$(up)
if [ -z "$after" ]; then
    echo "RESULT: the goggles stopped answering. Do not read it again"
    exit 1
elif [ "$after" -lt "$before" ]; then
    echo "RESULT: the goggles restarted. Do not read it again"
    exit 1
fi
on 'rm -f /data/local/tmp/venc_look'
echo "RESULT: the goggles still run ($((after - before)) s later)"
