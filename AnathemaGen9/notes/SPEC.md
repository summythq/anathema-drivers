# What we need from the Gen9 core

A portable C++17 core that runs the **render engine** of Intel's Gen9 graphics (Skylake, Kaby Lake, Coffee Lake, Whiskey Lake,
Amber Lake, Comet Lake) for several mutually distrusting clients. No operating system calls in it: the caller supplies an operations
table (32-bit register read and write, read and write of a global page table entry, time in ns, a short delay, DMA memory with the bus
address of each 4 KB page, ordinary memory, a log line). DMA memory is write-back cached. The caller holds one lock around every call.
A macOS kext, a simulated chip and a Linux vfio program will use the same core.

1. **Probe** by PCI device id. A chip that isn't in our table is never touched.
2. **Start and stop.** After stop the engine is off and the chip reaches no memory of ours. The first part of the global address space
   belongs to the display (the caller says up to where): never change it, and leave some room behind it.
3. **Clients**, at least 127. Each has an address space of its own (48 bits, 4 KB pages) and a context of its own. It can't read or
   write another client's memory or the global address space, nor run privileged commands.
4. **Map and unmap** lists of 4 KB pages, optionally read only or uncached. When an unmap is reported as finished, the chip can't reach
   the pages any more, not even through a TLB, so they can be given back. Provide a call that doesn't wait but says "ask again".
5. **Submit** 1 to 16 batches as one job; get a sequence number; learn when it has completed. An idle client can take jobs with 514
   batches in total. Clients take turns.
6. **Hangs.** A job that runs longer than a limit ends with a reset of the render engine alone. The guilty client is dead, all others go
   on with their work intact. If the chip doesn't answer its reset: the core says so, stops for good, and never gives back memory that
   the chip might still use.
7. **Leaving** at any time, also with work under way, without making others wait.
8. **Sleep and wake.** The PC's sleep takes the power away: all registers and the global page table are lost, system memory stays.
9. **Between clients nothing leaks**: registers, shared local memory, caches (CVE-2019-14615, CVE-2022-0330). No other engine is
   offered.
10. **Polling is enough**; interrupts are optional. Every wait has an end.
11. Workarounds that Intel's manuals list for these chips and that concern the render engine, by chip and stepping.

Later, not now: display, more engines, power saving beyond the hardware's defaults, preemption.

## Stages

`g9.h` is the interface; it stays as it is, a wish for a change goes into the report. Stage 1 is everything above except wiping EU
registers, shared local memory and URB between clients with a kernel of our own (notes/SCRUB.md). That is stage 2: until it exists, the
driver says so in a comment at the place where it belongs, and item 9 counts as **not met**. What the notes give without a kernel
(flushes, invalidations, the steps at a context switch, register state that a client could leave behind) belongs to stage 1.

Where FACTS.md marks something as only what another driver does ([D]), the manuals come first. Choose our own way of organising the work.

## Decisions (coordinator)

- D1, turns: while another client has a job waiting, a turn is one job. A client alone may put several jobs into a turn. So nobody's
  second job starts before every client that was already waiting has had its first.

## The macOS side, part 1: accel_g9 and the kext as a service

- D2: Gen9 uses the project's shared GPU user client (`NVClean/src/kext/gpuclient.cpp` and its companions, as they are on main) through
  `NVClean/src/accel.h`. No fork of these files. What it lacks for a second driver is listed, not worked around in a copy.
- D3: off by default. `anxgen9=1` runs the proofs only, `anxgen9=2` also publishes the service, for root's programs alone at first.
  Any other value or none: the chip isn't touched. A core that is lost, or proofs that fail, means no service: macOS then draws on the
  processor as today.
- D4: a call from a program never holds the core's lock while it waits, and never waits without a limit or without noticing that the
  program is being killed.
- D5: the core's pump runs on a thread of its own by polling: slow when idle, quick while work is out. g9Pump may take a second after a
  hang (the run after a reset), so nothing that must answer quickly (interrupt filters, power callbacks with short limits) waits for it.
- D6, a start without a picture: before the window server may use the chip, a note "trying" is on the disk. When a picture has been shown and
  has stayed for a while, the note becomes "good". A start that finds "trying" from the time before takes it as failed: that start and, after
  two failures in a row, every later one of the same build leave drawing to the processor. If the window server has asked for the chip and
  no picture appears within a limit of a few minutes, the chip is taken away from it and the window server starts again on the processor, without
  a restart of the PC. A note that can't be read or written means: processor. Anybody can turn the chip off with a boot argument. (Part 2.)
- D7: the note of D6 covers everything that touches the chip, the proofs included and in every mode: "trying" is on the disk before the first
  register is written. A PC that hangs in the proofs starts the next time without touching the chip.
- D8: with `anxgen9=3` there is no 20 s delay: note, proofs and offer happen as early as the root volume can be written, so that the window
  server finds the chip at its first start. If they aren't finished in time, the window server isn't made to wait: it draws on the processor
  for this start.
- D9: "the picture stayed" can't tell a right picture from a black one. For tests the argument is given for one start only (the loader can do
  that), so that any failure ends with the next start. Before anybody else gets it, a person has to confirm once that they see the
  desktop, and without that the note doesn't become "good". (Later.)

