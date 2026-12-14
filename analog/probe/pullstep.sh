#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Bring one iqloop.sh capture from the goggles to the PC reliably (the USB link drops now and then).
#
# Waits for the loop to finish (DONE marker), packs the directory on the device into one tar.gz,
# pulls it with retries, checks the size and the archive, extracts it, and only then deletes the
# capture and the archive from the device.
#
# Usage: pullstep.sh SERIAL /blackbox/iq_p2_s1 analog/probe/captures/p2_s1
set -u
S=${1:?serial}; REMOTE=${2:?remote dir}; LOCAL=${3:?local dir}
case "$REMOTE" in /blackbox/*) ;; *) echo "remote dir must be under /blackbox"; exit 1 ;; esac
NAME=$(basename "$REMOTE"); TGZ=/blackbox/$NAME.tgz
ash() { adb -s "$S" shell "$1" 2>/dev/null | tr -d '\r'; }

echo "waiting for $REMOTE/DONE ..."
for i in $(seq 1 120); do
  [ "$(ash "test -f $REMOTE/DONE && echo yes")" = yes ] && break
  sleep 3
done
[ "$(ash "test -f $REMOTE/DONE && echo yes")" = yes ] || { echo "loop did not finish"; exit 2; }

for try in 1 2 3 4 5 6; do
  ash "cd /blackbox && busybox tar czf $NAME.tgz $NAME && busybox wc -c < $NAME.tgz" > /tmp/.pullstep_size 2>/dev/null
  size=$(tr -dc '0-9' < /tmp/.pullstep_size); [ -n "$size" ] && break; sleep 2
done
rm -f /tmp/.pullstep_size
[ -n "${size:-}" ] || { echo "could not pack on the device"; exit 3; }
echo "archive on device: $size bytes"

mkdir -p "$(dirname "$LOCAL")"
ok=0
for try in $(seq 1 15); do
  rm -f "$LOCAL.tgz"
  if adb -s "$S" pull "$TGZ" "$LOCAL.tgz" >/dev/null 2>&1 \
     && [ "$(stat -f %z "$LOCAL.tgz" 2>/dev/null)" = "$size" ] && gzip -t "$LOCAL.tgz" 2>/dev/null; then ok=1; break; fi
  sleep 2
done
[ $ok = 1 ] || { echo "pull failed after retries (device copy kept)"; exit 4; }

rm -rf "$LOCAL"; mkdir -p "$LOCAL"
tar xzf "$LOCAL.tgz" -C "$LOCAL" --strip-components=1 || { echo "extract failed (device copy kept)"; exit 5; }
echo "extracted $(ls "$LOCAL" | wc -l | tr -d ' ') files into $LOCAL"
ash "busybox rm -rf $REMOTE $TGZ" >/dev/null
echo "device copy removed"
