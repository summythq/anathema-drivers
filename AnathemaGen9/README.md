# AnathemaGen9: the render engine of Intel's Gen9 graphics

For Skylake, Kaby, Coffee, Whiskey and Comet Lake (6th to 10th generation Core). Step 1 of the plan in `docs/intel-drivers.md`.

**Status (2026-12-25): it has run on a simulated chip only, never on a real one.** The kext has never been loaded. It isn't in
the list of drivers that go into an installation (`OPTIONAL_KEXTS`), and it does nothing without the boot argument `anxgen9=1`.

- `g9.h`, `g9.cpp`: chip table, wake-up, GGTT, 4 levels of page tables per client, contexts, submission through execlists, hang
  detection, reset of the render engine alone
- `AnathemaGen9.cpp`: the kext. With `anxgen9=1` it runs the proofs below once, 20 s after it started, in a thread of its own, and lets go
  of the chip. Nothing can draw with it yet. A chip that isn't in the table is left alone
- `g9_regs.h`, `g9_state.h`: registers and commands; the 3D state from which every context starts (i915's numbers)
- `tests/g9_sim.h`: the simulated chip; `tests/g9_test.cpp`: the tests; `tests/kext_test.cpp`: the kext on the simulated chip, with a stand-in for IOKit; `tests/run.sh` runs them side by side in a few seconds

## How programs are kept apart
Each client has a context with page tables, a scratch page and a ring of its own. The chip loads them itself; nothing is swapped
by hand as on Haswell. A client's commands run without privilege from its own address space: the chip drops writes to the global
table and to all registers but a short list. Before anything of the next client runs, a batch of the driver's clears shared local
memory and what the last one left in the execution units (CVE-2019-14615). Every context starts from an image that the chip saved
after a harmless first job, never from what is in the registers. The copy engine isn't offered (CVE-2019-0155).
Pages that were unmapped are given back only after the chip's TLB was dropped (CVE-2022-0330).

## What the shared user client needs
Programs are to reach the core through NVClean's user client, as with NVIDIA's cards (`NVClean/src/accel.h`), and that has its own ways:
- it waits until its whole job fits, up to 512 batches and two more: an idle client has room for them (`g9Room`)
- it gives pages back as soon as an unmap returns: `g9TryUnmap` lets the jobs sent before it end first, then empties the entries and
  has the chip forget them
- it takes programs away in the middle of their work: `g9Leave` drops what waits at once, what runs gets 200 ms, and `g9TryClose`
  never makes the caller wait inside
- 127 clients at once

Around the PC's sleep `g9Sleep` and `g9Wake` keep everything of the clients in memory, set the chip up again and go on with the jobs
that waited. The glue to the user client isn't written yet.

## A job that doesn't end
After 3 s the render engine is stopped and reset, its client is out, the others go on. A client that closes gets 0.2 s. If the chip
doesn't answer the reset, nothing runs on it any more and no memory that it might still use is given back.

## On a real chip
`g9_proof.h` has what the core must show: a word written at three addresses, two clients at one address, what a client mustn't
do, pages taken away 200 times, 3000 jobs of five clients, a job that never ends. It needs only the operations table, so the tests run
it on the simulated chip, and `tests/g9_vfio.cpp` runs it on a real one from Linux. **Nobody has done the second yet.**

The program holds the chip through vfio, so the IOMMU keeps it to the program's own memory. Linux's graphics driver has to stay off
the chip, and **the screen on it can go dark until the next restart**: do this over ssh, with everything saved. Nothing
is installed and nothing outlives a restart.

    cd AnathemaGen9/tests && c++ -std=gnu++17 -O2 -Wall g9_vfio.cpp ../g9.cpp -o g9_vfio
    ./g9_vfio 0000:00:02.0                                  # only looks: is it a chip we know, is the IOMMU on

VT-d has to be on in the BIOS. For one start, add this to Linux's command line (in GRUB: `e`, the line that starts with `linux`, then
F10), so that i915 never takes the chip:

    intel_iommu=on modprobe.blacklist=i915 systemd.unit=multi-user.target

Then, over ssh:

    sudo modprobe vfio-pci
    echo vfio-pci | sudo tee /sys/bus/pci/devices/0000:00:02.0/driver_override
    echo 0000:00:02.0 | sudo tee /sys/bus/pci/drivers_probe
    sudo ./g9_vfio 0000:00:02.0 run 5 2>&1 | tee g9.txt     # stops at the first fault
    sudo dmesg | grep -iE 'DMAR|vfio' | tail -40 | tee g9-dmesg.txt
    sudo reboot

**For a tester who has only the laptop:** `kit-real/` has a script and a page. They need Debian's live system on one USB drive and the
folder on another: no ssh, nothing typed on a dark screen, every line saved as it comes, and the PC restarts by itself. Before it is
handed out, put the program into the folder, built so that it needs nothing of the live system
(`c++ -std=gnu++17 -O2 -static tests/g9_vfio.cpp g9.cpp -o kit-real/g9_vfio`), and try the whole way once in a VM with that live
system. **Not done yet.**

**What such a run can't show.** A real chip doesn't say which rule was broken, only what came out. Of the 16 faults below, 7 make the
proofs fail by themselves; the simulated chip complains about more. Above all, the proofs don't look at what the last client left in shared
local memory and the execution units: that takes a program for the execution units, and comes with a later step. Until then nobody
has shown on a real chip that it is cleared.

Wanted: both files. After a fault the first one also has what the chip's registers say. Lines about `DMAR` faults with addresses
below 0x100000000 are the screen, which still reads its old picture. From there up they would be ours.

**In macOS, after that has worked:** no IOMMU stands between the chip and the PC's memory there, so a fault of ours can crash the PC or
damage what is in memory. So the program above comes first. `ioreg -rw0 -c AnathemaGen9` then says `"Test" = "all of it holds"`,
or `FAILED` with every line beside it. The PC shouldn't go to sleep in that minute.

## What the tests can and can't show
The simulated chip was written from i915's source by an agent that did not see the driver, so that one misreading isn't made
twice in the same way. It is strict: a layout, an order or a wake-up that i915 keeps and the driver doesn't is a violation. Both
come from the same source all the same: what i915 doesn't say, neither knows. The guesses are marked `GUESS` in `g9_sim.h`.

To see whether the tests notice faults, 16 were put into the driver one at a time. 13 were noticed. The other three make no
difference on the model: a status entry read from the wrong start (that entry is ignored), and each of the two ways the TLB is
dropped, as the other is enough there. Both stay, because i915 needs both on real chips.

## Not there yet
- interrupts (the caller looks), the kext's part of system sleep, more than one client on the chip at a time, interrupting a client for a more urgent one
- shares of the engine: whoever had it longest ago is next, up to four of its jobs at once. A program can take 3 s at a time
- the engine's clock: it stays where the firmware left it, probably the lowest step, and the engine is kept awake while the driver runs
- limits for what one user's programs may take; they belong to the shared user client