## The apps' side (what Mesa's Vulkan driver needs, 2026-12-25)

- D10: a client's batch may write 7014h (FACTS L12; the report of 3e92 shows that it lies in the saved image, so it stays the client's own). No
  other register is opened that isn't open by the chip's own rules. Which of 20D8h, 7004h, 7008h, 7014h and 7034h a client's batch can write is
  measured on the chip by the proofs (a client writes, reads back, and another client doesn't see it).
- D11: numbers for the shared interface: `AGPU_DRIVER_GEN9` 9; parameters 0x120 slice mask, 0x121 subslice mask (the same for every slice),
  0x122 enabled EUs, 0x123 frequency of the render engine's timestamp in Hz, 0x124 that timestamp now, 0x125 0 while the connection is fine,
  else 1. The core says what the fuses say (g9.h gets a call for it).
- D12: when a connection has lost its device, every wait on a point of its channels ends, and the program can tell loss from success.
- D13: the second GDRST write (FACTS L6 step 8) stays, although `ready` has dropped by then: the real chip took it twice in every reset of the first
  report without harm, and the source gives a reason for it (engine state still changing after the first).
- D14, cache tables: programs name an entry of the chip's cacheability tables (MOCS) in their state, and Mesa's driver, which we use, relies on
  three of them on this generation: 0 is uncached everywhere; 1 lets the page table decide about the last level cache, 2 is write-back in it;
  1 and 2 both use the last level cache (and eLLC where there is one) as target, the longest age, and write-back in L3. The core sets the whole
  of both tables (every entry that isn't 1 or 2 like 0, but entries that the
  manual reserves for the hardware stay as they are), wherever a reset or a new context would lose them. Which bits that is: from the
  manuals. A field of G9Config leaves the tables alone, for measuring the difference only.
- D15, desktop: the chip is offered only if our own framebuffer driver has this chip's screen; that is checked again when the window server
  opens the chip. Only the window server itself may report that it has no usable Vulkan device; root programs may not.
- D16, clock: the core asks for a render frequency (FACTS L19, L20), never outside the limits that the chip reports; limits that make no sense mean
  that nothing is asked for. Calls in g9.h: the limits and the running clock in MHz, and a policy: leave it alone, lowest, efficient, highest,
  or "while there is work" (the default): the
  highest is asked for before the first job goes to the chip, and stays as long as jobs run or wait; T1 after the last job the efficient one, T2
  after it the lowest. Speed comes first: T1 5 s and T2 30 s on mains power, 100 ms and 1 s on battery; the caller says which it is (a call,
  mains power unless told otherwise) and can set both times. The times are to be checked against the measured cost of a climb. Set again after a wake;
  lowest before sleep and at stop. The hardware's own up and down logic, its interrupts and render standby aren't used yet.
- D17, ring clock (FACTS L21): only on request through G9Config, off by default, for measuring what it is worth. The mailbox is shared with
  the rest of the PC: every wait bounded, given up for good at the first timeout or error status, never touched otherwise.
- D18, the goals for speed, in this order: the desktop at 1920x1080 with 60 pictures a second without a stutter; Meltdown, our stress test of
  glass effects; Geekbench's GPU test in the range that is usual for a UHD 630. No overclocking, and the chip's power and temperature limits
  stay as they are.
- D16, measured on 2026-12-26 (real 3e92): a request takes effect within 102 us, and a job that starts from the lowest clock takes no longer
  than one at the highest. Long times at the top buy nothing: T1 1 s and T2 5 s on mains; on battery as before. The policies stay.
- D17, measured once, on the same day: with the ring table the desktop frame falls from 6.22 to 5.27 ms and memory reads rise by a third, but
  pure arithmetic loses 10 %. It stays off by default.
- D19, completion interrupt: a submission costs too much beside the work (the end of a job is noticed 140 to 360 us late, because the pump looks
  every 200 us). Every job's end raises an interrupt of the render engine, and the owner of the interrupt line wakes the pump. The core offers:
  a config field that asks for it (off by default), a function that says "was it ours" and acknowledges it, callable from interrupt context
  (no locks, no waiting, no memory allocation, nothing but registers of the render engine's own interrupt path), and one that shuts it off.
  Display interrupts belong to the framebuffer driver and the firmware: their enables and status bits are never written. Polling stays as the
  fallback, with a longer step while interrupts arrive; a missing or stuck interrupt may cost time, never a job, and a storm of interrupts
  switches them off for good. Off across reset, sleep and stop, on again afterwards.
- D20, who owns the line: AnathemaGen9's kext, as long as our framebuffer driver uses no interrupt of this chip. It takes the chip's MSI
  (never a shared pin interrupt) and sets the master enable only if, read just before, every other enable register behind it (display pipes,
  ports, miscellaneous, PCH, the other render-side groups) is zero; otherwise it leaves everything as it is and polls. Nothing but the master
  bit is written outside the core. The handler: master off, core's g9Interrupt, master on, wake the pump. The master goes back to what was
  found at sleep, stop and unload, and is decided anew after a wake. Off by default: the boot argument anxg9irq=1 asks for it, until it has
  run on a real chip. Any failure on this path means polling, never a failed start.
