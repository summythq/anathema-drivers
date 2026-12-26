#!/bin/sh
# Runs the Gen9 graphics test on this PC: sudo sh gen9-test.sh   (README.txt says how to get there)
# It checks everything first, hands the graphics chip to Linux's vfio-pci, runs gen9-vfio beside it, writes a report next to itself and
# restarts the PC. It writes nothing outside its own folder and /tmp, and never opens or mounts the PC's drives.
# gen9-vfio is built from src/ on Linux x86-64:  g++ -std=c++17 -O2 -static g9_vfio.cpp g9.cpp -o kit-real/gen9-vfio
# SPDX-License-Identifier: MIT
set -u
set -f					# words from the system are never file patterns
R=${G9_ROOT:-}				# tests only: a stand-in for /proc, /sys and /dev
ADDR=0000:00:02.0
DEV=$R/sys/bus/pci/devices/$ADDR

holder() {				# the driver of the PCI device in folder $1, nothing if it has none
	[ -e "$1/driver" ] || [ -L "$1/driver" ] || return 0
	basename "$(readlink "$1/driver")"
}
kernel_lines() {
	dmesg | grep -i -E 'DMAR|vfio|0000:00:02\.0|i915' | grep -v -i -E 'ACPI:|command line' | tail -n 100
}

# ---- the part that does the work. It runs apart from the terminal: the screen, and with it the desktop, may go away
if [ "${1:-}" = --worker ]; then
	work=$2
	report=$3
	trap '' HUP INT
	exec >>"$report" 2>&1
	echo "Anathema Gen9 graphics test"
	echo "kernel: $(uname -r)"
	echo "chip: $(lspci -n -s 00:02.0)"
	echo "lockdown (Secure Boot): $(cat "$R/sys/kernel/security/lockdown" 2>/dev/null)"
	echo "---- kernel lines before the test"
	kernel_lines
	echo "---- giving the chip to vfio-pci"
	sync
	modprobe vfio-pci || echo "modprobe vfio-pci failed"
	echo vfio-pci >"$DEV/driver_override"
	echo "$ADDR" >"$R/sys/bus/pci/drivers_probe"
	udevadm settle --timeout=10
	sleep 1
	result=FAILED
	group=$(basename "$(readlink "$DEV/iommu_group")")
	if [ "$(holder "$DEV")" != vfio-pci ]; then
		echo "FAILED  vfio-pci did not take the chip"
	elif [ ! -e "$R/dev/vfio/$group" ]; then
		echo "FAILED  there is no /dev/vfio/$group"
	else
		echo "---- program"
		sync
		timeout -s KILL 90 "$work/gen9-vfio"	# it has its own watchdog at 60 s
		rc=$?
		echo "program ended with status $rc"
		[ "$rc" = 0 ] && result=PASSED
		[ "$rc" = 2 ] && result="NOT RUN, the program found something it doesn't expect (the report says what)"
	fi
	echo "---- kernel lines after the test"
	kernel_lines
	echo "---- end of report"
	sync
	echo "$result" >"$work/done"
	sleep 60
	[ -f "$work/keep" ] && exit 0
	sync
	systemctl reboot
	exit 0
fi

# ---- checks: nothing is changed until all have passed
work=
no() {
	echo
	echo "NOT RUN: $*"
	echo "Nothing on this PC was changed."
	[ -n "$work" ] && rm -rf "$work"
	exit 1
}
here=$(cd "$(dirname "$0")" && pwd) || exit 1

[ "$(id -u)" = 0 ] || no "start it as root:  sudo sh gen9-test.sh"
[ "$(uname -s)" = Linux ] || no "this needs Linux"
[ "$(uname -m)" = x86_64 ] || no "this needs a 64 bit Intel PC"
cmdline=$(cat "$R/proc/cmdline") || no "/proc/cmdline can't be read"
live=
iommu=
blacklist=
for a in $cmdline; do
	case $a in
	boot=live) live=1 ;;
	intel_iommu=on) iommu=1 ;;
	modprobe.blacklist=*) case ",${a#*=}," in *,i915,*) blacklist=1 ;; esac ;;
	esac
done
[ -n "$live" ] || no "this is not a Debian Live system started from a USB drive"
[ -n "$iommu" ] && [ -n "$blacklist" ] ||
	no "the two boot words are missing. Restart and add  intel_iommu=on modprobe.blacklist=i915  (README.txt, step 3)"
