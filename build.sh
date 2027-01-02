#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build a single schema-3 mod ZIP. Nothing here connects to goggles.
set -euo pipefail
cd "$(dirname "$0")"
export LC_ALL=C
usage() { echo "Usage: bash build.sh [--release | --debug | --bench | --bench-debug]"; }
if (( $# == 0 )); then set -- --release; fi
if (( $# > 1 )); then usage >&2; exit 2; fi
case "$1" in
    --release|--debug|--bench|--bench-debug) mode=${1#--} ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
esac
echo "Building OpenIPC ($mode)"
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
sdk="$PWD/build/deps/tinkerglass"
tg=(node "$sdk/bin/tg.js")
root=$PWD
mod="$root"
work=$(mktemp -d "$root/build/pack.XXXXXX")
trap 'rm -rf "$work"' EXIT
out="$root/dist"
if [[ "$mode" != release ]]; then
    # One disposable source tree for the SDK, native archives and tests.
    # Never edit the checkout's manifest, headers or release libraries.
    out+="/$mode"
    mod="$work/mod"
    mkdir -p "$mod/build"
    cp -R assets docs include preload radio scripts test viewer "$mod/"
    ln -s "$root/build/deps" "$mod/build/deps"
    "$python" - "$mod" "$mode" <<'PY'
import json, sys
from pathlib import Path
manifest = json.loads(Path("mod.json").read_text())
root, mode = Path(sys.argv[1]), sys.argv[2]
manifest["version"] += ("." if "+" in manifest["version"] else "+") + mode
(root / "mod.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
(root / "include/build_mode.h").write_text(
    f"#pragma once\n#define OPENIPC_DEBUG {int('debug' in mode)}\n#define OPENIPC_BENCH {int('bench' in mode)}\n"
)
PY
fi
(cd "$mod" && bash test/run.sh)
firmwares=(01.00.0900 01.00.1500)
for firmware in "${firmwares[@]}"; do
    "${tg[@]}" dev check --dir="$mod" --firmware="$firmware" --strict
done
"$python" radio/firmware.py
echo 'Building FFmpeg and libsodium (build/media.log)'
bash scripts/media.sh >build/media.log 2>&1 || { tail -40 build/media.log >&2; exit 1; }
if [[ "$mode" != release ]]; then
    ln -s "$root/build/media" "$mod/build/media"
    ln -s "$root/build/radio" "$mod/build/radio"
fi
bash "$mod/scripts/native.sh"

# Keep generated assets separate from the source tree and the SDK cache.
assets="$work/assets"
mkdir "$assets"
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
(cd "$mod" && "${tg[@]}" dev pack --dir=. --platform=zv300 --assets="$assets")
# The SDK has a shared output path. Publish only the bytes we verified.
cp "$sdk/out/$archive" "$work/$archive"
for firmware in "${firmwares[@]}"; do
    "${tg[@]}" dev check --firmware="$firmware" --release="$work/$archive" --strict
done
"$python" test/package.py "$work/$archive" "--$mode"
(cd "$work" && shasum -a 256 "$archive" >SHA256SUMS)
mkdir -p "$out"
mv "$work/$archive" "$work/SHA256SUMS" "$out/"
cat "$out/SHA256SUMS"
echo "$mode package: $out/$archive"
