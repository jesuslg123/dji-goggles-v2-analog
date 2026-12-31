#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Count event 0x21 on XC4500 #1 while Linux tunes the radio, then undo everything.
#
# usage: xc_core1_run.sh HOOK
#
# The hook (xc_core1_stub.py) must be loaded and checked before. Receive only: the radio is
# tuned with analog_tune. Needs the human's go-ahead: it changes the goggles' radio and DSP.
HOOK=$1
T=${XC_TOOLS:-/data/local/tmp}
B=${XC_BLACKBOX:-/blackbox}
NAP=${XC_NAP:-1}
ENTRY=11FB1990; STOCK=62A8; COUNTER=0BBDF180
TUNED=0

line() { "$T/memdump" "$1" 4096 2>/dev/null | grep "^$2"; }
entry() { line 11FB1000 11fb1990 | cut -c10-20; }
newest() { line 11FB1000 11fb1cf0 | cut -c22-32; }
counter() { line 0BBDF000 0bbdf180 | cut -c10-20; }
alive() { line F900C000 f900ce20 | cut -c46-56; }
poke() { "$T/mempoke" "$1" "$2" >/dev/null 2>&1; }
say() { echo "$1 entry=$(entry) newest=$(newest) counter=$(counter) alive=$(alive)"; }

undo() {
  trap '' EXIT INT TERM HUP PIPE
  poke $ENTRY $STOCK
  if [ $TUNED = 1 ]; then
    "$B/analog_tune" --restore >/dev/null 2>&1 && echo "radio restored" || echo "RADIO NOT RESTORED"
  fi
  sleep $NAP
  say end
}

case "$HOOK" in 11E[5-9A-F]???0) ;; *) echo "ABORT hook"; exit 2;; esac
[ "$(entry)" = "a8 62 00 00" ] || { echo "ABORT entry is $(entry)"; exit 1; }
[ -x "$B/analog_tune" ] || { echo "ABORT no analog_tune"; exit 1; }
a=$(alive); sleep $NAP
[ "$a" != "$(alive)" ] || { echo "ABORT the core is stopped"; exit 1; }

trap undo EXIT
trap 'exit 1' INT TERM
trap '' HUP PIPE
poke $COUNTER 0
say before
poke $ENTRY "$HOOK"
for round in 1 2; do
  TUNED=1
  "$B/analog_tune" R1 >/dev/null 2>&1 || { echo "ABORT tuning failed"; exit 1; }
  sleep $NAP
  say "tuned $round"
  a=$(alive); sleep $NAP
  [ "$a" != "$(alive)" ] || { echo "ABORT the core stopped"; exit 1; }
  "$B/analog_tune" --restore >/dev/null 2>&1 || { echo "ABORT restoring failed"; exit 1; }
  TUNED=0
  sleep $NAP
  say "restored $round"
done
poke $ENTRY $STOCK
say after
exit 0
