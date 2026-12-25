#!/bin/sh
# host test of ../kit-real/gen9-test.sh: the system is a folder, its commands are stand-ins
cd "$(dirname "$0")" || exit 1; t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; f=0; T=$t; export T
G=0000:00:02.0; mkdir -p "$t/bin" "$t/kit" "$t/run" "$t/proc" "$t/sys/bus/pci/devices/$G" "$t/sys/bus/pci/drivers"; cp ../kit-real/gen9-test.sh "$t/kit/"
stub() { { echo '#!/bin/sh'; cat; } >"$1"; chmod +x "$1"; }
stub "$t/bin/id" <<'X'
echo 0
X
stub "$t/bin/findmnt" <<'X'
echo /dev/sdx1
X
stub "$t/bin/lsblk" <<'X'
printf '\n%s\n' "$BUS"
X
stub "$t/bin/dmesg" <<'X'
echo '[1.0] DMAR: IOMMU enabled'; echo '[2.0] usb 1-1: SerialNumber: GEHEIM123'; echo '[3.0] vfio-pci 0000:00:02.0: reset'
X
stub "$t/bin/timeout" <<'X'
shift 3; exec "$@"
X
stub "$t/bin/systemctl" <<'X'
echo "systemctl $*" >>$T/did
X
for c in modprobe sleep sync reboot; do stub "$t/bin/$c" </dev/null; done
stub "$t/kit/g9_vfio" <<'X'
[ "${2:-}" = run ] || { echo "$1: 8086:5917 revision 07, $CHIP"; [ "$CHIP" = known ] || echo "g9_vfio: hands off"; [ "$VTD" = on ] || { echo "g9_vfio: no IOMMU: switch VT-d on"; }; exit 0; }
[ "$(cat "$T/sys/bus/pci/devices/$1/driver_override")" = vfio-pci ] || { echo "not handed over"; exit 2; }
echo "round 1 of $3"; echo "ALL OF IT HOLDS: 9 checks, 0 failed"; echo ran >>$T/did
X
run() { rm -f "$t/did" "$t/kit"/gen9-result*; echo | PATH="$t/bin:$PATH" ROOT=$t RUN=$t/run sh "$t/kit/gen9-test.sh" >"$t/out" 2>&1; }
ok() { if "$@"; then echo "ok   $what"; else echo "FAIL $what"; cat "$t/out"; f=1; fi; }
says() { grep -qF -- "$1" "$t/out"; }; idle() { [ ! -e "$t/did" ] && [ -z "$(ls "$t/kit" | grep result)" ]; }
export BUS=usb CHIP=known VTD=on; good='BOOT_IMAGE=/live/vmlinuz quiet intel_iommu=on modprobe.blacklist=i915'
echo "BOOT_IMAGE=/live/vmlinuz quiet" >"$t/proc/cmdline"; what="without the extra words"; run; ok says "Linux was started without the extra words"; what="nothing done"; ok idle
echo "$good" >"$t/proc/cmdline"
BUS=nvme; what="a folder on the inner drive is refused"; run; ok says "isn't on a USB drive"; what="nothing done"; ok idle; BUS=usb
CHIP=unknown; what="another chip"; run; ok says "isn't a chip the test is for"; what="nothing done"; ok idle; CHIP=known
VTD=off; what="VT-d off"; run; ok says "VT-d is off"; what="nothing done"; ok idle; VTD=on
mkdir -p "$t/sys/bus/pci/drivers/i915/$G"; what="i915 has the chip"; run; ok says "graphics driver has the chip"; what="nothing done"; ok idle; rm -r "$t/sys/bus/pci/drivers/i915"
run; r=$(ls "$t/kit"/gen9-result* 2>/dev/null); what="the result is saved"; ok grep -q "ALL OF IT HOLDS" "$r"; what="which chip"; ok grep -q "8086:5917" "$r"; what="and its end"; ok grep -q "the program ended with 0" "$r"
what="Linux's lines about the chip, no others"; ok grep -q "vfio-pci 0000" "$r"; ok [ "$(grep -c GEHEIM "$r")" = 0 ]; what="it restarts"; ok grep -qx "systemctl reboot" "$t/did"
[ $f = 0 ] && echo "test_kit_real: ok"; exit $f
