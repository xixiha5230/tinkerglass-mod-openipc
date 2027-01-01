#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Android 28 / arm64. The SDK links these archives into the viewer.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${NDK_BIN:?Run through build.sh}"
mkdir -p build/obj build/lib
cc="$NDK_BIN/aarch64-linux-android28-clang"
cxx="$cc++"
of=build/deps/openofdm
sdk=build/deps/tinkerglass
wfb=build/deps/wfb-ng/src
flags=(-O3 -g0 -fPIC -ffunction-sections -fdata-sections -fvisibility=hidden
       -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Iinclude -Ibuild/media/include)

# The generated N3 contract and radio client must precede the upstream defaults.
radio=("${flags[@]}" -mcpu=cortex-a55 -DN3_PHY_NEON -std=gnu11
       -Ibuild/radio -Iradio -Iradio/phy -I"$sdk/device/sdk" -I"$of" -I"$of/view"
       -include build/radio/tg_contract.h -include build/radio/tg_open_ofdm_contract.h)
"$cc" "${radio[@]}" -c "$of/view/load.c" -o build/obj/runtime.o
"$cc" "${radio[@]}" -c radio/input.c -o build/obj/input.o
"$cc" "${radio[@]}" -c radio/phy/n3_phy_ldpc.c -o build/obj/ldpc.o
for file in ht40 service; do
    "$cc" "${radio[@]}" -Wall -Wextra -Werror -c "radio/$file.c" -o "build/obj/$file.o"
done

# Upstream rx.cpp is built as an in-process WFB receiver. No pcap, CLI or transmitter.
wifi=("${flags[@]}" -DNDEBUG -Iviewer -Iviewer/wfb -I"$wfb" -idirafter build/deps/libpcap
      '-DPREINCLUDE_FILE="wfb_log.h"' -D__WFB_RX_SHARED_LIBRARY__
      -DZFEX_UNROLL_ADDMUL_SIMD=8 -DZFEX_USE_ARM_NEON -DZFEX_INLINE_ADDMUL
      -DZFEX_INLINE_ADDMUL_SIMD -Wno-deprecated-declarations -Wno-address-of-packed-member)
"$cc" "${wifi[@]}" -std=gnu11 -c "$wfb/zfex.c" -o build/obj/zfex.o
for file in rx wifibroadcast; do
    "$cxx" "${wifi[@]}" -std=c++20 -c "$wfb/$file.cpp" -o "build/obj/$file.o"
done
"$cxx" "${wifi[@]}" -std=c++20 -c viewer/wfb/receiver.cpp -o build/obj/receiver.o

ar="$NDK_BIN/llvm-ar"
rm -f build/lib/libopenipc_radio.a build/lib/libn3_wfb_bridge.a
"$ar" rcs build/lib/libopenipc_radio.a build/obj/{service,runtime,input,ldpc,ht40}.o
"$ar" rcs build/lib/libn3_wfb_bridge.a build/obj/{receiver,rx,wifibroadcast,zfex}.o
for name in sodium avformat avcodec avutil; do
    ln -sf "../media/lib/lib$name.a" "build/lib/lib$name.a"
done
ln -sf "$NDK_BIN/../sysroot/usr/lib/aarch64-linux-android/libz.a" build/lib/libz.a