for t in lspci modprobe udevadm systemd-run timeout dmesg; do
	command -v "$t" >/dev/null 2>&1 || no "the program '$t' is missing on this system"
done
[ -f "$here/gen9-vfio" ] || no "gen9-vfio is missing next to this script"
[ -e "$DEV" ] || no "no graphics chip at 00:02.0: the processor has none, or it is turned off. If this PC has Windows with BitLocker, have the recovery key ready first. The BIOS setting for the built-in graphics turns it on"
ids=$(lspci -n -s 00:02.0 | sed -n 's/.* \([0-9a-f]\{4\}\):\([0-9a-f]\{4\}\).*/\1 \2/p')
vendor=${ids% *}
chip=${ids#* }
[ "$vendor" = 8086 ] || no "the graphics chip at 00:02.0 is not Intel's"
work=$(mktemp -d "${TMPDIR:-/tmp}/gen9.XXXXXX") || no "no folder in /tmp"
# the drive may be mounted so that nothing on it can be executed: the program runs from /tmp
cp "$here/gen9-vfio" "$here/gen9-test.sh" "$work/" && chmod 700 "$work/gen9-vfio" || no "can't copy the program to /tmp"
name=$("$work/gen9-vfio" --known "$chip")
rc=$?
[ "$rc" = 1 ] && no "the driver does not know the chip 8086:$chip"
[ "$rc" = 0 ] || no "gen9-vfio does not run on this system (status $rc)"
[ -e "$DEV/iommu_group" ] || no "the IOMMU is not active. If this PC has Windows with BitLocker, have the recovery key ready first. Turn on VT-d in the BIOS (README.txt, step 2)"
[ "$(cat "$R/sys/module/vfio/parameters/enable_unsafe_noiommu_mode" 2>/dev/null)" != Y ] ||
	no "vfio is in its unsafe no-IOMMU mode. Restart the PC"
d=$(holder "$DEV")
[ -z "$d" ] || [ "$d" = vfio-pci ] || no "the driver '$d' is using the graphics chip. Restart and add the two boot words"
set +f
for o in "$DEV"/iommu_group/devices/*; do
	[ "${o##*/}" = "$ADDR" ] && continue
	d=$(holder "$o")
	[ -z "$d" ] || [ "$d" = vfio-pci ] || no "a device that shares the chip's IOMMU group is in use (driver '$d')"
done
set -f
report="$here/gen9-report-$chip-$(date +%Y%m%d-%H%M%S).txt"
# in a subshell: in some shells a failed redirection of ":" ends the script at once
(: >"$report") 2>/dev/null || no "can't write next to this script (is the drive write protected?)"

echo
echo "All checks passed. Chip: $name (8086:$chip)."
echo
echo "THE SCREEN MAY GO DARK OR FREEZE DURING THE TEST. That is expected."
echo "Leave the PC alone and leave the USB drives in. It restarts by itself after about 3 minutes."
echo "Only if it has not restarted after 5 minutes: hold the power button until it turns off."
echo "Save and close anything you have open on this live system first."
echo
trap 'rm -f "$report"; no "stopped before the test"' INT
echo "Press Enter to start the test, or Ctrl+C to stop here."
read -r _ || { rm -f "$report"; no "no keyboard input"; }

trap 'touch "$work/keep"; echo; echo "The PC will NOT restart by itself. Wait a minute before doing anything."; exit 0' INT
systemd-run --quiet --collect --unit="gen9-test-$$" sh "$work/gen9-test.sh" --worker "$work" "$report" ||
	no "the test could not be started"
echo "Testing..."
n=0
while [ ! -f "$work/done" ] && [ "$n" -lt 180 ]; do
	sleep 1
	n=$((n + 1))
done
if [ ! -f "$work/done" ]; then
	echo "The test has not finished. Hold the power button to turn the PC off."
	echo "Then send the file ${report##*/} from the USB drive."
	exit 1
fi
echo "Test finished: $(cat "$work/done")"
echo "Send back this file from the USB drive: ${report##*/}"
echo
echo "The PC restarts in 60 seconds. Press Ctrl+C to keep it running."
n=0
while [ "$n" -lt 70 ]; do
	sleep 1
	n=$((n + 1))
done
