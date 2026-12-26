#!/bin/sh
# Builds with sanitizers and runs the model's own check and the core's tests, the latter on four kinds of chip side by side.
# Then the proofs of g9_proof.h (proof_test.cpp) on the same chips and on copies of the core with one fault each, the kit's script
# (test_kit.sh), and on Linux the compiler's look at g9_vfio.cpp.
# G9_DRIVER: another source for the core. An argument runs only the tests whose name has it. G9_SIM_LOG=1 prints the core's log
# and every complaint of the model. G9_CHIP (tlb, slow, measured, irq) is what this script sets for the further runs.
set -u
cd "$(dirname "$0")" || exit 1
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
flags="-std=c++17 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I.. -I."
status=0
# accel_g9 and the shared user client on it (run_accel.sh), beside everything else: address and undefined behaviour, and the threaded
# test once more with the thread sanitizer
# the thread sanitizer cannot start on every layout that Linux's address randomisation comes up with
fixed=; ! setarch "$(uname -m)" -R true 2>/dev/null || fixed="setarch $(uname -m) -R"
# the shared client: beside this folder in the repository, or where G9_PUBLIC says
[ -d ../../NVClean/src ] && : "${G9_PUBLIC:=$PWD/../..}" || : "${G9_PUBLIC:=$PWD/../../../gen9-public}"; export G9_PUBLIC
if [ $# = 0 ] && [ -d "$G9_PUBLIC" ]; then
	for k in accel client tsan; do
		{
			sh run_accel.sh "$out/$k.d" $k && TSAN_OPTIONS="suppressions=$PWD/tsan.supp" $fixed "$out/$k.d/test"
			echo $? >"$out/$k.status"
		} >"$out/$k.log" 2>&1 &
	done
fi
${CXX:-c++} $flags selfcheck.cpp -o "$out/selfcheck" &
a=$!
${CXX:-c++} $flags g9_test.cpp ${G9_DRIVER:-../g9.cpp} -o "$out/g9_test" || status=1
wait $a && "$out/selfcheck" || status=1
[ -x "$out/g9_test" ] || exit 1
for k in usual tlb slow measured irq; do
	{ G9_CHIP=$k "$out/g9_test" "$@" >"$out/$k" 2>&1; echo $? >"$out/$k.status"; } &
done
wait
for k in usual tlb slow measured irq; do
	echo "-- chip: $k"
	cat "$out/$k"
	[ "$(cat "$out/$k.status")" = 0 ] || status=1
done
[ $# -gt 0 ] && exit $status

# faults in how the interrupt's registers are handled, made on the way between the core and the chip: a test must catch each
if [ $# = 0 ]; then
	echo "-- interrupt faults"
	plants="iir-kept iir-clear-first stop-armed sleep-armed blitter-half no-rearm"
	for p in $plants; do
		{ G9_PLANT=$p "$out/g9_test" irq_ >"$out/plant.$p" 2>&1; echo $? >"$out/plant.$p.status"; } &
	done
	wait
	for p in $plants; do
		caught=$(sed -n 's/^FAIL  \(irq_[a-z_]*\) .*/\1/p' "$out/plant.$p" | tr '\n' ' ')
		if [ "$(cat "$out/plant.$p.status")" != 0 ] && [ -n "$caught" ]; then echo "ok  $p -> $caught"
		else echo "FAIL  $p is not caught"; status=1; fi
	done
fi

echo "-- proofs"
if ${CXX:-c++} $flags -c proof_test.cpp -o "$out/proof_test.o" && ${CXX:-c++} $flags "$out/proof_test.o" ${G9_DRIVER:-../g9.cpp} -o "$out/proof"; then
	for k in usual tlb slow measured irq; do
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

echo "-- safe start"
start() {		# name, sed expression ('' for the real thing)
	mkdir "$out/st-$1"
	sed "$2" ../start_record.cpp >"$out/st-$1/start_record.cpp"
	if [ -n "$2" ] && cmp -s ../start_record.cpp "$out/st-$1/start_record.cpp"; then
		echo "FAIL  $1: the fault was not planted" >"$out/st-$1/result"
		return
	fi
	if ! ${CXX:-c++} -std=c++17 -Wall -Wextra -O1 -I.. start_test.cpp "$out/st-$1/start_record.cpp" -o "$out/st-$1/test" 2>"$out/st-$1/build"; then
		echo "FAIL  $1: does not build: $(head -3 "$out/st-$1/build")" >"$out/st-$1/result"
		return
	fi
	said=$("$out/st-$1/test")
	code=$?
	if [ -z "$2" ]; then
		if [ $code = 0 ]; then echo "$said"; else echo "FAIL  safe start"; echo "$said"; fi >"$out/st-$1/result"
	elif [ $code = 1 ]; then
		echo "ok  $1 -> $(echo "$said" | grep -m1 FAIL)" >"$out/st-$1/result"
	else
		echo "FAIL  $1: the test said $code" >"$out/st-$1/result"
	fi
}
start real '' &
start touch-before-written 's/return WRITE;$/return WRITE | TOUCH;/' &
start never-gives-up 's/old.failures >= GIVE_UP/old.failures > 100/' &
start trying-forgotten 's/if (old.state == TRYING) return/if (old.state == 99) return/' &
start checksum-ignored 's/v.crc != crc32/false \&\& v.crc != crc32/' &
start good-at-once 's/if (m->stayMs < STAY_MS) return 0;/;/' &
start no-picture-limit 's/return m->waitMs >= NO_PICTURE_MS ?/return m->waitMs > NO_PICTURE_MS ?/' &
start loss-after-good-unwritten 's/if (m->note.state != TRYING) {/if (false) {/' &
start shutdown-forgives-all 's/nothingAgainst = !m->everAsked || m->hadPicture;/nothingAgainst = true;/' &
start unwritten-still-touches 's/if (!ok) {$/if (!ok \&\& false) {/' &
start crash-loop-kept 's/m->deaths >= DEATHS/m->deaths > 1000/' &
start unreadable-is-none 's/if (r != READ_OK) {$/if (r != READ_OK \&\& n) {/' &
start asleep-counts 's/if (m->asleep || !running(m))/if (!running(m))/' &
start damaged-is-fresh 's/return settle(m, DOUBT, 1);/return arm(m);/' &
start new-build-inherits 's/if (!same) return arm(m);.*/(void)same;/' &
start refused-forgotten 's/(refused \&\& !retryProofs) ||/(refused \&\& false) ||/' &
start refused-for-hand-too 's/(refused \&\& !retryProofs) ||/(refused) ||/' &
start good-keeps-count '/^	m->note.failures = 0;$/d' &
start late-one-left-black '/m->lateRestart = 1;$/{n;s/return RESTART;/return 0;/;}' &
start no-vulkan-restarts 's/ \& ~(uint32_t)RESTART;/;/' &
start no-vulkan-uncounted 's/return takeAway(m, NO_VULKAN).*/m->phase = OFF; return TAKE;/' &
wait
cat "$out"/st-*/result
[ "$(cat "$out"/st-*/result | grep -cE '^ok  [a-z-]+ -> FAIL')" = 20 ] && ! grep -q '^FAIL' "$out"/st-*/result || status=1

# start_store.cpp and start_wire.cpp as the kext has them, on stand-ins for the kernel's lock, thread and file calls (store_fake.h)
echo "-- safe start, the kext's side"
mkdir -p "$out/store/IOKit" "$out/store/kern" "$out/store/sys"
for h in IOKit/IOLib.h IOKit/IOLocks.h kern/clock.h sys/fcntl.h sys/uio.h sys/vnode.h sys/vnode_if.h kext.h; do
	echo '#include "store_fake.h"' >"$out/store/$h"
done
s="-std=c++17 -Wall -Wextra -Wno-unused-parameter -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I.. -I../kext"
${CXX:-c++} $s -I"$out/store" -I. -c ../kext/start_store.cpp -o "$out/store/store.o" &&
	${CXX:-c++} $s store_test.cpp ../kext/start_wire.cpp ../start_record.cpp "$out/store/store.o" -o "$out/store/test" -lpthread &&
	"$out/store/test" || status=1

# the completion interrupt: kext/irq_line.cpp and accel_g9's part, on a core of a few lines (irq_fake.h, no chip model); then the same
# with one fault each, which the test must notice
irq() {		# name, file (from ..), sed expression ('' for the real thing)
	d=$out/irq-$1
	mkdir -p "$d/src/kext" "$d/IOKit" "$d/kern" "$d/sys" "$d/libkern"
	for h in IOKit/IOLib.h IOKit/IOLocks.h kern/clock.h sys/systm.h libkern/libkern.h; do echo '#include "irq_fake.h"' >"$d/$h"; done
	cp ../accel_g9.cpp ../accel_g9.h ../g9.h "$d/src/"
	cp ../kext/irq_line.cpp ../kext/irq_line.h "$d/src/kext/"
	if [ -n "$3" ]; then
		sed "$3" "../$2" >"$d/src/$2"
		if cmp -s "../$2" "$d/src/$2"; then echo "FAIL  $1: the fault was not planted" >"$d/result"; return; fi
	fi
	if ! ${CXX:-c++} -std=c++17 -Wall -Wextra -Wno-unused-parameter -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$d" -I"$d/src" -I"$d/src/kext" -I. -I"$G9_PUBLIC/NVClean/src" irq_test.cpp "$d/src/accel_g9.cpp" "$d/src/kext/irq_line.cpp" \
		-o "$d/test" -lpthread 2>"$d/build"; then
		echo "FAIL  $1: does not build: $(head -3 "$d/build")" >"$d/result"
		return
	fi
	said=$("$d/test" 2>&1)
	code=$?
	if [ -z "$3" ]; then
		if [ $code = 0 ]; then echo "$said"; else echo "FAIL  interrupt"; echo "$said"; fi >"$d/result"
	elif [ $code != 0 ]; then
		echo "ok  $1 -> $(echo "$said" | grep -m1 -E 'FAIL|ERROR' || echo "ended with $code")" >"$d/result"
	else
		echo "FAIL  $1: the test did not notice" >"$d/result"
	fi
}
if [ -d "$G9_PUBLIC" ]; then
	echo "-- completion interrupt"
	l=kext/irq_line.cpp
	irq real "" "" &
	irq handler-after-stop $l 's/if (__atomic_load_n(&l->armed, __ATOMIC_SEQ_CST)) {/if (true) {/' &
	irq handler-not-waited-for $l 's/while (__atomic_load_n(&l->inside, __ATOMIC_SEQ_CST)) l->h.pause(l->h.ctx);/;/' &
	irq line-kept-at-stop accel_g9.cpp 's/if (g.line.gone) g.line.gone(g.line.ctx);/;/' &
	irq line-on-at-sleep accel_g9.cpp '/the master as found before the power goes/d' &
	irq line-not-decided-anew accel_g9.cpp '/decided anew$/d' &
	irq master-not-restored $l '/MASTER, l->found);/d' &
	irq master-left-off $l 's/over ? l->found : MASTER_ON/over ? l->found : 0/' &
	irq master-over-display kext/irq_line.h '/{0x4440C, 0xFFFFFFFF},/d' &
	irq master-over-blitter kext/irq_line.h 's/{0x4430C, 0xFFFF0000}/{0x4430C, 0}/' &
	irq strangers-for-ever $l 's/l->strangers >= STRANGERS;/l->strangers > ~0u - 1;/' &
	irq step-long-without accel_g9.cpp 's/? LONG_STEP_US : STEP_US;/? LONG_STEP_US : LONG_STEP_US;/' &
	irq step-stays-long accel_g9.cpp 's/stats.interrupts != g.interrupts ? LONG/stats.interrupts ? LONG/' &
	irq step-too-long accel_g9.cpp 's/LONG_STEP_US = 2000;/LONG_STEP_US = 20000;/' &
	irq wake-lost accel_g9.cpp '/__atomic_store_n(&g.irqWoke, 1,/d' &
	irq battery-not-told accel_g9.cpp '/g9SetBattery(core, g.battery);/d' &
	wait
	cat "$out"/irq-*/result
	[ "$(cat "$out"/irq-*/result | grep -cE '^ok  [a-z-]+ -> ')" = 15 ] && ! grep -q '^FAIL' "$out"/irq-*/result || status=1
fi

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
