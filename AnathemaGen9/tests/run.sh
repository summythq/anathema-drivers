#!/bin/sh
# Builds with sanitizers and runs the model's own check and the core's tests, the latter on three kinds of chip side by side.
# Then the proofs of g9_proof.h (proof_test.cpp) on the same chips and on copies of the core with one fault each, the kit's script
# (test_kit.sh), and on Linux the compiler's look at g9_vfio.cpp.
# G9_DRIVER: another source for the core. An argument runs only the tests whose name has it. G9_SIM_LOG=1 prints the core's log
# and every complaint of the model. G9_CHIP (tlb, slow) is what this script sets for the two further runs.
set -u
cd "$(dirname "$0")" || exit 1
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
flags="-std=c++17 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I.. -I."
status=0
# accel_g9 and the shared user client on it (run_accel.sh), beside everything else: address and undefined behaviour, and the threaded
# test once more with the thread sanitizer
# the shared client: beside this folder in the repository, or where G9_PUBLIC says
[ -d ../../NVClean/src ] && : "${G9_PUBLIC:=$PWD/../..}" || : "${G9_PUBLIC:=$PWD/../../../gen9-public}"; export G9_PUBLIC
if [ $# = 0 ] && [ -d "$G9_PUBLIC" ]; then
	for k in accel client tsan; do
		{
			sh run_accel.sh "$out/$k.d" $k && TSAN_OPTIONS="suppressions=$PWD/tsan.supp" "$out/$k.d/test"
			echo $? >"$out/$k.status"
		} >"$out/$k.log" 2>&1 &
	done
fi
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
[ $# -gt 0 ] && exit $status

echo "-- proofs"
if ${CXX:-c++} $flags -c proof_test.cpp -o "$out/proof_test.o" && ${CXX:-c++} $flags "$out/proof_test.o" ${G9_DRIVER:-../g9.cpp} -o "$out/proof"; then
	for k in usual tlb slow; do
		if [ $k = usual ]; then "$out/proof"; else G9_CHIP=$k "$out/proof"; fi >"$out/proof.$k" 2>&1 || status=1
		cat "$out/proof.$k"
	done
else
	status=1
fi

# one fault each, planted with sed in a copy of the core: a proof must fail and say something useful
echo "-- proofs on a broken core"
plant() {		# name, sed expression, words the failing proof must say, kind of chip
	mkdir "$out/$1"
	sed "$2" ../g9.cpp >"$out/$1/g9.cpp"
	if cmp -s ../g9.cpp "$out/$1/g9.cpp"; then
		echo "FAIL  $1: the fault was not planted" >"$out/$1/result"
		return
	fi
	if ! ${CXX:-c++} $flags "$out/proof_test.o" "$out/$1/g9.cpp" -o "$out/$1/proof" 2>"$out/$1/build"; then
		echo "FAIL  $1: does not build: $(head -3 "$out/$1/build")" >"$out/$1/result"
		return
	fi
	said=$("$out/$1/proof" broken ${4:-} 2>/dev/null)
	if [ $? = 0 ] && echo "$said" | grep -q "$3"; then
		echo "ok  $1 -> $said" >"$out/$1/result"
	else
		echo "FAIL  $1: wanted '$3', got: $(echo "$said" | tail -4)" >"$out/$1/result"
	fi
}
plant read-only-ignored 's/(flags \& G9_MAP_READONLY ? 0 : PTE_WRITE)/PTE_WRITE/' 'read-only page stays' &
plant one-address-space 's/arm(h, x, head, c->top->m.bus\[0\]/arm(h, x, head, h->clients[0]->top->m.bus[0]/' 'two clients' &
plant first-batch-only 's/for (uint32_t i = 0; i < n; i++) {$/for (uint32_t i = 0; i < 1; i++) {/' '16 batches' &
plant page-before 's/index(p, 0), bus\[i\] | bits)/index(p, 0), *(bus + i - 1) | bits)/' 'a store by a batch' &
plant no-turns-shared 's/bool shared = othersWait(h, c);/bool shared = false;(void)othersWait;/' '100 turns: only' &
plant ring-too-long 's/(RING_BYTES - PAGE) | 1/(2 * RING_BYTES - PAGE) | 1/' 'FAILED' &
plant unmap-keeps-entry 's/setEntry(h, leaf, i, 0);/(void)i;/' 'same address: g9Map' &
plant no-tlb-invalidate 's/wr(h, TLB_CTRL, 1);/(void)0;/' 'same address' tlb &
plant hang-not-marked 's/c->dead = c->dead || hung;/(void)hung;/' 'FAILED' &
plant innocent-loses-jobs 's/c->launched = c->ended = c->seq;/&for (G9Client *o : h->clients) if (o) o->count = 0;/' 'endless batch.*innocent' &
plant no-hang-limit 's/else if (t - h->progressAt > h->limit) abortTurn(h, true);/;/' 'FAILED' &
plant stop-says-lost 's/int r = h->lost ? G9_ELOST : G9_OK;/int r = G9_ELOST;/' 'stop: g9Stop' &
plant no-second-start 's/if (!ops || !chip || cfg->entries > (1u << 20)) return nullptr;/static int starts; if (starts++) return nullptr; &/' 'start again' &
wait
cat "$out"/*/result
[ "$(cat "$out"/*/result | grep -c '^ok')" = 13 ] || status=1

echo "-- kit script"
sh test_kit.sh || status=1

if [ -d "$G9_PUBLIC" ]; then
	wait
	for k in accel client tsan; do
		echo "-- user client: $k"
		cat "$out/$k.log"
		[ "$(cat "$out/$k.status" 2>/dev/null)" = 0 ] || status=1
	done
else
	echo "skipped: accel_g9 and the user client need the public sources (G9_PUBLIC)"
fi

if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ]; then
	${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -I.. ../g9_vfio.cpp ../g9.cpp -o "$out/gen9-vfio" && echo "ok  g9_vfio.cpp compiles" ||
		status=1
else
	echo "skipped: g9_vfio.cpp is compiled on Linux x86-64 only"
fi
exit $status
