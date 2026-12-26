#!/bin/sh
# Builds accel_test and client_test against the public sources (read only) and the stand-ins in them. G9_PUBLIC: their folder.
#   run_accel.sh OUT accel|client|tsan
set -eu
t=$(cd "$(dirname "$0")" && pwd)
out=$1; what=$2
P=$(cd "${G9_PUBLIC:?}" && pwd)/NVClean
cc=${CXX:-c++}
mkdir -p "$out/inc"
# The kernel's headers: kern.h of the client's own host check, in a copy with changes for this use: task_t is not the host's Mach one, pages have the chip's
# addresses (kern_phys), and IOUserClient is the KDK's size on any host, without IOKit's own lock (the client turns it off)
# (awk: BSD and GNU sed differ in how they write a new line)
awk '
	/^typedef struct task \*task_t;/ { print "#define task_t ktask_t" }
	/^void \*kern_alloc\(size_t n\);/ { print "uint64_t kern_phys(const void *p);" }
	/return \(uint64_t\)bytes \+ off; }/ { sub(/return \(uint64_t\)bytes \+ off; }/, "return kern_phys(bytes + off); }") }
	/uint8_t pad\[0xd8/ { print "    uint8_t pad[0xd8 - sizeof(IOService) - 8];"; next }
	/pthread_rwlock_t ipc = / { next }
	{ print }
' "$P/tools/clientcheck/kern.h" >"$out/inc/kern.h"
grep -q 'return kern_phys' "$out/inc/kern.h"
while read -r h; do mkdir -p "$out/inc/${h%/*}"; echo '#include "kern.h"' >"$out/inc/$h"; done <"$P/tools/clientcheck/headers"
[ "$(uname -s)" = Darwin ] || { mkdir -p "$out/inc/mach"; printf '#pragma once\n#include <stdint.h>\nextern "C" uint64_t mach_absolute_time(void);\n' >"$out/inc/mach/mach_time.h"; }
san="-fsanitize=address,undefined -fno-sanitize-recover=all"
[ "$what" != tsan ] || san="-fsanitize=thread"
flags="-std=gnu++17 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-private-field -Wno-inconsistent-missing-override -Wno-unused-function -Wno-macro-redefined $san -I$out/inc -I$t/.. -I$t -I$t/host -I$P/src -I$P/src/kext"
build() {	# source, object
	$cc $flags -c "$1" -o "$out/$2.o"
}
for f in "$t/../g9.cpp:g9" "$t/../accel_g9.cpp:accel_g9" "$t/host/host.cpp:host"; do
	build "${f%:*}" "${f#*:}" &
	eval "p_${f#*:}=\$!"
done
if [ "$what" = accel ]; then
	build "$t/accel_test.cpp" main
	wait $p_g9; wait $p_accel_g9; wait $p_host
	$cc $san "$out/main.o" "$out/g9.o" "$out/accel_g9.o" "$out/host.o" -o "$out/test" -lpthread
else
	# The changes to the client that the test needs, in a copy: the two patches of notes/CLIENT-WISHES.md 3 and 4 where they are there
	# (G9_WISHES; without them, or a client that has them already, the test expects what the client does), and one line for 1
	mkdir -p "$out/nv"
	cp -R "$P/src/kext" "$P/src/uapi" "$P/src/accel.h" "$P/src/mk.h" "$out/nv/"
	chmod -R u+w "$out/nv"
	wishes=${G9_WISHES:-$t/client-wishes}
	for p in "$wishes"/*.patch; do
		[ ! -f "$p" ] || grep -q AGPU_PARAM_DEVICE_LOST "$out/nv/kext/gpuclient.cpp" || patch -s -p2 -d "$out/nv" <"$p"
	done
	! grep -q AGPU_PARAM_DEVICE_LOST "$out/nv/kext/gpuclient.cpp" || flags="$flags -DG9_WISHES"
	flags="-I$out/nv -I$out/nv/kext $flags"
	awk '/^    nvc_accel_bo_free\(conn, b->nv\);$/ { print "    if (b->buf && nvc_accel_bo_keep(b->nv)) b->buf->retain();" } { print }' \
	    "$out/nv/kext/gpuclient.cpp" >"$out/gpuclient_patched.cpp"
	grep -q nvc_accel_bo_keep "$out/gpuclient_patched.cpp"
	for f in gpusync gpulimit surffence; do build "$out/nv/kext/$f.cpp" "$f" & eval "p_$f=\$!"; done
	$cc $flags -I"$out" -c "$t/client_test.cpp" -o "$out/main.o"
	wait $p_g9; wait $p_accel_g9; wait $p_host; wait $p_gpusync; wait $p_gpulimit; wait $p_surffence
	$cc $san "$out/main.o" "$out/g9.o" "$out/accel_g9.o" "$out/host.o" "$out/gpusync.o" "$out/gpulimit.o" "$out/surffence.o" -o "$out/test" -lpthread
fi
