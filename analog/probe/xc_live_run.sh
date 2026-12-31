#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run the XC4500 live loop with a reader on Linux, for a limited time, and undo everything.
#
# usage: xc_live_run.sh decoder|viewer HOOK SECONDS [HOOK2]
#   decoder  stream_consumer --dsp: nothing installed, nothing on the screen
#   viewer   the installed viewer, which must know the "dsp" source and the .off file
#
# With HOOK2, for the viewer only, the second XC4500 draws the picture (xc_draw_loop.py). Its loop starts
# when the viewer tunes the radio. If it does not start or stops, the viewer draws by itself.
#
# The code (hook, loop, kernel) must be loaded and checked before. Receive only: the radio is
# tuned with analog_tune. Needs the human's go-ahead: it changes the goggles' radio and DSP.
MODE=$1; HOOK=$2; SECS=$3; HOOK2=$4
T=${XC_TOOLS:-/data/local/tmp}
B=${XC_BLACKBOX:-/blackbox}
OUT=${XC_OUT:-/tmp}
PROC=${XC_PROC:-/proc}
NAP=${XC_NAP:-1}
VIEW=$B/analog_view
READER=
STARTED=0

case "$MODE" in decoder|viewer) ;; *) echo "ABORT mode"; exit 2;; esac
[ "$SECS" -ge 1 ] 2>/dev/null && [ "$SECS" -le 60 ] || { echo "ABORT seconds"; exit 2; }
[ -n "$HOOK" ] || { echo "ABORT hook"; exit 2; }
case "$MODE $HOOK2" in "$MODE "|"viewer 11E"[5-9A-F]???0) ;; *) echo "ABORT second hook"; exit 2;; esac

line() { "$T/memdump" "$1" 4096 2>/dev/null | grep "^$2"; }
entry() { line 11AB1000 11ab1480 | cut -c10-20; }
search() { line F8814000 f88142a0 | cut -c16-20; }
poke() { "$T/mempoke" "$1" "$2" >/dev/null 2>&1; }
# Mailbox, as the dump prints it: 144 TICKS, 148 ARM, 14C LOOPS / 150 STOP, 154 DONE, 158 REFUSED
loops() { line 0BBDF000 0bbdf140 | cut -c46-56; }
done_word() { line 0BBDF000 0bbdf150 | cut -c22-32; }
refused() { line 0BBDF000 0bbdf150 | cut -c34-44; }
entry2() { line 11FB1000 11fb1990 | cut -c10-20; }
# Of the second core: 180 EVENTS, 184 ARM, 188 WRITTEN, 18C DONE / 190 STOP, 194 IDLE, 198 BAD, 19C ENDED
second() { "$T/memdump" 0BBDF000 4096 2>/dev/null | grep -E '^0bbdf1[89a]0'; }
arm2() { line 0BBDF000 0bbdf180 | cut -c22-32; }
ended2() { line 0BBDF000 0bbdf190 | cut -c46-56; }
picture() { "$T/memdump" 0BA18000 4096 2>/dev/null | cksum; }   # rows 298 to 303 of the shared frame
attached() { grep -c "attached to XC4500 records" "$VIEW.log" 2>/dev/null; }
standby() { grep -c "back to standby" "$VIEW.log" 2>/dev/null; }
sample() { echo "cpu $(cat "$PROC/uptime") $(grep '^cpu ' "$PROC/stat")"; }

undo() {
  trap '' EXIT INT TERM HUP PIPE
  poke 11AB1480 39D4
  [ -n "$HOOK2" ] && poke 11FB1990 62A8
  if [ "$MODE" = viewer ]; then
    if [ "$STARTED" = 1 ]; then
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
    if [ -n "$OLD_CHANNEL" ]; then echo "$OLD_CHANNEL" > "$VIEW.ch"; else rm -f "$VIEW.ch"; fi
  fi
  poke 0BBDF150 1
  [ -n "$READER" ] && { kill "$READER" 2>/dev/null; wait "$READER" 2>/dev/null; }
  n=0
  while [ "$STARTED" = 1 ] && [ "$(loops)" != "00 00 00 00" ] &&
        [ "$(done_word)" != "01 00 00 00" ] && [ $n -lt 5 ]; do sleep $NAP; n=$((n+1)); done
  if [ -n "$HOOK2" ]; then
    poke 0BBDF190 1
    n=0
    while [ "$(arm2)" = "02 00 00 00" ] && [ "$(ended2)" != "01 00 00 00" ] && [ $n -lt 5 ]; do sleep $NAP; n=$((n+1)); done
    [ $n -lt 5 ] || echo "THE SECOND LOOP HAS NOT ENDED"
    echo "second core: entry=$(entry2)"; second
    poke 0BBDF184 0
  fi
  # The loop starts DJI's search again itself. This is for when it did not.
  s=$(search)
  if [ "$s" = "02 00" ]; then echo "search started again by Linux"; poke F88142A0 40000; fi
  "$B/analog_tune" --restore >/dev/null 2>&1 && echo "radio restored" || echo "RADIO NOT RESTORED"
  echo "end entry=$(entry) search=$s loops=$(loops) done=$(done_word) refused=$(refused)"
}

