#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Which registers does DJI's own H.264 driver set? Runs it in QEMU, on this computer only.
#   run.sh cp_RTOSa.bin [KEY=VALUE...]      e.g. run.sh cp_RTOSa.bin FPS=60 BITS=66666 FRAMES=3
# cp_RTOSa.bin is DJI's (V01.07) and not in this repository. Needs qemu-system-arm and arm-none-eabi-gcc.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bin=${1:?usage: run.sh cp_RTOSa.bin [KEY=VALUE...]}
shift
want=81b1ef3b
sum=$({ sha256sum "$bin" 2>/dev/null || shasum -a 256 "$bin"; } | cut -c1-8)
[ "$sum" = $want ] || { echo "not cp_RTOSa.bin V01.07: $sum"; exit 1; }
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
set -- W=720 H=576 STRIDE=768 YOFF=48 CW=720 CH=480 FPS=30 SLICES=1 BITS=133333 FRAMES=2 "$@"
defs=
for d in "$@"; do defs="$defs -U${d%%=*} -D$d"; done
# shellcheck disable=SC2086
${CC:-arm-none-eabi-gcc} -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -marm -O1 -fno-builtin -nostdlib \
    -Ttext=0x40200000 $defs -o "$out/h.elf" "$here/start.S" "$here/main.c" -lgcc
qemu-system-arm -M virt -m 1024 -cpu cortex-a7 -display none -serial none -monitor none \
    -semihosting-config enable=on,target=native \
    -device loader,file="$bin",addr=0x50020000,force-raw=on -device loader,file="$out/h.elf",cpu-num=0 2>&1
