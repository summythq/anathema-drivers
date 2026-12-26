# Model writer: assumptions, choices and questions

A failing test that rests on one of these is a question to settle first, not yet a bug in the core.

## Assumed (marked ASSUMED in tests/g9_sim.h where it is in the code)

1. Saving a context writes the ring head, never the ring tail. No source says. If real hardware writes the tail back, a tail
   written between completion and save is lost; the model would not catch a core that relies on the opposite.
2. A saved image has Context Control with restore inhibit clear, so the next restore loads its engine state (F.L1 leaves it open).
3. Restore inhibit comes only from the image being loaded; other Context Control bits keep the mask rule.
4. An engine reset loses every render engine register (GFX_MODE, HWS_PGA, chicken bits, MOCS, L3, masks). GT registers
   (4xxxh, 9xxxh, PAT) survive, and so do B118h and 2B00h, which a client can write outside its image. The manual names only EIR
   and CTX_TIMESTAMP (H.11).
11. A reset, and the power coming back, may leave anything in the FORCE_TO_NONPRIV slots (stricter than the default of 2094h on
    skl02c-al p.674-679), so the core has to write all twelve after start, hang and wake.
12. SPEC D10: slot 0 of FORCE_TO_NONPRIV may open 7014h (saved with the context); every other slot holds nothing or 2094h.
    20D8h, 7300h, 7304h, 2580h, E1xxh, E4F0h stay closed to a batch; 7004h, 7008h, 7034h are open by skl06 p.49-50.
