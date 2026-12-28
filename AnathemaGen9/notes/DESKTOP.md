# The desktop on a Gen9 PC: the way of a frame, what stands in it, and how it fails

From reading the public sources (`gen9-public`); paths are relative to it. Nothing here was run on a PC. `gate.m` and `vk.mm` are in
`metal/tools/m27/metal/runtime/`, `GA` is `AnathemaAccel/AnathemaGA.cpp`, `FB` is `AnathemaFB/AnathemaFB.cpp`.

## Today: drawn by the processor

- No accelerator of ours matches an Intel display: every personality in `AnathemaAccel/Info.plist` names 1234:1111, 1af4:1050 or
  vendor 10de (lines 32, 54, 69, 91, 108, 134, 153).
- AnathemaFB leaves Intel to IONDRV unless boot-arg `anfb` has bit 0 (`AnathemaFB/probe_policy.h:22`, `FB:181`). Taken, it keeps the
  firmware's mode; it refuses a pipe that isn't running or isn't linear 32 bit (`AnathemaFB/hw_intel.cpp:305, 333, 341, 348`).
- No accelerator, so no `MetalPluginName`, no Metal device and no display pipe: WindowServer composites in software into the
  framebuffer (IONDRV's or AnathemaFB's). That is the state every failure below has to return to.

## With the chip: the way of a frame

WindowServer draws with Metal (our bundle, on Vulkan, on a Vulkan driver for the AnathemaGPU interface), hands a surface to the
accelerator's display pipe, and the pipe copies it by processor into the framebuffer (`dp_show`, `GA:1169`).

Conditions on the way, in order, as the public code stands (the drafts below change 4, 7, 8, 11 and 12):

| # | Condition | Where | On an Intel chip today |
|---|---|---|---|
| 1 | The kext probes: `anxgen9` 1..3, device in the core's table | our `AnathemaGen9.cpp` | ours |
| 2 | The start note allows touching the chip (every mode) and is on the disk | our `start_record.cpp` | ours |
| 3 | Proofs pass, no translating IOMMU, `g9Start` works; with 3 as soon as the note is written, else after 20 s | our `AnathemaGen9.cpp` | ours |
| 4 | An `AnathemaGA` personality matches the PCI device | `AnathemaAccel/Info.plist` | **none for 8086** |
| 5 | Family class sizes fit this kernel | `GA` `familySizesFit` | any vendor |
| 6 | A 3D side: a service with `AnathemaGPU3D` = true under the PCI device | `GA:279, 338`; `metal_policy.h:29` | the kext publishes it |
| 7 | "Display path": virtio-gpu or AnathemaNouveau | `GA:332` | **refused: Intel is neither** |
| 8 | Display pipes: virtio (or Nouveau with `anaiop`) | `GA:352`; `metal_policy.h:41` | **off for Intel** |
| 9 | `anametal` not 0 | `metal_policy.h:29` | as elsewhere |
| 10 | The layer is installed at `/System/Library/Extensions/AnathemaMetal.bundle` | `metal_policy.h:71`, `GA:496` | as elsewhere |
| 11 | AnathemaFB accepts WindowServer's accelerated state | `FB:71, 535` | **virtio only** |
| 12 | The pipe gets the framebuffer's memory | `FB:785-793`, `GA:1541` | **virtio only** |
| 13 | AnathemaFB, not IONDRV, drives the screen (`anfb=1`) | `probe_policy.h:22` | opt-in |
| 14 | Gate, in WindowServer: `AnathemaGA` has `DisplayPipeSupported`; `com.apple.CoreDisplay` `useIOP`, `useIOP_onIG` not NO | `gate.m:73-106, 229` | follows 8 |
| 15 | Gate: a Vulkan loader, and a Vulkan 1.3 device that is not a CPU | `gate.m:114-191, 247-251` | needs a Vulkan driver for this interface |
| 16 | Runtime: `bufferDeviceAddress`, `shaderInt64`, `vulkanMemoryModel`, `timelineSemaphore` | `vk.mm:217` | the Vulkan driver's |
| 17 | The service carries `AGPU_SERVICE_PROPERTY` = ABI major | `twin.mm:48`; `gpu.cpp:342` | ours |
| 18 | Who may open: root, user 88, console users | `gpuclient.cpp:446-450` | ours overrides: root, and WindowServer (88) with `anxgen9=3` |

