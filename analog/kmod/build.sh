#!/bin/sh
# Build analog_dma.ko for DJI Goggles V2 (Linux 4.9.130-rt125 ARMv7).
set -e
cd "$(dirname "$0")"
mkdir -p ../build
arm-none-eabi-gcc -mcpu=cortex-a7 -marm -O2 -ffreestanding -fno-pic -fno-stack-protector \
    -fno-asynchronous-unwind-tables -Wall -Wextra -c analog_dma.c -o ../build/analog_dma.ko
echo "built analog/build/analog_dma.ko"
arm-none-eabi-readelf -SW ../build/analog_dma.ko | grep -E "this_module|modinfo|\.text"
