#!/bin/sh
# Builds with sanitizers and runs the model's own check and the core's tests, the latter on three kinds of chip side by side.
# G9_DRIVER: another source for the core. An argument runs only the tests whose name has it. G9_SIM_LOG=1 prints the core's log
# and every complaint of the model. G9_CHIP (tlb, slow) is what this script sets for the two further runs.
set -u
cd "$(dirname "$0")" || exit 1
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
flags="-std=c++17 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I.. -I."
status=0
${CXX:-c++} $flags selfcheck.cpp -o "$out/selfcheck" &
a=$!
${CXX:-c++} $flags g9_test.cpp ${G9_DRIVER:-../g9.cpp} -o "$out/g9_test" || status=1
wait $a && "$out/selfcheck" || status=1
[ -x "$out/g9_test" ] || exit 1
for k in usual tlb slow; do
	{ G9_CHIP=$k "$out/g9_test" "$@" >"$out/$k" 2>&1; echo $? >"$out/$k.status"; } &
done
wait
for k in usual tlb slow; do
	echo "-- chip: $k"
	cat "$out/$k"
	[ "$(cat "$out/$k.status")" = 0 ] || status=1
done
exit $status
