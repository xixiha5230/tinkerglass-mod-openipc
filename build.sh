#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build a single schema-3 mod ZIP. Nothing here connects to goggles.
set -euo pipefail
cd "$(dirname "$0")"
export LC_ALL=C
export ANDROID_NDK_HOME=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:?Set ANDROID_NDK_HOME to NDK r28c}}
case "$(uname -s)" in
    Darwin) host=darwin-x86_64 ;;
    Linux) host=linux-x86_64 ;;
    *) echo 'Use macOS or Linux.' >&2; exit 1 ;;
esac
export NDK_BIN="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$host/bin"
test -x "$NDK_BIN/aarch64-linux-android28-clang" || { echo "NDK compiler not found in $NDK_BIN" >&2; exit 1; }
# Prefer an existing pinned compiler, or fetch a verified project-local copy.
if [[ "$(arm-none-eabi-gcc -dumpfullversion 2>/dev/null || true)" != 14.2.1 ]]; then
    if [[ ! -x build/arm/bin/arm-none-eabi-gcc ]]; then bash scripts/toolchain.sh; fi
    export PATH="$PWD/build/arm/bin:$PATH"
fi
python=${PYTHON:-python3}
"$python" -c 'import numpy'
bash scripts/deps.sh
bash test/run.sh
sdk=build/deps/tinkerglass
tg=(node "$sdk/bin/tg.js")
"${tg[@]}" dev check --dir=. --firmware=01.00.0900 --strict
"$python" radio/firmware.py
echo 'Building FFmpeg and libsodium (build/media.log)'
bash scripts/media.sh >build/media.log 2>&1 || { tail -40 build/media.log >&2; exit 1; }
bash scripts/native.sh

# Keep generated assets separate from the source tree and the SDK cache.
assets=$(mktemp -d "$PWD/build/assets.XXXXXX")
trap 'rm -rf "$assets"' EXIT
cp build/radio/{ap,cp,l1c,boot,rx}.bin LICENSE "$assets/"
of=build/deps/openofdm
{
    cat NOTICE
    printf '\nOpenOFDM (adapted for the N3 receiver)\n'
    cat "$of/NOTICE" "$of/licenses/THIRD-PARTY-NOTICES"
    printf '\nOpenOFDM and WFB-ng (GPLv3)\n'
    cat "$of/licenses/LICENSE-GPL-3.0.txt"
    printf '\nFFmpeg (LGPLv2.1 or later)\n'
    cat build/media/COPYING.LGPLv2.1
    printf '\nlibsodium (ISC)\n'
    cat build/media/LICENSE.libsodium
    printf '\nlibpcap (headers only)\n'
    cat build/deps/libpcap/LICENSE
} >"$assets/NOTICE"

archive=tinkerglass-mod-zv300.zip
"${tg[@]}" dev pack --dir=. --platform=zv300 --assets="$assets"
"${tg[@]}" dev check --firmware=01.00.0900 --release="$sdk/out/$archive" --strict
"$python" test/package.py "$sdk/out/$archive"
mkdir -p dist
cp "$sdk/out/$archive" "dist/$archive"
(cd dist && shasum -a 256 "$archive" >SHA256SUMS && cat SHA256SUMS)
