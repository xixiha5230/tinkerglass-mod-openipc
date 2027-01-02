#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Supply a previous release as the optional argument to exercise upgrades.
set -euo pipefail
if [[ $# -gt 1 ]]; then echo "Usage: $0 [previous-mod.zip]" >&2; exit 2; fi
if [[ $# -eq 1 && "$1" != /* ]]; then set -- "$PWD/$1"; fi
cd "$(dirname "$0")/.."
root=$PWD
cd build/deps/tinkerglass
node bin/tg.js dev build --core-only --no-cache --platform=zv300
core=(out/tinkerglass-[0-9]*-zv300.zip)
if [[ ${#core[@]} -ne 1 || ! -f "${core[0]}" ]]; then
    echo 'Expected one N3 core bundle in build/deps/tinkerglass/out/' >&2
    exit 1
fi
plan=(node --import tsx "$root/test/plan.mjs" "${core[0]}" "$root/dist/tinkerglass-mod-zv300.zip")
"${plan[@]}" "${1:-}" 01.00.0900
# Releases before 0.4.26 only supported 0900.
"${plan[@]}" "" 01.00.1500
