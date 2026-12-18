#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build analog_dma.ko for DJI Goggles V2 (Linux 4.9.130-rt125 ARMv7).
#
# analog_dma.c is soft-float (never emits VFP/NEON); analog_neon.c is the only TU compiled with NEON and
# is only ever called between kernel_neon_begin() and kernel_neon_end(). The two are merged with ld -r.
# Environment:
#   IQ_RING=watch (default) 30.72 Msps ring from the SET_VT_CONFIG_INFO tune; FM_DECIM 3 or 4
#   IQ_RING=scan            15.36 Msps ring from the radio's scan command (analog_tune --scan);
#                           FM_DECIM 4 (7.68 Msps) or 6 (5.12 Msps). Not yet run on goggles.
#   FM_DECIM                FM output rate 30.72 / FM_DECIM Msps (default 3 watch, 4 scan)
#   FM_SCAN_TRIAL=1  opt-in experimental scan /4 follower, separate output file
#   FM_TOUCH=1              time the slot's SRAM line fills apart from the demod (diagnostic)
set -e
cd "$(dirname "$0")"
mkdir -p ../build
if [ "${1:-}" = "--scalar-5m12" ]; then
    # Scalar 5.12 Msps receiver: the source of commit d753681 plus the weak-signal
    # patch, built outside the checkout. Needs full git history (not a shallow clone).
    base=d753681
    src=../build/scalar-5m12
    mkdir -p "$src"
    if ! git show "$base:analog/kmod/analog_dma.c" > "$src/base.c" 2>/dev/null; then
        echo "commit $base not found: use a full clone (git fetch --unshallow)" >&2
        exit 1
    fi
    # GNU patch refuses to write outside the current directory, so run it in $src.
    kmod=$(pwd)
    (cd "$src" && patch -s -o analog_dma.c base.c < "$kmod/scalar-5m12-weak-signal.patch")
    arm-none-eabi-gcc -mcpu=cortex-a7 -marm -mfloat-abi=soft -O3 -ffreestanding -fno-pic \
        -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra \
        -c "$src/analog_dma.c" -o ../build/analog_dma.ko
    echo "built analog/build/analog_dma.ko (scalar, 5.12 Msps)"
    exit 0
fi
case "${IQ_RING:-watch}" in
    watch) R=1; D=${FM_DECIM:-3} ;;
    scan)  R=2; D=${FM_DECIM:-4} ;;
    *) echo "IQ_RING must be watch or scan"; exit 1 ;;
esac
EXTRA=""
[ "${FM_TOUCH:-0}" = 1 ] && EXTRA="-DFM_TOUCH"
OUT=../build/analog_dma.ko
# Explicit opt-in only. Keep the experimental artifact out of the default path.
if [ "${FM_SCAN_TRIAL:-0}" = 1 ]; then
    [ "$R:$D" = 2:4 ] || { echo "FM_SCAN_TRIAL needs IQ_RING=scan FM_DECIM=4"; exit 1; }
    EXTRA="$EXTRA -DFM_SCAN_TRIAL"
    OUT=../build/analog_dma_scan_trial.ko
fi
COMMON="-mcpu=cortex-a7 -O3 -ffreestanding -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra -DFM_DECIM=${D}U -DIQ_RING_DECIM=${R}U $EXTRA -I. -I../include"
arm-none-eabi-gcc $COMMON -marm -c analog_dma.c -o ../build/analog_dma_main.o
arm-none-eabi-gcc $COMMON -marm -mfpu=neon-vfpv4 -mfloat-abi=softfp -c analog_neon.c -o ../build/analog_neon.o
arm-none-eabi-ld -r ../build/analog_dma_main.o ../build/analog_neon.o -o "$OUT"
echo "built $OUT (IQ_RING=${IQ_RING:-watch} FM_DECIM=$D $EXTRA)"
arm-none-eabi-readelf -SW "$OUT" | grep -E "this_module|modinfo|\.text"
echo "undefined symbols:"
arm-none-eabi-nm -u "$OUT"
# Guard: no VFP/NEON instruction outside the NEON TU
if arm-none-eabi-objdump -d ../build/analog_dma_main.o | grep -E "^\s+[0-9a-f]+:\s+[0-9a-f]+\s+(v[a-z]+\.[a-z0-9]+|vmov|vldr|vstr|vpush|vpop|vmrs|vmsr)" >/dev/null; then
    echo "ERROR: VFP/NEON instruction in the soft-float TU"; exit 1
fi
echo "ok: no VFP/NEON outside analog_neon.o"
# Guard: analog_neon.o may only be entered through fm_neon_demod(), which the caller wraps in
# kernel_neon_begin()/end(). Any other global symbol (e.g. a helper called outside the NEON section)
# would run NEON/VFP code with the FPU off -> undefined-instruction Oops.
EXPORTS=$(arm-none-eabi-nm -g --defined-only ../build/analog_neon.o | awk '{print $3}')
if [ "$EXPORTS" != "fm_neon_demod" ]; then
    echo "ERROR: analog_neon.o exports more than fm_neon_demod: $EXPORTS"; exit 1
fi
echo "ok: analog_neon.o only exports fm_neon_demod"
