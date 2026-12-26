#!/bin/bash
# Build the GPLv2 core AirPort_RTW89.kext for the m27 kext collection, x86_64.
#
# AirPort_RTW89 (https://github.com/FranciumOS-org/Airport_RTW89) ports Linux's rtw89
# driver (Realtek RTL8851B/8852A/8852B/8852BTE/8852C/8922A/8922D PCIe Wi-Fi cards,
# including this PC's RTL8852BE-VT 10ec:b520) to macOS. Nothing third party is
# committed here: the source is fetched at a pinned commit and patched with the files
# beside this script. Only the core kext is built, not the IO80211 front, the Lilu
# bridge or BroadTek: it presents a plain Ethernet interface (see NOTICE.md), and
# can join a network from the rtw89_ssid= / rtw89_psk= boot-args.
#
# usage: build.sh OUTDIR     -> OUTDIR/AirPort_RTW89.kext
# env:
#   RTW89_SRC      a pristine checkout of the pinned upstream tree to use instead of cloning
#   RTW89_FW_DIR   directory with Realtek's rtw89 firmware blobs + LICENCE.rtlwifi_firmware.txt
#                  + SHA256SUMS (default: $WORK/fw/rtw89 from the pipeline; else fetched here)
#   RTL_FW_DIR     alias of RTW89_FW_DIR
#   KEXTLD         anathema-kextld (Linux; default: repo target/release, tools/cargo-target/release, PATH)
#   CC / CXX / SDK / JOBS  override the compiler, SDK view and parallelism
# A Linux build needs clang (clang-18 or any recent LLVM) and anathema-kextld; it uses
# the MacKernelSDK headers vendored in the upstream tree, so no Apple SDK is required.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../../.." && pwd)
[ $# -eq 1 ] || { echo "usage: $0 OUTDIR" >&2; exit 1; }
out=$(mkdir -p "$1" && cd "$1" && pwd)
commit=4e0b29276df9304ff9298647aeef5eb1e8b0518e
fw_commit=d947e4e8e314e9254a1242dc1a5d9cede2cce33d
fw_base=https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
fw_names="rtw8851b_fw-1.bin rtw8852a_fw-1.bin rtw8852b_fw-2.bin rtw8852bt_fw.bin rtw8852c_fw-2.bin rtw8922a_fw-4.bin rtw8922d_fw.bin rtw8922ds_fw.bin"
jobs=${JOBS:-$(nproc 2>/dev/null || echo 4)}
die() { echo "thirdparty-wifi: $*" >&2; exit 1; }

verify_fw() {
  local d=$1 f
  [ -f "$d/SHA256SUMS" ] || die "$d/SHA256SUMS is missing"
  for f in $fw_names LICENCE.rtlwifi_firmware.txt; do
    [ -f "$d/$f" ] || die "$d/$f is missing (run drivers/wifi/fetch_firmware_rtw89.py $d)"
  done
  if command -v sha256sum >/dev/null; then (cd "$d" && sha256sum -c SHA256SUMS >/dev/null)
  else (cd "$d" && shasum -a 256 -c SHA256SUMS >/dev/null); fi || die "$d/SHA256SUMS does not match the Realtek firmware files"
}

# ---- upstream source (pinned; cached under OUTDIR/.src/upstream) ----
cache=$out/.src/upstream
if [ -n "${RTW89_SRC:-}" ]; then
  [ -f "$RTW89_SRC/Makefile" ] && [ -d "$RTW89_SRC/third_party/MacKernelSDK/Headers" ] ||
    die "RTW89_SRC=$RTW89_SRC is not an Airport_RTW89 checkout"
  src=$RTW89_SRC
else
  if [ ! -d "$cache/.git" ]; then
    mkdir -p "$(dirname "$cache")"
    git clone -q https://github.com/FranciumOS-org/Airport_RTW89.git "$cache" || die "could not clone Airport_RTW89"
  fi
  git -C "$cache" checkout -q -f "$commit" || die "Airport_RTW89 commit $commit is not in $cache"
  git -C "$cache" clean -qfdx
  src=$cache
fi

W=$out/.src/Airport_RTW89
rm -rf "$W"; mkdir -p "$W"
cp -a "$src/." "$W/"
rm -rf "$W/.git" "$W/build"

# ---- patches: the kernel-libc assert wrapper and the boot-arg auto-join ----
(
  cd "$W" &&
  git apply "$here/hostap-assert.patch" &&
  git apply "$here/AirPortRTW89-autojoin.patch"
) || die "patches did not apply (RTW89_SRC must be the pristine pinned tree)"

# ---- Realtek firmware (pinned linux-firmware; never committed) ----
mkdir -p "$W/firmware"
fw_in=${RTW89_FW_DIR:-${RTL_FW_DIR:-}}
if [ -n "$fw_in" ]; then
  verify_fw "$fw_in"
  cp "$fw_in"/*.bin "$fw_in/LICENCE.rtlwifi_firmware.txt" "$W/firmware/"
  cp "$fw_in/SHA256SUMS" "$W/firmware/SHA256SUMS"
else
  [ -f "$W/firmware/SHA256SUMS" ] || die "no firmware SHA256SUMS in the upstream tree"
  for f in $fw_names; do
    [ -f "$W/firmware/$f" ] || curl -fsSL -m 300 -o "$W/firmware/$f" "$fw_base/rtw89/$f?id=$fw_commit" ||
      die "could not fetch $f (set RTW89_FW_DIR to a local firmware directory)"
  done
  [ -f "$W/firmware/LICENCE.rtlwifi_firmware.txt" ] ||
    curl -fsSL -m 60 -o "$W/firmware/LICENCE.rtlwifi_firmware.txt" \
      "$fw_base/LICENSES/LICENCE.rtlwifi_firmware.txt?id=$fw_commit" || die "could not fetch the Realtek firmware licence"
fi
verify_fw "$W/firmware"

# ---- toolchain ----
os=$(uname -s)
if [ "$os" = Darwin ]; then
  if [ -z "${CC:-}" ]; then CC="xcrun clang"; fi
  if [ -z "${CXX:-}" ]; then CXX="xcrun clang++"; fi
  arch_flag="-arch x86_64"
  minos_flag="-mmacosx-version-min=13.0"
  cxx_dtor=""
  if [ -z "${SDK:-}" ] && command -v xcrun >/dev/null; then SDK=$(xcrun --show-sdk-path 2>/dev/null || true); fi
else
  if [ -z "${CC:-}" ]; then
    for c in clang clang-18 clang-17 clang-16; do
      command -v "$c" >/dev/null && { CC=$c; break; }
    done
  fi
  [ -n "${CC:-}" ] || die "no clang found (set CC=clang-18)"
  if [ -z "${CXX:-}" ]; then
    cc_dir=$(dirname "$(command -v "$CC")"); cc_base=$(basename "$CC")
    cxx_base=${cc_base/clang/clang++}
    if command -v "$cc_dir/$cxx_base" >/dev/null 2>&1; then CXX="$cc_dir/$cxx_base"
    elif command -v "$cxx_base" >/dev/null 2>&1; then CXX=$cxx_base
    else die "no matching clang++ for $CC"; fi
  fi
  arch_flag="-target x86_64-apple-macos"
  minos_flag="-mmacosx-version-min=13.0"
  # upstream LLVM lowers static destructors to __cxa_atexit, which the kernel does not export
  case " $CXX " in *disable-atexit-based-global-dtor-lowering*) cxx_dtor="";; *) cxx_dtor="-mllvm -disable-atexit-based-global-dtor-lowering";; esac
fi
if [ -z "${SDK:-}" ]; then
  # a minimal SDK view: everything the build needs is the upstream MacKernelSDK's Kernel.framework headers
  SDK=$out/.sdk/MacOSX.sdk
  rm -rf "$out/.sdk"
  mkdir -p "$SDK/System/Library/Frameworks/Kernel.framework"
  ln -s "$W/third_party/MacKernelSDK/Headers" "$SDK/System/Library/Frameworks/Kernel.framework/Headers"
fi
[ -d "$SDK/System/Library/Frameworks/Kernel.framework/Headers/IOKit" ] ||
  die "no Kernel.framework headers under SDK=$SDK"
CC_CMD=$CC
CXX_CMD="$CXX${cxx_dtor:+ $cxx_dtor}"

# ---- compile: all rtw89/compat objects, then the IOKit glue objects ----
log=$out/build.log
: >"$log"
make_vars=(CC="$CC_CMD" CXX="$CXX_CMD" ARCH="$arch_flag" MINOS="$minos_flag" SDK="$SDK" MKSDK="$W/third_party/MacKernelSDK" PROJ_ROOT=.)
echo "thirdparty-wifi: compiling AirPort_RTW89 ($os, $jobs jobs)" >>"$log"
make -C "$W" -j"$jobs" "${make_vars[@]}" compile >>"$log" 2>&1 ||
  { tail -40 "$log" >&2; die "compile failed (log: $log)"; }
make -C "$W" -j"$jobs" "${make_vars[@]}" \
  build/kext/AirPortRTW89.o build/kext/AirPortRTW89Native.o \
  build/kext/rtw89_logring.o build/kext/kmod_info.o >>"$log" 2>&1 ||
  { tail -40 "$log" >&2; die "kext compile failed (log: $log)"; }

# anathema-kextld does not link MacKernelSDK's libkmod, whose c_start/c_stop define the _start/_stop that
# kmod_info.c declares: our own glue does that job instead (as thirdparty-net's build does). On a Mac the
# real -lkmod provides them, so the glue is Linux-only.
if [ "$os" != Darwin ]; then
  "$CC" $arch_flag $minos_flag -isysroot "$SDK" -nostdinc -mkernel -fapple-kext -fno-builtin -fno-common \
    -fno-stack-protector -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -D__PRIVATE_SPI__ -O2 -w \
    -I"$W/third_party/MacKernelSDK/Headers" -c "$here/kmod_glue.c" -o "$W/build/kext/kmod_glue.o" >>"$log" 2>&1 ||
    { tail -40 "$log" >&2; die "kmod glue compile failed (log: $log)"; }
fi

mapfile -t objs < <(find "$W/build/compat" "$W/build/compat_rtw89" "$W/build/fw" "$W/build/kext" \
  "$W/build/rtw89" "$W/build/sae" -name '*.o' | sort)
[ ${#objs[@]} -gt 0 ] || die "no objects were built"

# ---- link ----
kextdir=$out/AirPort_RTW89.kext
rm -rf "$kextdir"; mkdir -p "$kextdir/Contents/MacOS" "$kextdir/Contents/Resources"
bin=$kextdir/Contents/MacOS/AirPort_RTW89
if [ "$os" = Darwin ] && [ -z "${KEXTLD:-}" ]; then
  "$CXX" $arch_flag $minos_flag -isysroot "$SDK" -nostdlib -Xlinker -kext \
    -L"$W/third_party/MacKernelSDK/Library/x86_64" "${objs[@]}" -lkmod -lcc_kext -o "$bin" >>"$log" 2>&1 ||
    { tail -40 "$log" >&2; die "link failed (log: $log)"; }
else
  if [ -z "${KEXTLD:-}" ]; then
    for c in "$repo/target/release/anathema-kextld" "$repo/tools/cargo-target/release/anathema-kextld" "$(command -v anathema-kextld || true)"; do
      [ -n "$c" ] && [ -x "$c" ] && { KEXTLD=$c; break; }
    done
  fi
  [ -n "${KEXTLD:-}" ] && [ -x "$KEXTLD" ] ||
    die "no anathema-kextld: set KEXTLD or build it with (cd $repo && cargo build --release -p anathema-kc --bin anathema-kextld)"
  "$KEXTLD" -o "$bin" "${objs[@]}" >>"$log" 2>&1 || { tail -20 "$log" >&2; die "link failed (log: $log)"; }
fi
[ "$(head -c4 "$bin" | od -An -tx1 | tr -d ' \n')" = cffaedfe ] || die "linked binary is not an x86_64 Mach-O"

# ---- bundle: core kext only (no IO80211 front plugin, no Lilu bridge, no BroadTek) ----
cp "$W/src/kext/Info.plist" "$kextdir/Contents/Info.plist"
python3 -I - "$kextdir/Contents/Info.plist" <<'PY'
import plistlib, sys
with open(sys.argv[1], "rb") as f:
    d = plistlib.load(f)
assert d["CFBundleIdentifier"] == "com.rtw89.driver", d.get("CFBundleIdentifier")
assert d["CFBundleExecutable"] == "AirPort_RTW89"
match = d["IOKitPersonalities"]["RTW89"]["IOPCIMatch"]
assert "0xb52010ec" in match.split(), match  # RTL8852BTE (this PC: 10ec:b520)
PY
R=$kextdir/Contents/Resources
cp "$W/LICENSE" "$R/LICENSE"
cp "$W/CREDITS.md" "$W/CREDITS-RTLAirLink.md" "$W/firmware/LICENCE.rtlwifi_firmware.txt" "$R/"
cp "$W/third_party/hostap/COPYING" "$R/LICENSE-hostap"
cp "$W/third_party/mbedtls/LICENSE" "$R/LICENSE-mbedtls"
cp "$W/third_party/MacKernelSDK/LICENSE.txt" "$R/LICENSE-MacKernelSDK"
cp "$here/NOTICE.md" "$R/NOTICE-anathema.md"
{
  echo "AirPort_RTW89 core kext"
  echo "upstream: https://github.com/FranciumOS-org/Airport_RTW89"
  echo "commit:   $commit"
  echo "patches:  hostap-assert.patch AirPortRTW89-autojoin.patch (tools/m27/kext/thirdparty-wifi)"
  echo "firmware: Realtek rtw89 blobs from linux-firmware $fw_commit (LICENCE.rtlwifi_firmware.txt)"
  echo "built:    $(date -u +%Y-%m-%dT%H:%M:%SZ)"
} >"$kextdir/Contents/Resources/SOURCE"
mkdir -p "$out"
cp "$W/firmware/LICENCE.rtlwifi_firmware.txt" "$out/LICENCE.rtlwifi_firmware.txt"
cp "$here/NOTICE.md" "$out/NOTICE.rtw89.md"
{
  echo "AirPort_RTW89 core kext, GPL-2.0, by the Airport_RTW89 authors (https://github.com/FranciumOS-org/Airport_RTW89)"
  echo "pinned upstream commit $commit"
  echo "patches applied by tools/m27/kext/thirdparty-wifi: hostap-assert.patch AirPortRTW89-autojoin.patch"
  echo "firmware: Realtek rtw89 from linux-firmware commit $fw_commit, under LICENCE.rtlwifi_firmware.txt"
} >"$out/SOURCES.txt"
echo "built $kextdir"
