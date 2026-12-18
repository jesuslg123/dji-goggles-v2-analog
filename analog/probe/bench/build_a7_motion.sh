#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Synthetic user-space tests. This script only builds local binaries.
set -eu
cd "$(dirname "$0")/../.."
NDK=${NDK:-${ANDROID_NDK_HOME:?Set NDK or ANDROID_NDK_HOME}}
set -- "$NDK"/toolchains/llvm/prebuilt/*/bin/armv7a-linux-androideabi23-clang
cc=$1
[ -x "$cc" ] || { echo "ARMv7 API 23 compiler unavailable" >&2; exit 1; }
make build/xc-pipeline/xc_watch4.c
out=build/a7-motion
mkdir -p "$out"
set -- -O3 -std=gnu99 -mcpu=cortex-a7 -marm -mfpu=neon-vfpv4 -mfloat-abi=softfp -Wall -Wextra \
    -Iinclude -Isrc -Ihal -Itest -Ikmod -DFM_DECIM=4U
"$cc" "$@" -DTEST_XC_PACKED test/test_xc4500.c build/xc-pipeline/xc_watch4.c \
    kmod/analog_neon.c -o "$out/compare"
"$cc" "$@" probe/bench/a7_compare.c build/xc-pipeline/xc_watch4.c \
    kmod/analog_neon.c -o "$out/paired"
"$cc" "$@" test/test_uv_neon.c -o "$out/test_uv_neon"
"$cc" "$@" probe/bench/field_copy.c -o "$out/field_copy"
set -- "$@" -DTEST_DSP_FM -DXC_FAST_STIMULUS hal/dsp_slot.c test/test_kmod_sim.c src/cvbs_decoder.c \
    test/gen_signal.c hal/dsp_fm.c
"$cc" "$@" kmod/analog_neon.c -o "$out/simd32" -lm
"$cc" "$@" -Dxc_demod=fm_neon_demod build/xc-pipeline/xc_watch4.c -o "$out/generated" -lm
python3 probe/bench/profile_cvbs.py > "$out/stages.c"
# Replace only the decoder in the SIMD32 benchmark.
for arg in "$@"; do
    shift
    if [ "$arg" = src/cvbs_decoder.c ]; then arg="$out/stages.c"; fi
    set -- "$@" "$arg"
done
"$cc" "$@" kmod/analog_neon.c -o "$out/stages" -lm
