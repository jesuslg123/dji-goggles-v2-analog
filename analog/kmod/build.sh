#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build analog_dma.ko for DJI Goggles V2 (Linux 4.9.130-rt125 ARMv7).
#
# analog_dma.c is soft-float (never emits VFP/NEON); analog_neon.c is the only TU compiled with NEON and
# is only ever called between kernel_neon_begin() and kernel_neon_end(). The two are merged with ld -r.
# Pass FM_DECIM=3 (10.24 Msps, default) or 4 (7.68 Msps) in the environment.
set -e
cd "$(dirname "$0")"
mkdir -p ../build
D=${FM_DECIM:-3}
COMMON="-mcpu=cortex-a7 -O3 -ffreestanding -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra -DFM_DECIM=${D}U -I."
arm-none-eabi-gcc $COMMON -marm -c analog_dma.c -o ../build/analog_dma_main.o
arm-none-eabi-gcc $COMMON -marm -mfpu=neon-vfpv4 -mfloat-abi=softfp -c analog_neon.c -o ../build/analog_neon.o
arm-none-eabi-ld -r ../build/analog_dma_main.o ../build/analog_neon.o -o ../build/analog_dma.ko
echo "built analog/build/analog_dma.ko (FM_DECIM=$D)"
arm-none-eabi-readelf -SW ../build/analog_dma.ko | grep -E "this_module|modinfo|\.text"
echo "undefined symbols:"
arm-none-eabi-nm -u ../build/analog_dma.ko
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
