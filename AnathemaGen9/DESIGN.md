# Gen9 render core, stage 1

## How it works
One submission is one turn: element 0 is a client's context with one job if any other client has a job waiting (SPEC D1), else
with up to 16 batches' worth of its jobs (whole jobs only); element 1 is our kernel context. A client alone at the start of a turn
keeps that turn if company arrives, so a newcomer waits at most for those jobs. Nothing is submitted while a turn is out, so there
is no preemption and no lite restore. Each job ends with a flush and TLB invalidation and a fence written through the global table
into its context's status page. The kernel context then writes the turn's number into its own status page. Clients take turns
round robin. Jobs wait in a queue in memory (1024 batches per client) and reach the ring only when their turn starts, so a ring is
never edited while its context is in the engine.

A turn has ended when: the client's last fence is there, the kernel fence is there, and the engine reports idle (an active-to-idle
status entry, or EXECLIST_STATUS with nothing valid or active). Each context's fence is in a page of its own in the global table,
written by our ring only; no command of a client's batch can name it. The kernel fence is the proof that the client's context was saved
and left (FACTS L4). The context bit "no switch on a wait" keeps a waiting batch from letting the kernel context run early.

Every restore is forced, and the fields of the image that the driver owns (ring, page directory, control, restore batch) are written
again before every submission, so nothing the chip or a reset left there is relied on.

## States
Client: open -> (dead: hung the engine) -> leaving -> closing (waits for a TLB invalidation) -> gone. Dead and leaving take no jobs.
Engine: idle, turn out, asleep, lost. `lost` is final.

## When memory is given back
- Data pages: g9TryUnmap answers OK only when the client has no job queued or running and is not in the engine, its entries are cleared
  and flushed, and a TLB invalidation (4260h) has finished after that. The invalidation is done only between turns, as its page asks.
  Under load the answer is EAGAIN once, and the next gap does it.
- Emptied page tables wait in a list and are freed after that invalidation.
- A client's image, ring and tables: after it is out of the engine, its global entries point to the scratch page, and an invalidation.
- Everything: g9Stop, after a last engine reset; our global entries are cleared first. If lost, no DMA memory is returned, ever.

## Reset and hangs
A job has `limit` (2 s) from the moment the one before it finished. Over it, or 200 ms after its client left: parser stop, reset request,
GDRST bit 1 twice. **The client on the engine is finished with, whatever any fence says**; others only had queued jobs and saved images.
No number of hangs gives the engine up. Only a chip that doesn't answer, or doesn't come back from its reset, does.

The next client starts clean: all registers outside the images are written again (also B118h, 2B00h, 91B8h-91C4h, which a client can
change and no image holds), the kernel context is copied anew, the TLB is invalidated, then the kernel context runs alone and drops the
read-only caches (skl-vol07 p.749). Only then is a client's context loaded, by a forced restore from its own image. If that run does
not finish, the chip did not come back. EU registers, shared local memory and URB are not covered (stage 2).

## What is read back from memory
| Value | Who can write it | Worst case |
|---|---|---|
| Fences (own page per context) | chip, on our ring's commands | only a number in (finished, launched] counts |
| Status page: DW31, entries | chip | "idle" believed early; both fences are needed anyway |
| MI_MODE in a saved image, changed and written back | chip saving that context; no client path | its own stop bit |
| First context's image, copied to all others | chip, before any client exists | every client starts wrong; no client path |
| Client's saved registers (not read by us) | the client, its own values | hurts itself; our fields are rewritten each time |
| Per-process status page (never read) | chip; a client's MI_REPORT_HEAD (dword 4); our PIPE_CONTROL at D0h | none |
| Page table entries | CPU only (no accessed/dirty writes in legacy mode) | wrong use counts |
| Ring | CPU only, never read | - |

## Sleep
g9Sleep runs the current turn out (1 s at most, then it is reset and its client is dead), resets, releases force wake. g9Wake writes all
global entries again, wakes, resets, programs the registers. Queued jobs stay. Unmap and close answer EAGAIN while asleep.

## Render clock (SPEC D16, D17)
The limits are read once at start (145998h); if they make no sense nothing is ever asked. Default policy: the highest is asked before a
turn is launched and held while a job runs or waits; T1 after the last job the efficient one, T2 after it the lowest (mains 1 s and 5 s,
battery 100 ms and 1 s; g9SetBattery, g9SetClockTimes). Decided in g9Pump and at launch, written only on a change, no waits.

