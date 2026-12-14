#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build neon_bench for the Goggles: demod objects with the kernel module's compiler and flags
# (arm-none-eabi-gcc), main with the Android NDK.
#   build.sh [NEON_DIR=../../kmod] [FM_DECIM=3]   -> analog/build/neon_bench
set -e
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Library/Android/sdk/ndk/27.1.12297006}
BIN=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin
DIR=${1:-../../kmod}
D=${FM_DECIM:-3}
OUT=../../build
G="-mcpu=cortex-a7 -marm -O3 -ffreestanding -fPIC -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra"
arm-none-eabi-gcc $G -mfpu=neon-vfpv4 -mfloat-abi=softfp -DFM_DECIM=${D}U -I"$DIR" -c "$DIR/analog_neon.c" -o $OUT/bench_neon.o
arm-none-eabi-gcc $G -c bench_scalar.c -o $OUT/bench_scalar.o
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -mfpu=neon -DFM_DECIM=${D}U -I"$DIR" neon_bench.c \
    $OUT/bench_neon.o $OUT/bench_scalar.o -Wl,--no-warn-mismatch -o $OUT/neon_bench
echo "built analog/build/neon_bench ($DIR, FM_DECIM=$D)"
