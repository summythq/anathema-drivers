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

Conditions on the way, in order:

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

Always (with `anxgen9` 2 or 3, once the core runs): `AGPU_SERVICE_PROPERTY` on the service. With 3 also `AnathemaGPU3D` on the
service and `AnathemaGen9Desktop` on the PCI device, then `registerService` on the PCI device so that personalities waiting for the
mark match. The log says how many ms after the boot that was. Taking the chip away: refuse WindowServer's opens, set
`AnathemaMetalOff` = true (read by `GA:165`, which stops the pipes) and `AnathemaMetal` = false, drop the two marks, remove
`MetalPluginName`, `MetalPluginClassName` and `IOAccelDisplayPipeCapabilities` from `AnathemaGA` under the device, and kill
WindowServer (not after "no Vulkan", below).

**"No Vulkan".** The Metal layer, in WindowServer or a root program, finding no usable Vulkan device opens `AnathemaGen9` with
user client type `0x6e6f566b` ('noVk'). For users 0 and 88 only, and only while the chip is offered to the desktop: the chip is
taken away before the answer, the first caller gets `kIOReturnOffline` (WindowServer exits on that by itself and comes back on the
processor), every other call gets `kIOReturnNotReady`, so nothing loops. No client is ever made. It counts as a failed start.

## Changes to shared files

1 to 4 are draft changes to the shared files, as proposed here (not on main, not seen by this kext's tests). Without them the
desktop stays on the processor, which is safe. The former wish 5 is replaced by "no Vulkan" above, whose Metal side is on a draft
branch too. 6 is still a wish.

1. `AnathemaAccel/Info.plist`: two more personalities, copies of `AnathemaAccelVirtio` and `AnathemaAGDCVirtio` with
   ```
   +<key>IOPCIClassMatch</key><string>0x03000000&amp;0xff000000</string>
   +<key>IOPCIMatch</key><string>0x00008086&amp;0x0000ffff</string>
   +<key>IOPropertyExistsMatch</key><string>AnathemaGen9Desktop</string>
   ```
   The mark keeps an accelerator away until the start note allowed the chip. `OSBundleLibraries` needs nothing new.
2. `GA:332`, `338`, `352`:
   ```
   -	const bool path = virtio || nouveau;
   +	const bool gen9 = (pciID & 0xffff) == 0x8086 && pci->getProperty("AnathemaGen9Desktop");
   +	const bool path = virtio || nouveau || gen9;
   -	... gpu3DUnder(pci, render || (virtio && !(has3DArg && anvgpu3d == 0)));
   +	... gpu3DUnder(pci, render || gen9 || (virtio && !(has3DArg && anvgpu3d == 0)));
   -	st.pipes = anaPipesOn(metal, virtio, hasIop, anaiop) || ...
   +	st.pipes = anaPipesOn(metal, virtio || gen9, hasIop, anaiop) || ...
   ```
3. `FB:71`:
   ```
   -	bool metalOn() const { return hw.kind == kFBVirtio && hw.pci && ... }
   +	bool metalOn() const { return (hw.kind == kFBVirtio || hw.kind == kFBIntelGen9) && hw.pci && ... }
   ```
4. `FB:785` (`opScanoutMemory`): for Gen9 hand out the aperture; `getApertureRange` returns a reference of its own.
   ```
    	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
   +	if (fb && out && fb->hw.kind == kFBIntelGen9) {
   +		*out = fb->getApertureRange(kIOFBSystemAperture);
   +		return *out ? kIOReturnSuccess : kIOReturnNoMemory;
   +	}
   ```
   It also needs a second ops table with `kAnaScanoutDeviceMemory`, so that the pipe maps it write-combined (`GA` `dp_mapVRAM`).
6. A real "first picture": `dp_show` says once per WindowServer that a frame reached the framebuffer (for instance
   `fb->getProvider()->setProperty("AnathemaPipeShown", ++n, 32)`). Until then the kext takes "a job of WindowServer's finished"
   for it, which does not prove that anything is on the screen.

Also CLIENT-WISHES 1 (a lost chip's pages): the kext built from the unchanged client still gives them back.

## The safe start (D6 to D8, `start_record.h`)

The note `/private/var/db/anathema-gen9.state` (48 bytes: magic, version, build, start counter, state, failures, flags, CRC-32) is
"trying" on the drive before the first register is written, in every mode. It stops being "trying" when the proofs fail with the PC
still going ("refused": with 3 the same build does not run them again; 1 and 2 do), when nothing more is done with the chip
(mode 1, VT-d), when the use stayed 2 minutes (a picture with 3, the running core with 2), or at a clean shutdown with nothing
against it. A start that finds "trying" leaves the chip alone and counts it. One clean start later it tries again, since one power
cut may be nobody's fault; after two in a row the build stays off. A damaged note costs one start. Another build, or deleting the
file, starts fresh. The log says why the chip was left alone and how to try again. `flags` is zero today and kept while the build
is the same, for D9's confirmation.

## How it fails

| What | What happens now (with the wishes applied) | Black screen left? |
|---|---|---|
| Chip lost | Work ends with an error; kext takes the chip away and restarts WindowServer on the processor; note "trying" | No, if MMIO of the render engine alone is dead: the display engine keeps scanning. A dead whole device: only a real PC shows |
| WindowServer asks, no job finishes in 3 min | Taken away, restarted | Black for up to 3 min |
| Jobs finish, screen black or garbage | Nothing can tell. A hard power off within 2 min of the picture leaves "trying" | **Yes if the user waits longer**: the note turns good and every start is black until `anxgen9=0` |
| A frame never comes (pipe) | The family's watchdog waits for the transaction interrupt; the poll has no limit of its own (`GA:1393`). If jobs still finish, this is the row above | Possibly; real PC only |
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
