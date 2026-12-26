# Third party Wi-Fi driver: AirPort_RTW89 (Realtek rtw89)

This folder holds no driver source. `build.sh` fetches
[AirPort_RTW89](https://github.com/FranciumOS-org/Airport_RTW89) at the pinned commit
`4e0b29276df9304ff9298647aeef5eb1e8b0518e` (v0.8.5) and applies the patches beside this file. AirPort_RTW89 is a
port of Linux's rtw89 driver under the GNU General Public License, version 2 (`LICENSE` beside this file); the
patches are under the same licence. `kmod_glue.c` is Anathema's own (as in `thirdparty-net`): it gives the kext the
`_start`/`_stop` that MacKernelSDK's libkmod would provide on a Mac, since `anathema-kextld` does not link that library. The vendored parts of that tree keep their own licences in its
`third_party/` (`hostap`, Mbed TLS, MacKernelSDK) and are copied into the kext's `Contents/Resources` when built.

The rule that no GPL code is taken is for what people send in under `drivers/`. This folder is not part of that, and
Anathema does not ship this driver: it is built only when somebody asks for it (`M27_WIFI_3P=1`). The driver and
the Realtek firmware are not committed here; `build.sh` reproduces the binary from the pinned upstream tree, these
patches and the pinned linux-firmware blobs, and those are its corresponding source. The Realtek firmware blobs are
redistributable in unmodified binary form under `LICENCE.rtlwifi_firmware.txt`, which travels with the stick and in
the bundle.

## What is built

Only the core kext, `AirPort_RTW89.kext` (bundle id `com.rtw89.driver`), is built. Upstream's `AirPortRTW89Front`
IO80211 plugin, the Lilu event bridge and BroadTek are left out: they need OpenCore, Lilu and the old
`IO80211FamilyLegacy` stack, which Anathema does not have. Without the front the driver registers a plain Ethernet
interface (`IOEthernetController`) instead of a Wi-Fi interface, so System Settings and the menu bar cannot scan or
join networks through it. This is the same Ethernet-fallback design as `tools/m27/kext/AnathemaWiFi` for Intel cards.

## Chips

The core kext matches Realtek PCIe Wi-Fi parts `10ec:b851` (RTL8851BE), `10ec:8852`/`a85a` (RTL8852AE),
`10ec:b852`/`b85b` (RTL8852BE), `10ec:b520` (RTL8852BTE / RTL8852BE-VT), `10ec:c852` (RTL8852CE),
`10ec:8922`/`892b` (RTL8922AE), `10ec:892d`/`882d`/`895d` (RTL8922DE), and embeds the firmware for all of them.
The targeted PC's chip is `10ec:b520` (subsystem `103c:88e9`, HP), driven by Linux's `rtw89_8852bte`.

## Auto-join from boot-args

Because there is no IO80211 UI, the kext adds `rtw89_ssid=NAME` and optional `rtw89_psk=PASSPHRASE` boot-args
(`AirPortRTW89-autojoin.patch`). A kernel thread waits for probe, brings the radio up, scans for the SSID, joins
with WPA2/WPA3-PSK (or open when no password is given), and stops after connecting or five failed attempts; the
driver's own rejoin takes over afterwards. Boot-args are plain text on the stick and readable by every local user
(`sysctl kern.bootargs`), so `rtw89_psk` exposes the Wi-Fi password; the driver logs a warning. Names or passwords
with whitespace do not fit XNU boot-args. The pipeline passes `RTW89_SSID`/`RTW89_PSK` through when building a stick
with `M27_WIFI_3P=1`. Upstream's `rtw89ctl` tool can also control the core kext from macOS after boot, but it needs
a macOS SDK to build and is not part of this Linux pipeline.

## Patches

- `hostap-assert.patch`: adds the kernel-libc `assert.h` wrapper hostap's stand-in headers expect (`<kern/assert.h>`).
- `AirPortRTW89-autojoin.patch`: the `rtw89_ssid`/`rtw89_psk` kernel-thread auto-join in `src/kext/AirPort_RTW89.{hpp,cpp}`.

`build.sh` applies both to the pristine pinned tree, embeds the Realtek firmware fetched by
`tools/m27/drivers/wifi/fetch_firmware_rtw89.py` (pinned linux-firmware commit
`d947e4e8e314e9254a1242dc1a5d9cede2cce33d`, SHA-256 checked), and puts the GPL, firmware and vendored-component
licences in `Contents/Resources`.