[ "$(entry)" = "d4 39 00 00" ] || { echo "ABORT entry is $(entry)"; exit 1; }
[ -z "$HOOK2" ] || [ "$(entry2)" = "a8 62 00 00" ] || { echo "ABORT second entry is $(entry2)"; exit 1; }
[ -x "$B/analog_tune" ] || { echo "ABORT no analog_tune"; exit 1; }
if [ "$MODE" = viewer ]; then
  [ -f "$VIEW.mailbox" ] || { echo "ABORT no source file: the viewer is not in standby"; exit 1; }
  OLD_SOURCE=$(cat "$VIEW.mailbox")
  OLD_CHANNEL=$(cat "$VIEW.ch" 2>/dev/null)
  ATTACHED=$(attached); STANDBY=$(standby)
  : "${ATTACHED:=0}" "${STANDBY:=0}"
elif [ ! -x "$OUT/stream_consumer" ]; then
  echo "ABORT no stream_consumer"; exit 1
fi

trap undo EXIT
trap 'exit 1' INT TERM
trap '' HUP PIPE
for a in 40 44 48 4C 50 54 58 5C 60 64; do poke 0BBDF1$a 0; done

# The reader first: the loop ends after 2.6 s without one.
if [ "$MODE" = viewer ]; then
  echo dsp > "$VIEW.mailbox"
  echo R1 > "$VIEW.ch"
  rm -f "$VIEW.off" "$VIEW.stop"
  STARTED=1
  if [ -n "$HOOK2" ]; then
    for a in 80 84 88 8C 90 94 98 9C A0; do poke 0BBDF1$a 0; done
    poke 0BBDF184 1
    poke 11FB1990 "$HOOK2"
  fi
  touch "$VIEW.start"
  n=0
  while [ "$(attached)" -le "$ATTACHED" ] && [ $n -lt 10 ]; do sleep $NAP; n=$((n+1)); done
  [ "$(attached)" -gt "$ATTACHED" ] || { echo "ABORT the viewer did not take the dsp source"; exit 1; }
  if [ -n "$HOOK2" ]; then
    poke 11FB1990 62A8
    [ "$(entry2)" = "a8 62 00 00" ] || { echo "ABORT second entry not restored"; exit 1; }
    [ "$(arm2)" = "02 00 00 00" ] && echo "second loop started, entry restored" || echo "THE SECOND LOOP DID NOT START"
  fi
else
  "$B/analog_tune" R1 >/dev/null 2>&1 || { echo "ABORT tuning failed"; exit 1; }
  STARTED=1
  "$OUT/stream_consumer" --dsp --seconds $((SECS+4)) --every 60 --record "$OUT/xc_live.y8" \
    > "$OUT/xc_live.txt" 2>&1 &
  READER=$!
  sleep $NAP
fi
echo "reader ready"
echo "before: $(sample)"

poke 0BBDF148 1
poke 11AB1480 "$HOOK"
n=0
while [ "$(loops)" = "00 00 00 00" ] && [ $n -lt 20 ]; do n=$((n+1)); done
poke 11AB1480 39D4
[ "$(entry)" = "d4 39 00 00" ] || { echo "ABORT entry not restored"; exit 1; }
[ "$(loops)" != "00 00 00 00" ] || { echo "ABORT the loop did not start"; exit 1; }
echo "loop running, entry restored"

echo "start: $(sample)"
# By the clock: on a loaded core a pass takes much longer than its sleep.
clock() { cut -d. -f1 "$PROC/uptime"; }
begin=$(clock); i=0; last=
while [ $i -lt "$SECS" ]; do
  sleep $NAP
  i=$(($(clock)-begin))
  now=$(loops)
  [ "$now" = "$last" ] && { echo "LOOP STOPPED after $i s"; break; }
  last=$now
  [ "$MODE" = viewer ] && cat "$VIEW.stats" 2>/dev/null
  [ -n "$HOOK2" ] && echo "picture $(picture)"
done
echo "stop: $(sample)"
exit 0
