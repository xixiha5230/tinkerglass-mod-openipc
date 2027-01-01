#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# All checkouts are build inputs. No host tools or device software are installed.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/deps
cd build/deps

checkout() {
    local name=$1 repo=$2 commit=$3
    shift 3
    if [[ ! -d "$name/.git" ]]; then
        local tmp
        tmp=$(mktemp -d "./$name.XXXXXX")
        git init -q "$tmp"
        git -C "$tmp" remote add origin "https://github.com/$repo.git"
        git -C "$tmp" fetch --quiet --no-tags --depth=1 origin "$commit"
        if (( $# )); then
            git -C "$tmp" sparse-checkout set --no-cone "$@"
        fi
        git -C "$tmp" checkout --quiet --detach FETCH_HEAD
        mv "$tmp" "$name"
    fi
    if [[ "$(git -C "$name" rev-parse HEAD)" != "$commit" || -n "$(git -C "$name" status --porcelain)" ]]; then
        echo "Expected clean $repo at $commit. Move build/deps/$name aside and retry." >&2
        exit 1
    fi
}

checkout tinkerglass tinkerglass-org/tinkerglass 225afd69600212cc01c75268bb93a778d896824b
checkout openofdm OpenOFDM/openofdm d744b938a81837fa7e9e687c7a36a53bb887ac36
checkout wfb-ng svpcom/wfb-ng c6339f7a64e2bf9831a70991d12240de3b628290
# The WFB receiver headers use pcap_t. No packet capture library is linked.
checkout libpcap the-tcpdump-group/libpcap bbcbc9174df3298a854daee2b3e666a4b6e5383a \
    '/pcap.h' '/pcap/*.h' '/LICENSE'
checkout omx nitinbngowda/OpenN3Display d23dc573bb45285dc8d8bde23ec6eb4c4e02e671 \
    '/device/pc-display/pc_omx.*' '/device/pc-display/include/OMX_*.h' '/LICENSE'
(cd tinkerglass && pnpm install --frozen-lockfile)

archive() {
    local url=$1 sha=$2 file=${1##*/}
    if [[ -f "$file" ]]; then
        printf '%s  %s\n' "$sha" "$file" | shasum -a 256 -c -
        return
    fi
    # Include transient TLS resets in the retries. An incomplete or
    # mismatched response must never become a cached build input.
    curl -fsSL --retry 3 --retry-all-errors --connect-timeout 15 --max-time 180 \
        --proto '=https' --proto-redir '=https' "$url" -o "$file.part"
    printf '%s  %s\n' "$sha" "$file.part" | shasum -a 256 -c -
    mv "$file.part" "$file"
}

archive https://ffmpeg.org/releases/ffmpeg-9.0.1.tar.xz \
    cf38e0e28c7e5605942c4a77755349b0145804a397af37eb1fb4c77cb237f635
archive https://download.libsodium.org/libsodium/releases/libsodium-1.0.22.tar.gz \
    adbdd8f16149e81ac6078a03aca6fc03b592b89ef7b5ed83841c086191be3349
