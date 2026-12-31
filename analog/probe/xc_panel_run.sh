#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Show a frame of shared DDR on the screen, let XC4500 #1 paint a band in it, then undo everything.
#
# usage: xc_panel_run.sh HOOK SECONDS
#
# Needs the installed viewer with the "panel" source, in standby, and the hook (xc_core1_stub.py
# --paint) loaded and checked before. Receive only. Needs the human's go-ahead: it changes the
# screen, the radio and the DSP.
HOOK=$1; SECS=$2
T=${XC_TOOLS:-/data/local/tmp}
B=${XC_BLACKBOX:-/blackbox}
NAP=${XC_NAP:-1}
VIEW=$B/analog_view
ENTRY=11FB1990; STOCK=62A8; COUNTER=0BBDF180
STARTED=0

line() { "$T/memdump" "$1" 4096 2>/dev/null | grep "^$2"; }
entry() { line 11FB1000 11fb1990 | cut -c10-20; }
counter() { line 0BBDF000 0bbdf180 | cut -c10-20; }
alive() { line F900C000 f900ce20 | cut -c46-56; }
# First word of rows 255, 256, 319 and 320: only the two in the middle change.
rows() { for a in "0BA0F000 0ba0fd00" "0BA10000 0ba10000" "0BA1B000 0ba1bd00" "0BA1C000 0ba1c000"; do
  set -- $a; line "$1" "$2" | cut -c10-20 | tr -d ' '; done | tr '\n' ' '; }
poke() { "$T/mempoke" "$1" "$2" >/dev/null 2>&1; }
pushed() { grep -c "panel: push rc=0 shared=1" "$VIEW.log" 2>/dev/null; }
standby() { grep -c "back to standby" "$VIEW.log" 2>/dev/null; }
say() { echo "$1 entry=$(entry) counter=$(counter) alive=$(alive) rows=$(rows)"; }

undo() {
  trap '' EXIT INT TERM HUP PIPE
  poke $ENTRY $STOCK
  if [ $STARTED = 1 ]; then
    n=0
    touch "$VIEW.off"
    while [ "$(standby)" -le "$STANDBY" ] && [ $n -lt 8 ]; do sleep $NAP; n=$((n+1)); done
    if [ "$(standby)" -le "$STANDBY" ]; then
      echo "VIEWER DID NOT LEAVE: stopping it until the next restart"
      touch "$VIEW.stop"
      sleep $NAP; sleep $NAP
    fi
    rm -f "$VIEW.off" "$VIEW.start"
  fi
  echo "$OLD_SOURCE" > "$VIEW.mailbox"
  "$B/analog_tune" --restore >/dev/null 2>&1 && echo "radio restored" || echo "RADIO NOT RESTORED"
  say end
}

case "$HOOK" in 11E[5-9A-F]???0) ;; *) echo "ABORT hook"; exit 2;; esac
[ "$SECS" -ge 1 ] 2>/dev/null && [ "$SECS" -le 30 ] || { echo "ABORT seconds"; exit 2; }
[ "$(entry)" = "a8 62 00 00" ] || { echo "ABORT entry is $(entry)"; exit 1; }
[ -x "$B/analog_tune" ] || { echo "ABORT no analog_tune"; exit 1; }
[ -f "$VIEW.mailbox" ] || { echo "ABORT no source file: the viewer is not in standby"; exit 1; }
a=$(alive); sleep $NAP
[ "$a" != "$(alive)" ] || { echo "ABORT the core is stopped"; exit 1; }
OLD_SOURCE=$(cat "$VIEW.mailbox")
PUSHED=$(pushed); STANDBY=$(standby)
: "${PUSHED:=0}" "${STANDBY:=0}"

trap undo EXIT
trap 'exit 1' INT TERM
trap '' HUP PIPE
poke $COUNTER 0
echo panel > "$VIEW.mailbox"
rm -f "$VIEW.off" "$VIEW.stop"
STARTED=1
touch "$VIEW.start"
n=0
while [ "$(pushed)" -le "$PUSHED" ] && [ $n -lt 10 ]; do sleep $NAP; n=$((n+1)); done
[ "$(pushed)" -gt "$PUSHED" ] || { echo "ABORT the display did not take the shared frame"; exit 1; }
say "shown"
sleep $NAP; sleep $NAP; sleep $NAP
poke $ENTRY "$HOOK"
"$B/analog_tune" R1 >/dev/null 2>&1 || { echo "ABORT tuning failed"; exit 1; }
n=0
while [ "$(counter)" = "00 00 00 00" ] && [ $n -lt 3 ]; do sleep $NAP; n=$((n+1)); done
poke $ENTRY $STOCK
[ "$(counter)" != "00 00 00 00" ] || { echo "ABORT the core did not paint"; exit 1; }
say "painted"
a=$(alive); i=0
while [ $i -lt "$SECS" ]; do sleep $NAP; i=$((i+1)); done
[ "$a" != "$(alive)" ] || echo "THE CORE STOPPED"
exit 0
