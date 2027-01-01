#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Extract the pinned bare-metal toolchain under build/ only.
set -euo pipefail
cd "$(dirname "$0")/.."
case "$(uname -s)-$(uname -m)" in
    Darwin-arm64)
        host=darwin-arm64
        digest=c7c78ffab9bebfce91d99d3c24da6bf4b81c01e16cf551eb2ff9f25b9e0a3818 ;;
    Linux-x86_64)
        host=x86_64
        digest=62a63b981fe391a9cbad7ef51b17e49aeaa3e7b0d029b36ca1e9c3b2a9b78823 ;;
    *)
        echo 'Please add Arm GNU Toolchain 14.2.Rel1 (arm-none-eabi) to PATH.' >&2
        exit 1 ;;
esac

name=arm-gnu-toolchain-14.2.rel1-$host-arm-none-eabi
mkdir -p build
tmp=$(mktemp -d "$PWD/build/arm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
echo "Fetching $name"
curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' \
    "https://developer.arm.com/-/media/Files/downloads/gnu/14.2.rel1/binrel/$name.tar.xz" \
    -o "$tmp/toolchain.tar.xz"
printf '%s  %s\n' "$digest" "$tmp/toolchain.tar.xz" | shasum -a 256 -c -
tar -xf "$tmp/toolchain.tar.xz" -C "$tmp"
test -x "$tmp/$name/bin/arm-none-eabi-gcc"
if [[ -e build/arm ]]; then mv build/arm "$tmp/previous"; fi
mv "$tmp/$name" build/arm