| State | The clock |
|---|---|
| start, wake | set up (A00Ch, A070h, A168h masked, A008h, A024h), lowest until a job comes |
| idle | efficient after T1, lowest after T2, if the caller still pumps; without g9Pump the last request stays |
| hang and reset | everything written again with the reset's other registers; its state after a reset is not documented |
| sleep | lowest asked before force wake is released |
| stop | lowest asked |
| lost chip | nothing is written any more, to the clock or anything else; the last request stays |

The hardware's up and down logic, its thresholds, its interrupts and render standby are not used. The ring clock table (G9Config.ringClock,
off) goes through the power controller's mailbox at start and wake: 2 ms per wait, and the first timeout or error ends its use for good.

## Completion interrupt (SPEC D19, G9Config.interrupts, off by default)
With the field off no register and no ring dword differs. With it on, each job fence and the kernel fence raise "PIPE_CONTROL notify",
and a context switch raises its own (needed: a turn ends only when the engine has gone idle). The core programs the render half of GT
interrupt 0 (IMR, IIR, IER; the blitter's half is kept) and the engine's IMR. It never writes the master control 44200h or any display
register. Off before every reset (so also in sleep and stop) and re-armed after the run that follows it.

g9Interrupt reads IIR, writes back our bits, and repeats up to three times, so an event held back during the clear is taken too. g9Pump
clears a bit that stayed over two calls (it would block every further edge of the MSI). Off for good: 4096 interrupts with no g9Pump
between, more than 20000 in 100 ms, or bits that don't clear more than 64 times. A client can raise the notify from a batch, so a hostile
one can cost everybody the interrupt, and only that: completion is still found by polling.

What the caller (kext) has to do:
1. g9Start with `interrupts`. Then register the handler; it calls g9Interrupt and, on true, wakes the pump thread. No lock in the handler.
2. Have the master control's bit 31 (44200h) set by whoever owns the PCI interrupt and the display's sources (DRIVER-QUESTIONS 20).
3. Keep pumping on a timer. Lengthen its step only while g9GetStats().interrupts has moved since the last step; shorten it at once when not.
4. g9Sleep, g9Wake: nothing to do. A handler may still be called; it returns false while the core is disarmed.
5. Before g9Stop: unregister the handler and wait until none runs (g9InterruptOff first is fine). g9Stop frees what the handler reads.

What the simulated chip has to model: 44304h (IMR), 44308h (IIR: write 1 to clear, one further event held back and shown after the
clear), 4430Ch (IER), upper halves preserved; 20A8h gating bits 4 and 8 on the way to IIR; the notify of PIPE_CONTROL bit 8 (bit 4) and
a context status event (bit 8); 44200h read only (bit 31 set or not, pending bit 0); an edge to the line when (IIR & IER) | others goes
from zero to non-zero with bit 31 set; no force wake needed for 4xxxxh; reset values IMR all ones, IER 0, or firmware leftovers.

## Isolation
Own 48-bit table per client; batches run from it, so privileged commands and the global table are refused by the chip. One
register is opened, 7014h (SPEC D10): it lies in each context's image (measured), so it stays the client's own. Both cache tables
(MOCS, SPEC D14; derivation in g9_regs.h) are loaded by the first context, so every image holds them, and written by the CPU after
each reset; no client can write them; G9Config.keepCacheTables leaves them alone. g9GetInfo gives the fuses and the render
timestamp; its frequency is read once at start from A26Ch and 44074h (FACTS L17). A missing page faults and ends in a reset (no
scratch page inside a client's space). Around jobs: write caches flushed, read caches and TLBs invalidated. At each context
restore: coherent L3 lines flushed, L3SQCREG4, 2B00h and 91B8h-91C4h put back. New contexts copy a first context that started from
reset. Global entries from the border on only, 64 pages behind it, a scratch page behind every object of ours. The entries the
manual reserves for the hardware (62 and 63 of the LLC table, 63 of the L3 one) are left as the chip has them.

## Every wait
Force wake 50 ms per step (plus at most ten recovery passes); parser idle 100 ms; reset ready, GDRST, TLB invalidation 10 ms; first
context 1 s; sleep 1 s; client job 2 s; leaving 200 ms. Register waits count steps, not the clock. Job and leave limits need g9Pump.

## Not met
- SPEC 9: EU registers, shared local memory and URB are **not** wiped between clients (stage 2, marked in startTurn). Sampler and other
  internal buffers: nothing documented. A batch can read any register with MI_STORE_REGISTER_MEM (the chip allows it).
- SPEC 11: not applied: 0703 (L3CNTLREG bit 9), 0803 (full reset after a GAM fault), 0875 (no lite restore happens), the display-matched
  hashing bits (7014h bit 13, E194h bit 8, 4DDCh, 7008h), and the batch-writer's rules (HARDWARE 13b).
