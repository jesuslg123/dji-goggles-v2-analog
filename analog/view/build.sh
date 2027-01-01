#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build libanalog_view.so for the DJI Goggles V2 (Android NDK, armv7, API 23).
set -e
cd "$(dirname "$0")"
NDK="${NDK:-$(ls -d "$HOME"/Library/Android/sdk/ndk/* "$HOME"/Android/Sdk/ndk/* 2>/dev/null | tail -1)}"
BIN=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin | head -1)
[ -x "$BIN/armv7a-linux-androideabi23-clang" ] || { echo "Android NDK not found (set NDK=...)"; exit 1; }
mkdir -p dist
NEON_FLAGS="-mcpu=cortex-a7 -mfpu=neon -mfloat-abi=softfp -O3 -ftree-vectorize -Wall -Wextra -Wl,-s"
"$BIN/armv7a-linux-androideabi23-clang" -shared -fPIC $NEON_FLAGS \
    -I../include -I../src -o dist/libanalog_view.so analog_view.c ../src/fm_demod.c ../src/fir_decim.c ../src/cvbs_decoder.c ../src/analog_rx.c -ldl
echo "built dist/libanalog_view.so (NEON)"
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -Wextra -Wl,-s -I../include \
    -o dist/mailbox_feed mailbox_feed.c
echo "built dist/mailbox_feed"
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -Wextra -Wl,-s -I../include \
    -o dist/analog_tune ../probe/analog_tune.c
echo "built dist/analog_tune"
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -Wextra -Wl,-s -mfpu=neon -mfloat-abi=softfp -I../include \
    -o dist/analog_dsp analog_dsp.c
echo "built dist/analog_dsp"
python3 -B ../probe/xc_image.py dist/analog_dsp.img >/dev/null
echo "built dist/analog_dsp.img (code for both XC4500)"
python3 -B ../probe/xc_image.py dist/analog_dsp_big.img --big >/dev/null
echo "built dist/analog_dsp_big.img (the same, for the bigger picture)"
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -Wextra -Wl,-s -I../include \
    -o dist/r7_poke_test ../probe/r7_poke_test.c
echo "built dist/r7_poke_test"
"$BIN/armv7a-linux-androideabi23-clang" -O2 -Wall -Wextra -Wl,-s \
    -o dist/venc_look ../probe/venc_look.c
echo "built dist/venc_look"
"$BIN/armv7a-linux-androideabi23-clang" $NEON_FLAGS -I../include \
    -o dist/stream_consumer stream_consumer.c ../src/cvbs_decoder.c
echo "built dist/stream_consumer (NEON)"
"$BIN/armv7a-linux-androideabi23-clang" $NEON_FLAGS -I../include -I../src -I../test \
    -o dist/bench_line_jobs ../test/bench_line_jobs.c -lm
echo "built dist/bench_line_jobs (NEON)"
"$BIN/armv7a-linux-androideabi23-clang" $NEON_FLAGS -I../include -I../src \
    -o dist/bench_draw_feed ../test/bench_draw_feed.c ../src/cvbs_decoder.c -lm
echo "built dist/bench_draw_feed (NEON)"
