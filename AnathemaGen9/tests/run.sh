#!/bin/bash
# host tests of the portable core on the simulated chip, side by side; OUT = where the program goes
set -e
cd "$(dirname "$0")"; B=${OUT:-$(mktemp -d)}
${CXX:-c++} -std=gnu++17 -g -O2 -Wall -Wextra -fsanitize=address,undefined g9_test.cpp ../g9.cpp -o "$B/g9_test"
${CXX:-c++} -std=gnu++17 -g -O2 -Wall -Wextra -Wno-unused-function -fsanitize=address,undefined kext_test.cpp ../g9.cpp -o "$B/kext_test"
"$B/kext_test" > "$B/kext.log" 2>&1 || { grep -v violation "$B/kext.log" | tail -20; exit 1; }
tail -1 "$B/kext.log"
sh test_kit_real.sh > "$B/kit.log" 2>&1 || { cat "$B/kit.log"; exit 1; }; tail -1 "$B/kit.log"
# the program for a real chip: at least it builds
[ ! -f /usr/include/linux/vfio.h ] || ${CXX:-c++} -std=gnu++17 -O2 -Wall -Wextra g9_vfio.cpp ../g9.cpp -o "$B/g9_vfio"
[ $# -gt 0 ] || set -- $("$B/g9_test" list)
printf '%s\n' "$@" | xargs -P 4 -I{} sh -c 's=$(date +%s); "$1/g9_test" "$2" > "$1/$2.log" 2>&1; r=$?; sort "$1/$2.log" | uniq -c | sort -rn | head -12; echo "       $(($(date +%s) - s)) s"; exit $r' _ "$B" {}
