#!/bin/sh
# Makes one USB image that starts Debian Live and offers the Gen9 test: make-image.sh debian-live-*-standard.iso out.img
# Linux, no root. The image has one FAT32 partition (MBR), so that the report can be read on any PC. Debian's installer isn't on it.
# The ISO has to be checked against Debian's signed list first. Needs xorriso, mtools, sfdisk, dosfstools, and gen9-vfio next to this script.
# SPDX-License-Identifier: MIT
set -eu
iso=$1; out=$2; here=$(cd "$(dirname "$0")" && pwd)
[ -x "$here/gen9-vfio" ] || { echo "build gen9-vfio first (see gen9-test.sh)"; exit 1; }
case $out in /*) ;; *) out=$PWD/$out ;; esac
[ ! -e "$out" ] || { echo "$out exists"; exit 1; }
t=$(mktemp -d "${TMPDIR:-/tmp}/gen9img.XXXXXX"); trap 'chmod -R u+w "$t"; rm -rf "$t"' EXIT
mkdir "$t/r"
xorriso -osirrox on -indev "$iso" -extract /live "$t/r/live" -extract /boot/grub "$t/r/boot/grub" -extract /.disk "$t/r/.disk" 2>/dev/null
chmod -R u+w "$t/r"
mcopy -s -i "$t/r/boot/grub/efi.img" ::/ "$t/efi" 2>/dev/null || { mkdir -p "$t/efi"; mcopy -s -i "$t/r/boot/grub/efi.img" '::*' "$t/efi/"; }
cp -R "$t"/efi/* "$t/r/"; rm "$t/r/boot/grub/efi.img"
kernel=$(cd "$t/r/live" && ls vmlinuz-* | head -1); initrd=$(cd "$t/r/live" && ls initrd.img-* | head -1)
rm -f "$t/r/live/vmlinuz" "$t/r/live/initrd.img"
label=ANXGEN9
cat > "$t/r/boot/grub/grub.cfg" <<G
# waits for a key: a PC that starts from this drive again doesn't run the test again by itself
set timeout=-1
set default=0
if loadfont \$prefix/unicode.pf2; then insmod all_video; insmod gfxterm; terminal_output gfxterm; fi
set menu_color_highlight=black/white
menuentry "Anathema graphics test: press Enter to begin" {
	echo "Starting. This takes about a minute."
	linux /live/$kernel boot=live components quiet noeject live-media=/dev/disk/by-label/$label live-config.hooks=file:///run/live/medium/live/config-hooks/gen9 intel_iommu=on modprobe.blacklist=i915
	initrd /live/$initrd
}
menuentry "Restart the PC (nothing is changed)" { reboot }
menuentry "BIOS settings" { fwsetup }
G
mkdir -p "$t/r/live/config-hooks" "$t/r/gen9"
cat > "$t/r/live/config-hooks/gen9" <<'H'
#!/bin/sh
# the test instead of a login on the first screen
cat > /etc/systemd/system/gen9-start.service <<'U'
[Unit]
After=multi-user.target
Conflicts=getty@tty1.service
[Service]
ExecStart=/bin/sh /run/live/medium/gen9/start.sh
StandardInput=tty-force
StandardOutput=tty
StandardError=tty
TTYPath=/dev/tty1
TTYReset=yes
U
ln -sf /dev/null /etc/systemd/system/getty@tty1.service
systemctl daemon-reload				# systemd has read its units before live-config runs this
systemctl --no-block start gen9-start.service
H
cat > "$t/r/gen9/start.sh" <<'H'
#!/bin/sh
# on the first screen, as root: makes this drive writable for the report and runs the test
trap : INT				# Ctrl+C ends the test's script, not this one: it still offers the restart
dmesg -n 1
printf '\033c'
echo "ANATHEMA GRAPHICS TEST"
echo
cd /run/live/medium/gen9 && mount -o remount,rw /run/live/medium || echo "This drive can't be written to."
sh gen9-test.sh
sync
echo
echo "Press Enter to restart the PC."
read -r _
systemctl reboot
H
cp "$here/gen9-test.sh" "$here/gen9-vfio" "$t/r/gen9/"
[ ! -f "$here/STEPS.txt" ] || cp "$here/STEPS.txt" "$t/r/READ ME FIRST.txt"
mb=$(( $(du -sm "$t/r" | cut -f1) + 200 ))
truncate -s "$((mb + 1))M" "$out"
echo "2048,,0x0c,*" | sfdisk -q "$out"
mkfs.vfat -F 32 -n $label --offset 2048 "$out" $((mb * 1024)) >/dev/null
(cd "$t/r" && mcopy -s -i "$out@@1M" .disk * ::)
mdir -i "$out@@1M" ::/gen9
sha256sum "$out"