Also:

- `anametal=1` gives a device only to opted-in programs (and WindowServer on the display path); `AnathemaMetalNub` (only with 1,
  `AnathemaMetalNub/nub.cpp:35`) has no display, so it never moves the desktop onto the chip.
- Surface twins need interface 1.3 or later and are optional (`twin.mm:62`). The driver number is NVClean's (`gpuclient.cpp:512`,
  CLIENT-WISHES 4).
- **The "small job" and a hash tying bundle and kext: neither exists in the public code.** The gate only enumerates the Vulkan
  device, and the layer only asks for the ABI version. NVClean hashes its own sources for its record (`NVClean/build.sh:73`). Our
  `build.sh` now does the same for the start note; the Metal bundle and the Vulkan driver are not part of that hash.

## What the kext publishes

Always (with `anxgen9` 2 or 3, once the core runs): `AGPU_SERVICE_PROPERTY` on the service. With 3 the PCI device carries
`AnathemaGen9Offer` = "pending" from the kext's start and then "offered" or "refused" (also after an offer is taken back).
AnathemaFB, on a Gen9 chip, holds the window server's open of the screen while it is pending (10 s at most, once).

The offer is made only if AnathemaFB has started on the same PCI device and `anametal` isn't 0 (SPEC D15), and the window server's
open is refused if the framebuffer isn't there. Offering: `AnathemaGPU3D` on the service; `AnathemaVRAMBytes` (a quarter of
memory) and `AnathemaGen9Desktop` on the PCI device; `registerService`; then "offered". The log says how many ms after the boot.
Taking the chip away: refuse opens, set `AnathemaMetalOff` = true (read by `GA:165`, which stops the pipes) and `AnathemaMetal` =
false, drop the marks, remove `MetalPluginName`, `MetalPluginClassName` and `IOAccelDisplayPipeCapabilities` from `AnathemaGA`
under the device, and kill WindowServer (not after "no Vulkan").

**"A frame on the screen".** AnathemaFB's `opFlush`, which the display pipe calls after each frame it has copied to the screen,
counts on Gen9 into `AnathemaFramesShown` on the PCI device. That alone is a "picture" for the safe start: a finished job is not.

**"No Vulkan".** WindowServer's Metal gate, finding no usable Vulkan device (none, no 1.3, or one without the features of
`vkneed.h`), opens `AnathemaGen9` with user client type `0x6e6f566b` ('noVk'). For WindowServer only, and only while the chip is
offered to the desktop: the chip is
taken away before the answer, the first caller gets `kIOReturnOffline` (WindowServer exits on that by itself and comes back on the
processor), every other call gets `kIOReturnNotReady`, so nothing loops. No client is ever made. It counts as a failed start.

## Changes to shared files

Drafts, in the coordinator's copies (not on main). They are built, and their host tests pass; `gate.m` and `vk.mm` are only
syntax checked. Without them the desktop stays on the processor.

- `AnathemaAccel`: personalities for 8086 behind `AnathemaGen9Desktop`; Gen9 takes the display path and pipes; accelerator and AGDC
  only with AnathemaFB started on the device (waited for 3 s), not with `anametal=0`, not after `AnathemaMetalOff` (looked at
  again after the plugin is named).
- `AnathemaFB`: Gen9 accepts the accelerated state, hands the aperture to the pipe (`scanoutOpsGen9`, write-combined), counts the
  frames, and waits for the kext's answer before the window server's open.
- `gate.m`, `vkneed.h`, `vk.mm`: the report to `AnathemaGen9`, from WindowServer alone; on such a PC a device lacking a feature
  counts as none; the feature list is in one place. virtio-gpu and NVIDIA behave as before.

Not changed: frames are copied without waiting for the vertical blank (tearing). Still open: CLIENT-WISHES 1 (a lost chip's
pages): the kext built from the unchanged client still gives them back.

## The safe start (D6 to D8, `start_record.h`)

