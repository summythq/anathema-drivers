#!/bin/sh
# kit-real/gen9-test.sh with a stand-in /proc, /sys and /dev (G9_ROOT) and stand-in programs first in PATH: every refusal and the
# good case. Plain sh, on macOS and Linux; with dash too where there is one.
# SPDX-License-Identifier: MIT
cd "$(dirname "$0")" || exit 1
script=$PWD/../kit-real/gen9-test.sh
t=$(mktemp -d "${TMPDIR:-/tmp}/g9kit.XXXXXX") || exit 1
trap 'chmod -R u+w "$t"; rm -rf "$t"' EXIT
fails=0
cases=0
addr=0000:00:02.0

mkdir "$t/bin"
fake() {		# name, body
	printf '#!/bin/sh\n%s\n' "$2" >"$t/bin/$1"
	chmod +x "$t/bin/$1"
}
fake id 'echo ${FAKE_UID:-0}'
fake uname 'case $1 in -s) echo ${FAKE_OS:-Linux} ;; -m) echo ${FAKE_MACHINE:-x86_64} ;; -r) echo 6.12.0-test ;; esac'
fake lspci 'echo "00:02.0 0300: ${FAKE_ID:-8086:3e92} (rev 00)"'
fake modprobe 'echo "modprobe $*" >>"$ACTIONS"'
fake udevadm 'd=$G9_ROOT/sys/bus/pci/devices/0000:00:02.0
[ -z "${FAKE_NOBIND:-}" ] && grep -q 0000:00:02.0 "$G9_ROOT/sys/bus/pci/drivers_probe" && ln -s "$G9_ROOT/sys/bus/pci/drivers/vfio-pci" "$d/driver"
exit 0'
fake systemd-run 'while case $1 in --*) true ;; *) false ;; esac; do shift; done; "$@"'
fake timeout 'shift 3; "$@"'
fake dmesg 'echo "[ 0.0] Kernel command line: intel_iommu=on modprobe.blacklist=i915 hostname=SECRET"
echo "[ 0.0] ACPI: DMAR 0x00000000 (v01 SECRET)"
echo "[ 0.1] DMAR: IOMMU enabled"
echo "[ 0.2] usb 1-1: SerialNumber: SECRET"
echo "[ 9.0] vfio-pci 0000:00:02.0: enabling device"'
fake sync 'exit 0'
fake systemctl 'echo "systemctl $*" >>"$ACTIONS"'
fake sleep '[ "$1" = 60 ] && [ -n "${FAKE_KEEP:-}" ] && for d in "$TMPDIR"/gen9.*; do touch "$d/keep"; done; exit 0'

fresh() {
	chmod -R u+w "$t" 2>/dev/null
	rm -rf "$t/root" "$t/kit" "$t/tmp" "$t/actions"
	root=$t/root
	dev=$root/sys/bus/pci/devices/$addr
	mkdir -p "$t/kit" "$t/tmp" "$root/proc" "$dev" "$root/sys/kernel/iommu_groups/0/devices" "$root/sys/bus/pci/drivers/vfio-pci" \
		"$root/sys/bus/pci/drivers/i915" "$root/sys/module/vfio/parameters" "$root/dev/vfio"
	echo "BOOT_IMAGE=/live/vmlinuz boot=live components quiet intel_iommu=on modprobe.blacklist=i915" >"$root/proc/cmdline"
	: >"$root/sys/bus/pci/drivers_probe"
	: >"$root/dev/vfio/0"
	ln -s "$root/sys/kernel/iommu_groups/0" "$dev/iommu_group"
	ln -s "$dev" "$root/sys/kernel/iommu_groups/0/devices/$addr"
	: >"$t/actions"
	cp "$script" "$t/kit/gen9-test.sh"
	cat >"$t/kit/gen9-vfio" <<'END'
#!/bin/sh
if [ "${1:-}" = --known ]; then
	[ -n "${FAKE_BROKEN:-}" ] && exit 126
	[ "$2" = 3e92 ] && echo "Coffee Lake GT2" && exit 0
	exit 1
fi
echo "ok      start"
echo "end     ran"
exit ${FAKE_RC:-0}
END
}

# runs the script with "Enter" typed; extra VAR=value words go into its environment
run() {
	out=$(echo | env PATH="$t/bin:$PATH" G9_ROOT="$root" TMPDIR="$t/tmp" ACTIONS="$t/actions" "$@" "$shell" "$t/kit/gen9-test.sh" 2>&1)
	status=$?
}
bad() {
	echo "FAIL  ($shell) $name: $1"
	echo "$out" | sed 's/^/      /'
	fails=$((fails + 1))
}
reports() { ls "$t/kit" | grep -c '^gen9-report-'; }

# refused NAME "words of the reason" [VAR=value...] : says why, and nothing was touched
refused() {
	name=$1
	words=$2
	shift 2
	cases=$((cases + 1))
	run "$@"
	[ "$status" != 0 ] || bad "ended with status 0"
	echo "$out" | grep -q "NOT RUN: .*$words" || bad "did not say '$words'"
	[ ! -s "$t/actions" ] || bad "did something: $(cat "$t/actions")"
	[ ! -s "$root/sys/bus/pci/drivers_probe" ] && [ ! -e "$dev/driver_override" ] || bad "touched the chip's binding"
	[ "$(reports)" = 0 ] || bad "left a report"
	[ -z "$(ls "$t/tmp")" ] || bad "left files in /tmp"
}