13. A render reset of an engine inside a batch without MI_MODE stop and idle is a violation on every chip (F.L6 observed it on KBL;
    the manual's reset text does not ask for it).
5. After a reset the status write pointer is arbitrary (F.L3 says not stated).
6. Image slots for registers F.L15 calls context registers but skl07's table does not list (7014h, 7300h, 7304h, 2580h, E1xxh, E4F0h).
7. The hardware writes PPHWSP DW16-27 at a save and the last DW of the layout table (DW 514Fh of the register state).
8. A context id equal to the running one with another LRCA is an error.
9. TLB and walk cache are cleared by: an actual context restore (skl05 p.147), 4260h, PIPE_CONTROL TLB invalidate. Not by a
   reset (kbl05 p.135), not when the restore is skipped because CCID matches.
10. The descriptor's PML4 entry format is read with 39 address bits; large pages are violations.

## After the run on 3e92 (REPORT-3e92-2026-12-25.txt, one Coffee Lake GT2, revision 0)

Answered
- MQ2, for a prepared image: given 000F0008h, saved FFFF0008h. What an inhibited first run saves was not printed.
- MQ4, in part: HWS_PGA, GFX_MODE, 20D4h, 20E0h, B118h (to 40400000h), 7004h (to 2980h), 7300h (to 0800h) and E4F0h (to 0020h)
  are lost at a render reset. Ready and request drop (second GDRST of F.L6 arrives without them, as the manual says).
- MQ5: the status pointer reads 00000007 after a reset.
- MQ6: all register offsets are in the saved image, at DW 2580h e2, 7004h 390, 7014h 396, 7300h 39e, 7304h 3a0, 20C8h 42,
  7034h 212, E100h 432, E180-E188h 434-438, E194h 43a, E4F0h 3c2. The model now uses these on every kind of chip.
- MQ7, for this workload: nothing beyond DW 1A6Ch of the image was non-zero, so 22 pages are ample; 4 of PPHWSP DW16-27 are
  non-zero (which ones was not printed).
- MI_MODE is saved as FEFF0000h: the stop bit is not in its mask.

Contradicted
- MQ4: HWSTAM, IMR, EMR, FORCE_TO_NONPRIV slot 0, 2B00h, 91B8h, 0D00h, 4090h and the PAT survive the reset, and B118h does
  not (the model had it survive).
- MQ11: slot 0 keeps its value across a reset. Power loss is still open.
- A write to a read-only page is dropped and the job finishes, fault register 0: no fatal fault (skl05 p.151 says otherwise).
- Status reasons of a completion carry bit 11 (814h, 818h); idle to active names context 0.

Still open
- MQ1 (does a save write the tail): given and saved are both A0h, which tells nothing.
- MQ3, MQ8, MQ9 (new memory at an old address was seen at once, not by which means), MQ10, MQ12, MQ13.
- Everything the measured chip does that was not measured is as on the usual chip.

## Kinds of chip (run.sh runs the tests on each)

- usual. A restore is already skipped whenever the manuals allow it (CCID match, nothing forced), with registers and
  translations kept; an image that changed since it was saved, in anything but Context Control, tail or timestamp, is a violation.
- tlb: only 4260h drops translations and walk cache entries (tagged by address space, so clients stay apart), busy for 500 us,
  nothing may be released or freed meanwhile. Stricter than skl05 p.147 and the PIPE_CONTROL bit allow: a failure only here is a
  core that relies on those, which the manuals permit.
- measured: the above, and what 3e92 did: values and survivors of a reset, read-only writes dropped, status pointer 7 (the
  next entry ASSUMED 0), force wake 312 us, reset 100 us, TLB 1 us, its fuses; a test that names no chip gets 3e92 revision 0.
  Power loss ASSUMED to bring the same values as a reset.
- slow: a context leaving is saved 300 us after its last command and reported 100 us later. Its image (tail excepted), global
  entries and memory are untouchable until the report. Ready for reset waits for it.

## Status pages and a client's batch

A client can put no value of its choosing into either status page: MI_STORE_DATA_INDEX and PIPE_CONTROL post-sync with store data
index or global address are NOOPs from a PPGTT batch, as are the global forms of the other MI commands (skl06 p.48-49, kbl06
p.49). MI_FLUSH_DW is not a render command. MI_REPORT_HEAD (skl02a p.985) is missing from that list and "must not be executed
from a batch"; the model lets it write the ring head into PPHWSP DW4 (ASSUMED).

## Rules the tests set that SPEC.md does not spell out

- A map that fails for lack of memory leaves the number of live allocations as it was (no table kept for later).
- An unknown revision leaves the same registers as the newest known one (SKL Ah, KBL 7, CFL 2, CML 5).

- Turns (SPEC D1): with 126 clients of 4 jobs each waiting, nobody's 2nd job finishes before everybody's 1st.
- A read-only cache invalidate is required between a context coming in and its first client batch (skl07 p.48), and a flush of
  RT, depth and DC with CS stall between the last client batch and the switch out (skl07 p.48-49, SPEC 9).
- G9Stats.jobs counts g9Submit calls; hangs counts guilty jobs.
- Map with a bit outside G9_MAP_*, or a length or address past 2^48, is G9_EINVAL. Zero pages is not tested.
- A test batch that writes another client's address may end with that client dead or with the write going to a scratch page.
- The indirect context batch is where 0572 is counted (skl16 p.17); in the ring it would not count.

## Differences accepted and counted (FACTS against manuals)

elsp-without-forcewake; tlb-mmio-while-busy; reset-without-stop; lite-restore-tail-not-advanced; submit-empty;
resume-preempted-without-force-restore; lri-force-posted; pipe-control-bit-27; write-csb-pointer / read-csb-pointer;
write-to-read-only (modelled as a fatal fault, page unchanged); mmio-context-register; tlb-invalidate-without-stall;
reset-second-gdrst: skl02c-mz p.766-767 has request and ready clear with the engine reset, F.L6 steps 7-8 [D] writes GDRST a second
time after that. Accepted once per properly asked reset, until the request is withdrawn or a list is submitted.

Image size is not accepted both ways: the model wants 22 pages mapped (skl07 p.72 table), against the 20 of skl06 p.21.

## Found in the notes

- H.7, MI_BATCH_BUFFER_START: "bit 22 second level (ignored in ring)" reads as if the bit were ignored. skl02a p.927 says the
  whole command is ignored when the bit is set in a ring.
- No other disagreement with the pages checked (descriptor, ring context table, status buffer, PIPE_CONTROL, RESET_CTRL, GDRST,
  submit port, GTT entries). The pages for FORCE_TO_NONPRIV, the fuses and the workaround volumes were not re-read.

## Not modelled (a core can be wrong here and pass)

Cache effects and write ordering (CPU flushes, post-sync and store writes are immediate), over-fetch past batches and rings,
second level batches, signal mode semaphores, preemption other than at MI_ARB_CHECK or a wait, SLM, URB, EU and sampler state,
3D state, MOCS and L3 effects, interrupt delivery, the GUnit TLB of the global table, PCI config space (bus master).

## Next run on 3e92: also record (reads, or what the core writes anyway)

1. Ring context DW 3 and DW 7 of the first, restore-inhibited image after its save; DW 7 against the tail register.
2. Around both resets: 2580h, 7014h, 7304h, 7034h, E100h-E194h, 20C0h, C800h, B020h, FORCE_TO_NONPRIV slots 1-11.
3. At start and after a sleep, before the core writes anything: 23A0h, the 12 slots, 7004h, 7300h, E4F0h, B118h, GFX_MODE.
4. Which of PPHWSP DW16-27 are non-zero; status reasons of a lite restore and of an element switch.
5. Ready-for-reset and GDRST times separately; force wake again with the chip warm.

## g9GetInfo

The model's timestamp has 36 bits and counts at the rate of A26Ch and 44074h as FACTS L17 [D] reads them (3 MHz
to 25 MHz are tried); the manuals here give no rate (GAPS 17), so this rests on one source. All ones in A26Ch, or in 44074h
with the divide logic chosen, is taken to mean "not known" (g9GetInfo says 0 Hz; ASSUMED, L17 does not say). The measured chip's
A26Ch = 4 (12 MHz) is a GUESS: the report did not print it.

