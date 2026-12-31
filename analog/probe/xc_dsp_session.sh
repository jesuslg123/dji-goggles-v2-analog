#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# XC4500 number 1 bring-up: halt, load stub, hook dispatch, release,
# poll mailbox. Stop on any failure.
#
# Prereqs on the goggles: /data/local/tmp/r7_poke, /data/local/tmp/fmem_page.
# Safety: the halt write targets the DUSS-sequence block. If it is the
# wrong block the goggles may reboot (RAM-only, recovers by itself).

set -e

POKE=/data/local/tmp/r7_poke
PAGE=/data/local/tmp/fmem_page

echo '=== 0. baseline ==='
uptime
busybox devmem 0xFD000024
$PAGE 11FB3000 | sed -n '55,62p'

echo '=== 1. halt DSP block, DUSS candidate 0xFD002004 = 0 ==='
$POKE --write 0xFD002004 0x00000000 --core 0
sleep 1
uptime

echo '=== 2. write stub, 8 words, to 0x11E04000 ==='
W0=A7310143
W1=F80002A5
W2=B3B40003
W3=F8011FB7
W4=00000000
W5=00033C1F
W6=1FB7B3B4
W7=48D8F801
i=0
for W in $W0 $W1 $W2 $W3 $W4 $W5 $W6 $W7; do
    A=$(printf '0x11E04%03X' $i)
    $POKE --write $A 0x$W --core 0 >/dev/null
    i=$((i+4))
done
echo 'stub written'

echo '=== 3. hook dispatch entry 0x11FB3468 ==='
$PAGE 11FB3000 | sed -n '55p'
$POKE --write 0x11FB3468 0x11E04000 --core 0
echo 'dispatch entry now points at the stub'

echo '=== 4. release DSP block, 0xFD002004 = 1 ==='
$POKE --write 0xFD002004 0x00000001 --core 0
sleep 2
uptime

echo '=== 5. poll mailbox 0x11FB7000 ==='
for try in 1 2 3 4 5; do
    $PAGE 11FB7000 | head -2
    sleep 2
done

echo '=== done. non-zero mailbox words mean our code ran on the DSP ==='
