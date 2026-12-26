# AnathemaXe: Intel Xe-LP graphics (experimental)

**Experimental.** Nothing happens without the boot argument `anametal`, and it matches one chip only: `8086:a7ad`
(Raptor Lake, Intel Core 3 100U). An earlier version of this code ran on one laptop with that chip, an HP 14 inch: the
macOS 27.3 desktop drawn by the GPU, through AnathemaMetal and Mesa's ANV. The version here is that code moved to the
current AnathemaAccel and AnathemaFB, with stricter checks in the user client. It builds; **it has not been booted yet**.

AnathemaXe is the kernel half: address spaces, buffers, the render and the copy engine, sync objects, behind the
AnathemaGPU interface (`NVClean/src/uapi/AnathemaGPU.h`). The other parts:

- `AnathemaFB` (`hw_intel.cpp`): the running display pipe, page flips and the panel's backlight on Gen12
- `AnathemaAccel`: the accelerator and display pipes for this chip
- Vulkan: Mesa's ANV with a backend for this driver, `tools/m27/virtio3d/mesa/anv` in the main repository
- Metal: AnathemaMetal on that Vulkan driver

## Turning it on

`anfb=7 anametal=1 anaiop=1`, with AnathemaXe.kext in the kernel collection and the Vulkan driver and AnathemaMetal
installed. Off again: remove `anametal`.

| boot argument | |
|---|---|
| `anxerender=0` | no render engine for programs, copies only |
| `anmocs=0` | leaves the GPU's cache settings as the firmware had them |
| `anxefreq=0` | does not ask for the top clock |
| `anflip=0` | copies each frame to the screen instead of flipping to it (AnathemaFB) |
| `anxeself=1`, `2`, `4` (add them up) | tests at start: copy engine, user client, render engine. Results are properties of the GPU's PCI device: `ioreg -l \| grep anathema-xe` |

What it measures while running is in `ioreg -l | grep AnathemaXe` (clock, job times, refused calls).

## Known limits

- one machine tested. Other Xe-LP chips are left out on purpose until somebody runs them
- no interrupts: finished jobs are found by polling, and there is a wait of up to 0.4 ms between two jobs
- one job in flight per channel; no compute or video engine; no sleep and wake
- the GPU is asked for its top clock all the time, which costs battery
- a wait without a time limit on a sync that nobody signals cannot be interrupted
- no video decoding, no external displays

## Origin

Our own code, MIT. `xe_lrc_tables.inc` and the cache tables in `AnathemaXe.cpp` are data from the Linux xe driver (MIT,
Copyright Intel Corporation). The hardware facts are from Intel's public documentation and that driver.
