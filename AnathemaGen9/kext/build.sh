#!/bin/bash
# build.sh OUT: AnathemaGen9.kext into the folder OUT. It is only built here, never loaded.
#   ANATHEMA_KEXTLD  anathema-kextld (cargo build --release -p anathema-kc --bin anathema-kextld)
#   PUBLIC           the folder with the shared NVClean sources (default: beside this driver)
#   SDK_HEADERS      kernel headers (default: MacKernelSDK is what the other kexts use; else Xcode's Kernel.framework)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/.." && pwd)
out=${1:?build.sh OUT}; : "${ANATHEMA_KEXTLD:?}"
[ ! -d "$src/../NVClean/src" ] || : "${PUBLIC:=$src/..}"
PUBLIC=${PUBLIC:-$src/../../gen9-public}
SDK_HEADERS=${SDK_HEADERS:-$(xcrun --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers}
N=$PUBLIC/NVClean/src
B=$out/AnathemaGen9.kext; [ ! -e "$B" ] || { echo "$B exists" >&2; exit 1; }
O=$out/obj; mkdir -p "$B/Contents/MacOS" "$O/shim"
# g9_proof.h takes vsnprintf from <stdio.h>, which the kernel does not have
printf '#pragma once\n#include <stdarg.h>\n#include <sys/systm.h>\n' > "$O/shim/stdio.h"
F=(-target x86_64-apple-macos12 -mkernel -fno-builtin -nostdinc "-I$O/shim" "-I$SDK_HEADERS" -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -O2
   -Wall -Wno-unused-parameter -Wno-inconsistent-missing-override -Wno-deprecated-declarations
   "-ffile-prefix-map=$src=gen9" "-ffile-prefix-map=$PUBLIC=public")
[ ! -f "$SDK_HEADERS/i386/trap.h" ] || F+=(-include "$PUBLIC/NVClean/build/xnu_trap.h")
CXX=(-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -mllvm -disable-atexit-based-global-dtor-lowering)
# the shared client's class names, so that NVClean can be in the same kernel
R=(-DNVCleanGPU=AnathemaGen9GPU -DNVCleanGPUClient=AnathemaGen9GPUClient)
I=("-I$src" "-I$N" "-I$N/kext")
# the build the start note names (start_record.h): a new build gets its own tries with the chip
BID=$(cat "$src"/g9*.cpp "$src"/g9*.h "$src"/accel_g9.* "$src"/start_record.* "$here"/*.cpp "$here"/*.h "$here"/*.c "$N"/kext/gpu{client,sync,limit}.cpp |
	shasum -a 256 | cut -c1-16)
# the kernel stack is 16 KiB: no large frames
for f in "$src/g9" "$src/accel_g9" "$src/start_record" "$here/AnathemaGen9" "$here/irq_line" "$here/start_store" "$here/start_wire"; do
	clang++ "${F[@]}" "${CXX[@]}" "${R[@]}" "${I[@]}" "-DG9_BUILD_ID=\"$BID\"" -Wframe-larger-than=2048 -Werror=frame-larger-than= -c "$f.cpp" -o "$O/$(basename "$f").o"
done
for f in gpuclient gpusync gpulimit surffence; do
	clang++ "${F[@]}" "${CXX[@]}" "${R[@]}" -Wframe-larger-than=384 -Werror=frame-larger-than= -c "$N/kext/$f.cpp" -o "$O/$f.o"
done
for f in info kmod_glue; do clang "${F[@]}" -c "$here/$f.c" -o "$O/$f.o"; done
"$ANATHEMA_KEXTLD" -o "$B/Contents/MacOS/AnathemaGen9" "$O"/*.o
cp "$here/Info.plist" "$B/Contents/"
LEAK=$(strings -a "$B/Contents/MacOS/AnathemaGen9" | grep -E "$HOME|/Users/|/home/" | head -5 || true)
[ -z "$LEAK" ] || { echo "build paths in the binary:" >&2; echo "$LEAK" >&2; exit 1; }
echo "built $B"
