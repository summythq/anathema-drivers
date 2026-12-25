#!/bin/sh
# Runs g9's proofs on the graphics chip of this PC, from a Linux that was started from a USB drive:
#   sudo sh gen9-test.sh
# The screen can go dark while it runs, so everything is asked before, every line is saved as it comes, and the PC restarts by itself.
# It writes only into its own folder, which has to be on a USB drive, and opens no other drive.
set -u
here=$(cd "$(dirname "$0")" && pwd); R=${ROOT:-}; gpu=0000:00:02.0; sys=$R/sys/bus/pci
die() { echo; echo "gen9-test: $*"; echo "Nothing was started."; exit 1; }
[ "$(id -u)" = 0 ] || die "start it with sudo"
[ -f "$here/g9_vfio" ] || die "the program g9_vfio isn't in this folder"
# where this folder lies: only USB. findmnt names the partition, lsblk the way it is connected
part=$(findmnt -no SOURCE -T "$here"); [ "$(lsblk -srno TRAN "$part" 2>/dev/null | grep -c usb)" -gt 0 ] || die "this folder isn't on a USB drive ($part). Copy it to one and start it from there"
grep -qw 'intel_iommu=on' "$R/proc/cmdline" && grep -qE 'modprobe.blacklist=([^ ]*,)?i915' "$R/proc/cmdline" ||
    die "Linux was started without the extra words. Restart, and add them as the page says: intel_iommu=on modprobe.blacklist=i915"
[ ! -e "$sys/drivers/i915/$gpu" ] || die "Linux's own graphics driver has the chip. Restart with the extra words, as the page says"
cp "$here/g9_vfio" "${RUN:-/run}/g9_vfio" && chmod 755 "${RUN:-/run}/g9_vfio" || die "no room to start the program"    # a FAT drive has no "may be started"
p=${RUN:-/run}/g9_vfio
look=$("$p" $gpu 2>&1); echo "$look"
case $look in *"hands off"*|*"isn't Intel"*) die "this isn't a chip the test is for. Please send us the line above";; *"no IOMMU"*) die "VT-d is off. Switch it on in the BIOS (Security, Virtualization), then try again";; esac
out=$here/gen9-result-$(date +%H%M%S).txt; : >"$out" || die "this USB drive can't be written to"
echo
echo "Ready. The screen can go dark now. That is normal."
echo "The laptop restarts by itself, after three minutes at the latest."
echo "If it hasn't after FIVE minutes, hold the power button until it is off."
printf 'Close everything else, then press Return (or Ctrl-C to leave it): '; read -r _ || exit 1
keep() { while IFS= read -r l; do printf '%s\n' "$l" >>"$out"; sync "$out" 2>/dev/null || sync; printf '%s\n' "$l"; done; }
{
    echo "Gen9 test, $(date -u '+%Y-%m-%d %H:%M UTC'), Linux $(uname -r)"; echo "$look"
    modprobe vfio-pci 2>&1
    echo vfio-pci >"$sys/devices/$gpu/driver_override" && echo $gpu >"$sys/drivers_probe" || echo "the chip couldn't be handed over"
    timeout -s KILL 150 "$p" $gpu run 3 2>&1; r=$?; echo "the program ended with $r"
    # only the lines about the chip: names, serial numbers and other devices stay out
    echo "== Linux about it"; dmesg | grep -E 'DMAR|vfio|0000:00:02\.0' | tail -60
    echo "== end"
} | keep
sync
[ -n "${NO_RESTART:-}" ] && exit 0
sleep 3; systemctl reboot || reboot -f
