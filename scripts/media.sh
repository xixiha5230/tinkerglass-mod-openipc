#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build the RTP demuxer, HEVC parser and WFB crypto for Android arm64.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."
: "${NDK_BIN:?Run through build.sh}"
deps=$PWD/build/deps
dst=$PWD/build/media
jobs=${JOBS:-6}
stamp=$(cat "$NDK_BIN/../../../../../source.properties" "$0" \
    "$PWD/scripts/deps.sh" | shasum -a 256 | cut -d' ' -f1)
if [[ -f "$dst/.ready" && "$(cat "$dst/.ready")" == "$stamp" &&
      -f "$dst/lib/libsodium.a" && -f "$dst/lib/libavformat.a" &&
      -f "$dst/lib/libavcodec.a" && -f "$dst/lib/libavutil.a" ]]; then
    exit 0
fi
stage=$(mktemp -d "$PWD/build/media.XXXXXX")
trap 'rm -rf "$stage"' EXIT
cd "$stage"
tar -xf "$deps/ffmpeg-9.0.1.tar.xz"
tar -xf "$deps/libsodium-1.0.22.tar.gz"
mkdir ffmpeg
export CC="$NDK_BIN/aarch64-linux-android28-clang" CXX="$NDK_BIN/aarch64-linux-android28-clang++"
export AR="$NDK_BIN/llvm-ar" NM="$NDK_BIN/llvm-nm" STRIP="$NDK_BIN/llvm-strip" RANLIB="$NDK_BIN/llvm-ranlib"
(
    cd ffmpeg
    ../ffmpeg-9.0.1/configure --prefix="$stage/install" --enable-cross-compile --target-os=android \
        --arch=aarch64 --cpu=armv8-a --cc="$CC" --cxx="$CXX" --nm="$NM" \
        --ar="$AR" --ranlib="$RANLIB" --strip="$STRIP" \
        --disable-autodetect --disable-everything --disable-debug --disable-doc --disable-programs \
        --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale --enable-small \
        --disable-shared --enable-static --enable-pic --enable-demuxer=sdp --enable-parser=hevc \
        --extra-cflags="-ffunction-sections -fdata-sections -fvisibility=hidden -ffile-prefix-map=$PWD=." \
        --disable-symver
    grep -qx '#define CONFIG_SDP_DEMUXER 1' config_components.h
    grep -qx '#define CONFIG_HEVC_PARSER 1' config_components.h
    make -j"$jobs" install-libs install-headers
)
(
    cd libsodium-1.0.22
    CFLAGS="-O2 -g0 -fPIC -ffunction-sections -fdata-sections -fvisibility=hidden -ffile-prefix-map=$stage=." \
        ./configure --quiet --prefix="$stage/install" --host=aarch64-linux-android \
        --disable-shared --enable-static --with-pic
    make -s -j"$jobs" install
)
cp ffmpeg-9.0.1/COPYING.LGPLv2.1 install/
cp libsodium-1.0.22/LICENSE install/LICENSE.libsodium
echo "$stamp" >install/.ready
if [[ -e "$dst" ]]; then mv "$dst" "$stage/previous"; fi
mv install "$dst"
