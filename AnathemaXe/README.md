# AnathemaXe: Intel Xe-LP graphics (experimental)

**Experimental.** Nothing happens without the boot argument `anametal`, and it matches the ten Raptor Lake laptop
chips in the table below. An earlier version of this code ran on one laptop with `8086:a7ad` (Intel Core 3 100U), an HP 14 inch: the
macOS 27.3 desktop drawn by the GPU, through AnathemaMetal and Mesa's ANV. The version here is that code moved to the
current AnathemaAccel and AnathemaFB, with stricter checks in the user client. **This version ran there too** (December 28, 2026,
a first short run of a few minutes): the desktop and Discord on the GPU at the same time, no hang.

Two later fixes come from the laptop's own build, where they ran: programs take turns on an engine (before, a second
program's job could push the first one's off the engine, and that never ended), and the window server need not wait for the
GPU for each frame (dragging a window there went from 23-30 to 56-59 frames a second at 60 Hz).

AnathemaXe is the kernel half: address spaces, buffers, the render and the copy engine, sync objects, behind the
AnathemaGPU interface (`NVClean/src/uapi/AnathemaGPU.h`). The other parts:

- `AnathemaFB` (`hw_intel.cpp`): the running display pipe, page flips and the panel's backlight on Gen12
- `AnathemaAccel`: the accelerator and display pipes for this chip
- Vulkan: Mesa's ANV with a backend for this driver, `tools/m27/virtio3d/mesa/anv` in the main repository
- Metal: AnathemaMetal on that Vulkan driver

## Chips

| `8086:` | |
|---|---|
| `a7ad` | Core 3 100U: the desktop ran on it with this code |
| `a7a8` `a720` `a721` `a7a0` `a7a1` `a7a9` `a7aa` `a7ab` `a7ac` | **not tried with this code yet**. They are listed because Mesa treats them as the same GPU |

On a chip that nobody has tried: have a backup and another way to start the computer, and run only the start tests first:
AnathemaXe.kext alone, without AnathemaAccel, with `anametal=1 anxeself=7`.

## Turning it on

`anfb=7 anametal=1 anaiop=1`, with AnathemaXe.kext in the kernel collection and the Vulkan driver and AnathemaMetal
installed. Off again: remove `anametal`.

| boot argument | |
|---|---|
| `anxerender=0` | no render engine for programs, copies only |
| `anxebusy=0` | the window server's Metal waits for the GPU before it hands a frame over (live: `sysctl debug.anathema_xebusy`) |
| `anxenap=1000` | waiting callers look at the GPU every 1 ms instead of every 0.2 ms (live: `sysctl debug.anathema_xenap`) |
| `anmocs=0` | leaves the GPU's cache settings as the firmware had them |
| `anxefreq=0` | does not ask for the top clock |
| `anflip=0` | copies each frame to the screen instead of flipping to it (AnathemaFB) |
| `anxeself=1`, `2`, `4` (add them up) | tests at start: copy engine, user client, render engine. Results are properties of the GPU's PCI device: `ioreg -l \| grep anathema-xe` |

What it measures while running is in `ioreg -l | grep AnathemaXe` (clock, job times, refused calls).

## Known limits

- one of the ten chips tested. Raptor Lake desktop processors, Alder Lake and Tiger Lake are not in the list
- no interrupts: finished jobs are found by polling, and there is a wait of up to 0.4 ms between two jobs
- one job in flight per channel and per engine; no compute or video engine; no sleep and wake
- the GPU is asked for its top clock all the time, which costs battery
- a wait without a time limit on a sync that nobody signals cannot be interrupted
- no video decoding, no external displays

## Origin

Our own code, MIT. `xe_lrc_tables.inc` and the cache tables in `AnathemaXe.cpp` are data from the Linux xe driver (MIT,
Copyright Intel Corporation). The hardware facts are from Intel's public documentation and that driver.
