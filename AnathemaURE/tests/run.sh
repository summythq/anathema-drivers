#!/bin/bash
# The driver's own source on a made-up IOKit and adapter (fake.h), with the address and undefined behaviour sanitizers. No kernel
# headers and no Apple files. --mutate: with each of the protections taken out, which lifecycle.cpp has to notice.
set -euo pipefail; export ASAN_OPTIONS=${ASAN_OPTIONS:-symbolize=0}; cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; CXX=${CXX:-clang++}
for h in $(sed -n 's/^#include <\(.*\)>/\1/p' ../AnathemaURE.cpp); do mkdir -p "$T/inc/$(dirname "$h")"; echo '#include "fake.h"' > "$T/inc/$h"; done
build() { $CXX -std=gnu++17 -w -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-sanitize=vptr -I"$T/inc" -I"$1/tests" "$1/tests/lifecycle.cpp" -o "$T/t"; }
build ..; "$T/t"
[ "${1:-}" = --mutate ] || exit 0
missed=0; while IFS='~' read -r what old new; do old=${old//'\n'/$'\n'} new=${new//'\n'/$'\n'}
  rm -rf "$T/m"; mkdir "$T/m"; cp ../*.cpp ../*.h "$T/m/"; mkdir "$T/m/tests"; cp lifecycle.cpp fake.h "$T/m/tests/"
  OLD=$old NEW=$new perl -0pi -e '$n = s/\Q$ENV{OLD}\E/$ENV{NEW}/; END { exit !$n }' "$T/m/AnathemaURE.cpp" || { echo "$what: no such text"; exit 1; }
  build "$T/m" 2> "$T/e" || { echo "$what: does not build"; head -3 "$T/e"; exit 1; }
  if perl -e 'alarm 60; exec @ARGV' "$T/t" > "$T/o" 2>&1; then echo "MISSED  $what"; missed=1; else echo "caught  $what: $(grep -m1 -E 'FAIL|Assertion|ERROR|runtime error' "$T/o" | cut -c1-110)"; fi
done <<'M'
the adapter is taken without being asked for~if (!askedFor()) {~if (false) {
the interface is taken without being asked for~askedFor() ? super::probe(provider, score) : NULL~super::probe(provider, score)
any value asks for it~&& v == 1~
a transfer does not hold the driver~void took() { retain();~void took() { retain(); release();
an end does not wait for transfers~for (int i = 0; inFlight &&~for (int i = 0; false &&
transfers are left when it ends~if (first || pm.drainFailed) me->abortPipes();~
packets wait for a driver that is gone~    queue->flush();~
a halted pipe stays so~IOReturn r = pipe->clearStall(true);~IOReturn r = kIOReturnError;
a pipe that fails is cleared without end~if (!halted || tried) return;~if (!halted) return;
a failed receive is not noticed~        me->haltedIn = true;~
a failed send is not noticed~me->haltedOut = true; me->refill~me->refill
waking is tried once~    unsigned wait = power.retry();~    unsigned wait = 0;
a late adapter is asked at once again~timer->setTimeoutMS(wait * 1000);~timer->setTimeoutMS(1);
waking skips the bring-up~(!power.needsInit || chipPowerInit())~true
a silent chip is left alone~if (silent >= kLostTicks) {~if (false) {
one lost answer takes the link down~if (ctrlErrors != before) return false;\n    bool up~bool up
the interface's end leaves the retry~if (!enabled) { if (timer) timer->cancelTimeout(); return kIOReturnSuccess; }~if (!enabled) return kIOReturnSuccess;
sleep leaves the retry~if (!enabled) { timer->cancelTimeout(); return~if (!enabled) { return
late errors are counted in an interface that is gone~status != kIOReturnAborted && me->enabled) {\n        if (me->stats) me->stats->outputErrors++;~status != kIOReturnAborted) {\n        if (me->stats || true) me->stats->outputErrors++;
M
exit $missed