The note `/private/var/db/anathema-gen9.state` (48 bytes: magic, version, build, start counter, state, failures, flags, CRC-32) is
"trying" on the drive before the first register is written, in every mode. It stops being "trying" when the proofs fail with the PC
still going ("refused": with 3 the same build does not run them again; 1 and 2 do), when nothing more is done with the chip
(mode 1, VT-d), when the use stayed 2 minutes (a frame on the screen with 3, the running core with 2 or with 3 without our framebuffer), or at a clean shutdown with nothing
against it. A start that finds "trying" leaves the chip alone and counts it. One clean start later it tries again, since one power
cut may be nobody's fault; after two in a row the build stays off. A damaged note costs one start. Another build, or deleting the
file, starts fresh. The log says why the chip was left alone and how to try again. `flags` is zero today and kept while the build
is the same, for D9's confirmation.

## How it fails

| What | What happens now (with the draft changes) | Black screen left? |
|---|---|---|
| Chip lost | Work ends with an error; kext takes the chip away and restarts WindowServer on the processor; note "trying" | No, if MMIO of the render engine alone is dead: the display engine keeps scanning. A dead whole device: only a real PC shows |
| WindowServer asks, no frame reaches the screen in 3 min | Taken away, restarted | Black for up to 3 min |
| IONDRV has the screen (no `anfb=1`), or `anametal=0` | No offer, no accelerator, no AGDC | No |
| `anametal=1` or `2` and no usable Vulkan | The gate does not look for a device in these modes, so nothing is reported. If WindowServer opened the chip, taken after 3 min | Possible, under a tester's boot-arg |
| Frames are copied, but black or garbage | Nothing can tell. A hard power off within 2 min of the picture leaves "trying" | **Yes if the user waits longer**: the note turns good and every start is black until `anxgen9=0` |
| A frame never comes (pipe) | The family's watchdog waits for the transaction interrupt; the poll has no limit of its own (`GA:1393`). Without a copied frame the row of 3 min applies | Possibly; real PC only |
| Kext missing or not loaded | No marks, no accelerator: processor | No |
| Proofs or `g9Start` fail, VT-d on | No service, no marks; the note says so | No |
| The chip hangs the PC from the first register write on | "trying": the next start does not touch it | No |
| Vulkan can't be loaded, or lacks a feature | The layer says "no Vulkan": chip taken, WindowServer exits and returns on the processor; counted | No, with the layer's draft. Without it yes until a hard power off |
| Vulkan driver crashes WindowServer before opening our service | The kext never hears of it | As above |
| WindowServer dies 3 times within 10 min after opening | Taken away; a newcomer that already had pipes is restarted once when it asks | No |
| WindowServer draws once, then hangs | Marked good after 2 min | **Yes** until macOS's own watchdog restarts it |
| Note unreadable or unwritable, disk not answering (30 s to open, 10 s to write) | Processor | No |
| Power cut or panic at any moment before the picture stayed | "trying": next start on the processor | No |
| Clean shutdown before a picture | Stays "trying" (a black screen is a reason to shut down); with a picture, or never asked, nothing is counted | No |
| The pump thread hangs in the core | No time limit runs: they are all counted by that thread | Yes until power off; the next start is on the processor |
| Sleep | Times stand still. Intel's picture does not come back after sleep, so AnathemaFB prevents it (`FB:305-320`) | With `anfb` bit 4: yes |
| WindowServer starts before the chip is offered (with 3 no delay: note, proofs, offer at once) | It draws on the processor for that start; the offer's time is in the log | No |
| The chip hangs the PC at wake from sleep, after the note has settled | **Not covered**: sleep is prevented on Intel (`anfb` bit 4 undoes that) | Possible with bit 4 |

Today, with no changes at all, the chip can't black the screen: nothing puts the desktop on it.

## Only a real PC shows

Whether IOPresentment accepts a pipe on an Intel device and `useIOP_onIG` matters; whether WindowServer starts before the offer;
whether `F_FULLFSYNC` works on the drive (without it the chip is never offered); whether killing WindowServer from the kernel gives
a clean processor desktop; whether the Data volume is writable when the note is opened and still at `systemWillShutdown`; how long a
black login window keeps a user before the power button.
