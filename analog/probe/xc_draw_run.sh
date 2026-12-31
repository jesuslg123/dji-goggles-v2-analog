#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Let the drawing loop of XC4500 #1 finish the slots that are ready, once, then undo everything.
#
# usage: xc_draw_run.sh HOOK SLOTS        SLOTS: 1 to 64, in hex
#
# The hook, the loop, its data and the slots (xc_draw_loop.py) must be loaded and checked before. STOP is
# set from the start, so the loop draws the slots and goes back to the stock idle loop by itself. Receive
# only: the radio is tuned with analog_tune. Needs the human's go-ahead: it changes the goggles' radio and DSP.
HOOK=$1; SLOTS=$2
T=${XC_TOOLS:-/data/local/tmp}
B=${XC_BLACKBOX:-/blackbox}
NAP=${XC_NAP:-1}
ENTRY=11FB1990; STOCK=62A8
ARM=0BBDF184; WRITTEN=0BBDF188; STOP=0BBDF190
TUNED=0

line() { "$T/memdump" "$1" 4096 2>/dev/null | grep "^$2"; }
entry() { line 11FB1000 11fb1990 | cut -c10-20; }
alive() { line F900C000 f900ce20 | cut -c46-56; }
ended() { line 0BBDF000 0bbdf190 | cut -c46-56; }
poke() { "$T/mempoke" "$1" "$2" >/dev/null 2>&1; }
say() {
  echo "$1 entry=$(entry) alive=$(alive)"
  "$T/memdump" 0BBDF000 4096 2>/dev/null | grep -E '^0bbdf1[89a]0'
}

undo() {
  trap '' EXIT INT TERM HUP PIPE
  poke $ENTRY $STOCK
  poke $ARM 0
  poke $STOP 1
  if [ $TUNED = 1 ]; then
    "$B/analog_tune" --restore >/dev/null 2>&1 && echo "radio restored" || echo "RADIO NOT RESTORED"
  fi
  sleep $NAP
  say end
}

case "$HOOK" in 11E[5-9A-F]???0) ;; *) echo "ABORT hook"; exit 2;; esac
case "$SLOTS" in [1-9A-F]|[1-3][0-9A-F]|40) ;; *) echo "ABORT slots"; exit 2;; esac
[ "$(entry)" = "a8 62 00 00" ] || { echo "ABORT entry is $(entry)"; exit 1; }
[ -x "$B/analog_tune" ] || { echo "ABORT no analog_tune"; exit 1; }
a=$(alive); sleep $NAP
[ "$a" != "$(alive)" ] || { echo "ABORT the core is stopped"; exit 1; }

trap undo EXIT
trap 'exit 1' INT TERM
trap '' HUP PIPE
for word in 180 184 188 18C 190 194 198 19C 1A0; do poke 0BBDF$word 0; done
poke $WRITTEN "$SLOTS"
poke $STOP 1
say before
TUNED=1
poke $ARM 1
poke $ENTRY "$HOOK"
"$B/analog_tune" R1 >/dev/null 2>&1 || { echo "ABORT tuning failed"; exit 1; }
n=0
while [ "$(ended)" != "01 00 00 00" ] && [ $n -lt 3 ]; do sleep $NAP; n=$((n+1)); done
poke $ENTRY $STOCK
say ran
[ "$(ended)" = "01 00 00 00" ] || { echo "ABORT the loop did not end"; exit 1; }
a=$(alive); sleep $NAP
[ "$a" != "$(alive)" ] || { echo "ABORT the core stopped"; exit 1; }
exit 0
