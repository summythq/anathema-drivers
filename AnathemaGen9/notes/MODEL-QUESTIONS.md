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
12. A client batch may run only with slots that open nothing privileged (2094h or a register it can write anyway). This forbids
    2580h, 7014h, 7304h, which FACTS L12 says another driver opens.
13. A render reset of an engine inside a batch without MI_MODE stop and idle is a violation on every chip (F.L6 observed it on KBL;
    the manual's reset text does not ask for it).
5. After a reset the status write pointer is arbitrary (F.L3 says not stated).
6. Image slots for registers F.L15 calls context registers but skl07's table does not list (7014h, 7300h, 7304h, 2580h, E1xxh, E4F0h).
7. The hardware writes PPHWSP DW16-27 at a save and the last DW of the layout table (DW 514Fh of the register state).
8. A context id equal to the running one with another LRCA is an error.
9. TLB and walk cache are cleared by: an actual context restore (skl05 p.147), 4260h, PIPE_CONTROL TLB invalidate. Not by a
   reset (kbl05 p.135), not when the restore is skipped because CCID matches.
10. The descriptor's PML4 entry format is read with 39 address bits; large pages are violations.

## Kinds of chip (run.sh runs the tests on each)

- usual. A restore is already skipped whenever the manuals allow it (CCID match, nothing forced), with registers and
  translations kept; an image that changed since it was saved, in anything but Context Control, tail or timestamp, is a violation.
- tlb: only 4260h drops translations and walk cache entries (tagged by address space, so clients stay apart), busy for 500 us,
  nothing may be released or freed meanwhile. Stricter than skl05 p.147 and the PIPE_CONTROL bit allow: a failure only here is a
  core that relies on those, which the manuals permit.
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
