#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
# Compile the actual diagnostic function and its call through the anfb decision.
sed -n '/^static void logConsoleGeometry(/,/^}$/p' AnathemaFB/AnathemaFB.cpp >"$tmp/geometry.inc"
sed -n '/^\tlogConsoleGeometry(pci, vendor, device);/,/FBProbeWay way = fbProbeWay/p' \
    AnathemaFB/AnathemaFB.cpp >"$tmp/decision.inc"
test -s "$tmp/geometry.inc" && test -s "$tmp/decision.inc" || exit 1
flags=(-std=c++17 -Wall -Wextra -Werror -I. -I"$tmp")
if [[ -n "${SAN:-}" ]]; then flags+=(-fsanitize=address,undefined -fno-sanitize-recover=all); fi
for src in AnathemaFB/navi31_test.cpp tests/gpu/{gpu,probe}_test.cpp; do
    "${CXX:-c++}" "${flags[@]}" "$src" -o "$tmp/test"
    "$tmp/test"
done