## Cache tables (SPEC D14, skl05 p.154-158, kbl05 p.170-172)

Read as: LLC table entry 0 = cacheability 01b; entries 1 and 2 = 00b and 11b with target 1xb and age 11b (skl05 p.158: age "3"
stays longest); L3 entry 0 = 01b, 1 and 2 = 11b; no other bit set; every other entry equal to entry 0; LLC 62, 63 and L3 63
unchanged. ASSUMED: the LLC table's values after a reset (no manual default), and that a reset loses both tables.

Closed: L3 entry 62 (B09Ch) is written by the core now; 3e92 reads B09Ch = 00000010h.

## Render clock (SPEC D16, D17; FACTS L19-L23)

- GUESSES, on every kind of chip: 145998h = 00070917h (350, 450, 1150 MHz); a request is followed after 300 us; unasked the engine
  runs at the lowest; only A024h = 0D92h makes a request count; a command costs 100 ns at the highest clock, more below.
- Power loss clears the request and the mode; a render reset leaves them. "Applied only while awake" (L19) is not modelled.
- 3e92 printed nothing about its clock or its limits. Its second timestamp note (6.6 MHz measured against 12 MHz) is the proof's
  own doing: the time it divides by includes printing the line before (g9_proof.h, startNotes).
- Measured chip from the pictures report: all 12 slots 2094h after reset and before the first write; C800h survives a render reset,
  B020h does not; LLC entries 0-3, 62, 63 as found; 2580h 1, E100h 8040h, E188h 8038h; ready after 1 us, reset 24 us.

Open (2026-12-25): on a lost chip, g9Stop still writes A008h (the lowest step, 0A800000h). Test clock_of_a_lost_chip_is_left_alone
asks for no clock register write at all once g9Lost is true, g9Stop included.

## Completion interrupt (SPEC D19, D20; H.18; skl12 p.153-154, skl02c-al p.943-944, p.1095, skl02c-mz p.35-37)

- Open, both run: whether IMR 20A8h gates the CPU path in series with 44304h; whether a render reset clears the render halves of
  44304h-4430Ch ("Reset: soft"). Also run from firmware leftovers (44304h open, enables and pending bits set).
- ASSUMED: every status entry raises bit 8 (skl06 p.24); a second event while pending is one deep; the ISR reads 0 (pulses); a warm
  reset (power) clears everything; a message is delivered late at most, merged, or lost where a test says so.
- The display is modelled as pipe A's four registers only; the other groups behind 44200h are not.
- Seen: a job's end raises notify and then a context switch, so two events, and each mishandling of one is covered by the other;
  only a job followed by another of its client's in the same turn has one (irq_one_event_per_job).