suite() {
	fresh; refused "not root" "start it as root" FAKE_UID=1000
	fresh; refused "not Linux" "needs Linux" FAKE_OS=Darwin
	fresh; refused "not x86-64" "64 bit Intel" FAKE_MACHINE=aarch64
	fresh; echo "intel_iommu=on modprobe.blacklist=i915" >"$root/proc/cmdline"; refused "not a live system" "not a Debian Live"
	fresh; echo "boot=live modprobe.blacklist=i915" >"$root/proc/cmdline"; refused "no intel_iommu" "boot words are missing"
	fresh; echo "boot=live intel_iommu=on" >"$root/proc/cmdline"; refused "no blacklist" "boot words are missing"
	fresh; echo "boot=live intel_iommu=on modprobe.blacklist=nouveau,i9150" >"$root/proc/cmdline"; refused "another blacklist" "boot words"
	fresh; rm "$t/kit/gen9-vfio"; refused "no program" "gen9-vfio is missing"
	fresh; rm -rf "$dev"; refused "no chip" "no graphics chip"
	fresh; refused "not Intel" "not Intel" FAKE_ID=10de:1c82
	fresh; refused "unknown chip" "does not know" FAKE_ID=8086:9a49
	fresh; refused "program does not run" "does not run on this system" FAKE_BROKEN=1
	fresh; rm "$dev/iommu_group"; refused "no IOMMU" "IOMMU is not active"
	fresh; echo Y >"$root/sys/module/vfio/parameters/enable_unsafe_noiommu_mode"; refused "no-IOMMU mode" "no-IOMMU"
	fresh; ln -s "$root/sys/bus/pci/drivers/i915" "$dev/driver"; refused "held by i915" "the driver 'i915'"
	fresh
	mkdir -p "$root/sys/bus/pci/devices/0000:00:02.1"
	ln -s "$root/sys/bus/pci/drivers/i915" "$root/sys/bus/pci/devices/0000:00:02.1/driver"
	ln -s "$root/sys/bus/pci/devices/0000:00:02.1" "$root/sys/kernel/iommu_groups/0/devices/0000:00:02.1"
	refused "group in use" "IOMMU group is in use"
	if [ "$(id -u)" != 0 ]; then
		fresh; chmod 555 "$t/kit"; refused "drive not writable" "can't write"
	fi

	fresh
	name="no keyboard"
	cases=$((cases + 1))
	out=$(env PATH="$t/bin:$PATH" G9_ROOT="$root" TMPDIR="$t/tmp" ACTIONS="$t/actions" "$shell" "$t/kit/gen9-test.sh" 2>&1 </dev/null)
	[ ! -s "$t/actions" ] && [ "$(reports)" = 0 ] || bad "went on without Enter"

	name="good"
	cases=$((cases + 1))
	fresh
	echo "boot=live intel_iommu=on modprobe.blacklist=nouveau,i915" >"$root/proc/cmdline"
	mkdir -p "$root/sys/bus/pci/devices/0000:00:02.1"		# in the group, but nobody uses it
	ln -s "$root/sys/bus/pci/devices/0000:00:02.1" "$root/sys/kernel/iommu_groups/0/devices/0000:00:02.1"
	run
	[ "$status" = 0 ] || bad "status $status"
	echo "$out" | grep -q "Test finished: PASSED" || bad "not PASSED"
	echo "$out" | grep -q "SCREEN MAY GO DARK" || bad "no warning about the screen"
	[ "$(cat "$dev/driver_override")" = vfio-pci ] || bad "no driver_override"
	grep -q "modprobe vfio-pci" "$t/actions" || bad "vfio-pci not loaded"
	grep -q "systemctl reboot" "$t/actions" || bad "no restart"
	[ "$(reports)" = 1 ] || bad "no report"
	r=$(cat "$t/kit"/gen9-report-3e92-*)
	for w in "kernel: 6.12.0-test" "8086:3e92" "ok      start" "program ended with status 0" "DMAR: IOMMU enabled" "0000:00:02.0: enabling" "end of report"; do
		echo "$r" | grep -q "$w" || bad "report lacks '$w'"
	done
	echo "$r" | grep -q -e SECRET -e "$t" && bad "report holds personal things"

	name="kept from restarting"
	cases=$((cases + 1))
	fresh
	run FAKE_KEEP=1
	grep -q "systemctl reboot" "$t/actions" && bad "restarted all the same"
	[ "$(reports)" = 1 ] || bad "no report"

	name="program fails"
	cases=$((cases + 1))
	fresh
	run FAKE_RC=1
	echo "$out" | grep -q "Test finished: FAILED" || bad "not FAILED"
	grep -q "systemctl reboot" "$t/actions" || bad "no restart"

	name="vfio-pci does not take the chip"
	cases=$((cases + 1))
	fresh
	run FAKE_NOBIND=1
	echo "$out" | grep -q "Test finished: FAILED" || bad "not FAILED"
	grep -q "did not take the chip" "$t/kit"/gen9-report-* || bad "report does not say why"
	grep -q "ok      start" "$t/kit"/gen9-report-* && bad "ran the program all the same"
}

shells=sh
command -v dash >/dev/null 2>&1 && shells="sh dash"
for shell in $shells; do suite; done
if [ "$fails" = 0 ]; then echo "ok  kit script: $cases cases ($shells)"; else echo "FAIL  kit script: $fails failures in $cases cases"; fi
[ "$fails" = 0 ]
