#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host fixtures need no device, ADB or network. Optional headers are used only if present.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
"${PYTHON:-python3}" test/bench.py
echo 'ok  bench'
flags=(-std=c11 -Wall -Wextra -Werror -pthread -Itest/fake -Iinclude -Ipreload -Iviewer -Iradio -Iradio/phy)
for source in test/*.c; do
    name=${source##*/}
    name=${name%.c}
    mkdir "$out/$name"
    set --
    if [[ "$name" = ht40 ]]; then
        set -- radio/phy/n3_phy_ldpc.c radio/ht40.c -lm -lz
    elif [[ "$name" = worker ]]; then
        set -- radio/phy/n3_phy_ldpc.c -lm -lz
    elif [[ "$name" = omx_graph ]]; then
        omx=build/deps/omx/device/pc-display
        if [[ ! -f "$omx/pc_omx.h" ]]; then
            echo 'skip  omx_graph (requires the headers fetched by scripts/deps.sh)'
            continue
        fi
        set -- -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -Wno-cpp -I"$omx" -I"$omx/include" viewer/omx_graph.c
    elif [[ "$name" = live_au ]]; then
        set -- viewer/n3_live_au.c
    fi
    "${CC:-cc}" "${flags[@]}" "$source" "$@" -o "$out/$name/check"
    (cd "$out/$name" && ./check >/dev/null)
    if [[ "$name" = find_native ]]; then
        (cd "$out/$name" && ./check 0900 >/dev/null)
    fi
    echo "ok  $name"
done

"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -Iinclude -Iviewer test/session_buffer.cpp -o "$out/session_buffer"
"$out/session_buffer"
echo 'ok  session_buffer'

# Host FFmpeg is optional. The Android build pins its own source release.
if command -v pkg-config >/dev/null && pkg-config --exists 'libavformat >= 61' libavcodec libavutil; then
    "${CC:-cc}" -std=c11 -Iinclude -Iviewer -c viewer/n3_live_au.c -o "$out/au.o"
    # pkg-config expands to a series of compiler and linker flags.
    # shellcheck disable=SC2046
    "${CXX:-c++}" -std=c++20 -pthread -Iinclude -Iviewer test/rtp.cpp "$out/au.o" \
        $(pkg-config --cflags --libs libavformat libavcodec libavutil) -o "$out/rtp"
    "$out/rtp"
    echo 'ok  rtp'
else
    echo 'skip  rtp (requires host FFmpeg 7 or newer and pkg-config)'
fi
