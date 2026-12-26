# Open questions the manuals leave (or answer in two ways)

Second pass done over 44 volumes (22 more: apl, kbl07, bdw, chv, icl). Each item: status, then the original question.
ANSWERED = see the HARDWARE.md section; PARTLY = what is left is stated; OPEN = nothing decisive found. "Looked" says where. Order: most blocking first.

## Context and submission

1. **OPEN** What is the bit layout of the Context Control register (offset 2244h, DW 2/3 of the ring context)? Which bit inhibits
   the engine/render context restore, is there one for the resource streamer / extended state, which is "inhibit
   synchronous context switch", and is it a masked register? Needed: the first submission of every context. Looked:
   skl02c and kbl02c (no register page), skl02d, skl06 p.21-23 (names the bit only), skl07 p.57, skl03 p.20.
    -> All 44 volumes searched by register name and address (2244h): no bit layout in any generation; Gen8 and Gen11 only name the inhibit bit.
2. **PARTLY** How large is the render context image per chip and GT? skl06 p.21 says 20 pages; the skl07 table ends at DW 5150h
   (81.3 KB plus the status page) including RS and 8192 DW of URB atomic storage; CXT_SIZE's 15Eh lines (kbl02c default 0)
   excludes some parts. Which parts are written when, and what is the largest the hardware may write? Needed: allocation
   (too small corrupts memory). Looked: skl06, skl07 p.53-72, skl/kbl02c CXT_SIZE, skl03.
    -> 16.2: KBL layout equals SKL. Left: the 20-page statement against the 21.3-page table, and which parts are written when.
3. **PARTLY** Is the skl07 layout (ring context and engine context) identical on KBL, CFL, CML? Needed: initial fill and patching.
   No KBL vol07 or CFL/CML volumes exist here.
    -> 16.2: answered for KBL (identical table). CFL and CML have no vol07.
4. **PARTLY** Is CTX_TIMESTAMP/other ring context registers the only initial fill needed, and which values must the ring context's
   NOOP/LRI headers carry (the header values are listed as 1100101Bh, 11001011h, 11000001h; bit 12 meaning "force
   posted" or similar is not explained)? The DW 24h row also shows a stray "1100_1029". Looked: skl07 p.57-58, skl02a LRI.
    -> Copy the listed headers (identical on KBL, 16.2). Meaning of LRI bit 12 and the stray text stay unexplained; no volume describes it.
5. **OPEN** Context status buffer pointer (23A0h): where are the read and write pointers, is it masked, what do they hold after
   reset (value meaning "nothing written yet"), must software write the read pointer back? Needed: reading status.
   Looked: skl06 p.22-26, skl/kbl02c (no page), skl07 p.55.
    -> 16.3. Only Gen11 says anything (a read pointer selects the entry); field layout nowhere.
6. **ANSWERED** Last written status offset: HWSP layout says DW31, the context status buffer format says the low byte of QWord 7 of the
   buffer (which starting at DW16 is DW30). Which? Looked: skl02d p.285, skl06 p.26.
    -> 16.3: DW31 (Gen9 layout, Gen11 form agrees).
7. **PARTLY** After which status event may a new pending list be written (idle-to-active entry? any entry? queue-full bit clear)?
   What is the state of a list whose element is complete but whose context image is still being saved: when may the driver
   edit that image (ring tail) or free it? Is "context complete" + active-to-idle a guarantee that all its memory writes,
   including the image, are done? Looked: skl06 p.19-26, skl02c EXECLIST_STATUS, skl02d context status.
    -> 16.4 gives safe rules (tail, arbitration). Left: which event allows the next pending list, and when a completed context image may be edited or freed.
8. **PARTLY** Lite restore: if a context is resubmitted while it is just completing, what entries appear and is the new tail always
   honoured? Looked: skl02c-al p.639-640, skl06 p.24-26.
    -> 16.4: APL, BDW, CHV forbid head = tail and ask force restore for preempted contexts. Left: which status entries a lite restore racing completion produces.
9. **PARTLY** CCID / LRCA match: when a context is resubmitted after others ran, or after idle, can the hardware skip the restore and
   so keep stale registers, PDPs or translations? When must "force restore" / "force PD restore" be set (e.g. after a
   client's context memory is reused at the same global address)? Looked: skl02d p.132, skl02c CCID.
    -> 16.4: force restore / force PD restore are the defined way. Left: whether a context switch without them can keep stale state.
10. **PARTLY** Restrictions on global addresses of context images, status pages and rings (reserved ranges at the top of the global
    space, over-fetch past the end of a ring, maximum fill of a ring, head/tail cacheline rules)? Looked: skl02c ring
    registers, skl02d descriptor, skl06, skl05 p.89.
    -> 16.4 (head != tail), skl02c ring pages (GGTT, address bits 31:29 zero). Left: maximum fill, over-fetch past the ring, reserved global ranges.

## Power, reset, hangs, stop

11. **PARTLY** Force wake: which bit of the request/ack registers may a driver use, what do the other bits belong to, is there a
    release acknowledgement, time limit, or a thread-status/C6-exit wait afterwards? A278h has no register page. Same
    for A188h/130044h: needed at all, and for which of the registers used here (941Ch is in the range both render and
    media must be awake for; 4000h-4FFFh, 9120h/9134h, B404h fall under "all others")? Looked: skl13 p.4, skl02c-al p.569,
    130044h page, GTFORCEAWAKE; kbl13 has no table.
    -> 16.1: Gen8 protocol for A188h; same write-mask convention on D84h. Left: which bit is free on Gen9, A278h protocol statement, time limits, C6 thread-status wait, which domain covers ranges not listed.
12. **PARTLY** Reset timing: how long to wait for "ready for reset" and for GDRST bit 1 to clear? If the engine never reports ready,
    may GDRST be written anyway? Is stopping the rings (MI_MODE bit 8) required first? Looked: skl02c RESET_CTRL, GDRST,
    MI_MODE; skl16; kbl16.
    -> 16.5: stop rings before reset (Gen8 only). Left: time limits and what to do when not ready.
13. **PARTLY** Which render registers lose their values in a render reset (GFX_MODE, HWS_PGA, IMR/EMR, status buffer pointers,
    MOCS, L3CNTLREG, 7004h, 7300h, B118h, FORCE_TO_NONPRIV, PAT, 4094h, R_PWR_CLK_STATE)? Needed: reinit after a hang.
    Looked: skl02c GDRST, kbl05 p.135, register pages.
    -> 16.5: FORCE_TO_NONPRIV is global and power-context saved. Left: every other register.
14. **PARTLY** After a reset that does not complete, or for stop(): what guarantees the engine makes no more memory accesses? Is there
    an engine-level or GT-level disable that can be done with register and GGTT writes only? (The PCI bus master bit is not
    reachable through register access as specified.) Does a context that completed stay resident and able to access its
    memory? Looked: skl06, skl02c PCI Command, GFX_MODE, RESET_CTRL.
    -> 16.5: PCI command mirror 912Ch exists. Left: whether it controls anything, and what guarantees no further memory access.
15. **PARTLY** Is there a full-GT reset consequence for display (GDRST bit 0, needed by workaround 0803)? Out of spec, but decides
    whether it may be used. Looked: skl02c GDRST.
    -> 16.5: GDRST bit 0 is defined as render, media, blitter. Effects on a running display are not described either way.
16. **OPEN** Hang detection: which registers show progress inside a draw or a GPGPU walker (instruction-done style registers), and
    what does IPEHR contain for render? Looked: all 02c pages by name (none found), skl07 p.58.
    -> No instruction-done style register in any Gen9, Gen8 or Gen11 volume here.
17. **OPEN** What is the duration of one TIMESTAMP tick on each chip? ("Timestamp Bases" in a power management chapter that is in no
    volume here.) Only needed if GPU time is used.
    -> Unit still missing. A shader message reports 1/4 ns and 1.024 us fields (kbl07 p.342-343), not the register tick. Not needed for SPEC (the caller supplies time).

## Memory

18. **OPEN** TLB invalidation for unmap: may 4260h be used while the engine is running another context (its page says the pipeline
    must be flushed and without memory accesses)? How long can it take? Does it also drop PML4/PDP/PD walk caches and the
    HDC mini-TLB? Is PIPE_CONTROL TLB invalidate equivalent? Needed: the unmap-finished guarantee. Looked: skl05 p.136-151,
    skl02c-mz p.741, skl02a PIPE_CONTROL, kbl05 p.134-135.
    -> Gen8 and Gen11 repeat the same text; GFX_FLSH (16.6) concerns the GUNIT only.
19. **OPEN** When is a context switch guaranteed to leave no translation of the previous context (same or different LRCA/context
    id, lite restore, idle and back)? "Context switch has to invalidate" is stated without conditions. Looked: skl05 p.147.
    -> Same text in all generations.
20. **ANSWERED** In 48-bit legacy mode, must the TLB or walk caches be invalidated after adding pages or new tables (entries that were
    not present may be cached)? The "transparent" statement is made for 32-bit legacy. Looked: kbl05 p.134, p.140, p.148.
    -> 16.7 [G9]: Present 0->1 needs no invalidation; removals do.
21. **PARTLY** Does the hardware enforce a leaf PTE's R/W = 0 for every render-engine writer (render/depth caches, data port, command
    streamer post-syncs), and what happens on such a write: dropped, fault, hang? Looked: skl05 p.105-110, p.149-152.
    -> 16.7: write-permission fault exists and is fatal in legacy mode. Left: that every writer (render and depth cache, command streamer) is checked.
22. **PARTLY** Over-fetch beyond mapped memory: one page after a batch is named; what do vertex fetch, sampler, instruction fetch and
    the command streamer need, and is a driver-provided scratch page at all non-present addresses needed to avoid hangs?
    Looked: skl02a MI_BATCH_BUFFER_START, skl05.
    -> 16.7: padding and over-fetch rules; batch page (section 7). Left: instruction and vertex fetch distances. A scratch page is a driver choice.
23. **OPEN** How do PTE bits PWT, PCD, PAT select one of the private PAT entries (index formula), what is in the PAT registers after
    reset, and which entry format is right: "PAT Index" (1:0 type with 0 = uncacheable, 3:2 target, 5:4 age, 9:8 class) or
    "Private PAT" (8 bits per entry)? How many registers: 40E0h/40E4h, 40E8h, 40ECh? Needed: cached vs uncached mappings.
    Looked: skl02c-mz p.525-527, p.663-664, skl05 p.103-159, kbl05.
    -> Gen8 (bdw05 p.34, p.55) says PAT, PCD, PWT are the index; the combining formula is in no volume.
24. **PARTLY** With DMA memory write-back cached on the CPU: which settings make GPU reads and writes coherent (PTE/PAT choice,
    nothing at all on parts with a shared LLC, or cache flushes by the CPU) for batches, page tables, rings, context
    images, status pages? GGTT entries show no memory type; the ring page says its pages must map to "main memory
    (uncached)". Looked: skl05 p.89, p.141-163, skl02c ring start, skl06 p.43.
    -> 16.8: MM vs SM address types. Left: which one the entries of these chips produce.
25. **PARTLY** After writing GGTT entries, is a posting read or a flush register needed before the engine uses them, and are GGTT
    translations used by the engine invalidated by the snoop alone? Looked: skl02c-al p.922, skl05 p.89.
    -> 16.6: GFX_FLSH_CNT 101008h (APL; CHV, ICL agree). Left: posting read requirement, and confirmation for Core parts.
26. **PARTLY** How are GGC and stolen base to be read through MMIO only? The mirror at 9094h describes mode-select values differently
    (1h-4h reserved, 5h-Dh) from config 50h; is there a MMIO mirror of the config words? Needed: GGTT size. Looked:
    skl02c-al p.759, skl02c-mz p.434-437.
    -> 16.6: MMIO mirrors 9094h (SKL) and 108040h (APL). Left: the differing value tables; which mirror each chip implements.
27. **OPEN** Which global addresses has firmware/display already in use, and what guard is needed after the display's part (the
    command streamer and others over-fetch)? Looked: skl05, skl12 (search for GTT and stolen only).
    -> Not stated; SPEC lets the caller give the boundary. Guard size behind it unknown.

## Isolation between clients

28. **PARTLY** How is EU register file (GRF), flag/ARF and thread state cleared between clients? No statement found that hardware does it.
    The KBL register volume has EU_GRF_CLEAR (E550h, listed RO, no description, kbl02c-al p.591) that the SKL volumes
    lack: what does it do, how is it triggered, which chips have it? If a kernel must be run: the exact command sequence and shader per GT. Needed:
    SPEC 9 (CVE-2019-14615). Looked: skl07 (GRF, SIP, payload sections), skl16, kbl16, skl02a.
    -> SCRUB.md gives commands, payload, encoding (from the manuals) and the placement strategy (inference). Left: no statement that all hardware threads are reached; EU_GRF_CLEAR undocumented.
29. **PARTLY** How are SLM and URB contents removed (only by running shaders that write them?), and does turning SLM mode or changing
    the L3 split zero anything? Looked: skl07 p.746-753.
    -> SCRUB.md: URB has a command (3DSTATE_URB_CLEAR); SLM needs a kernel (encoding given). No automatic clearing exists.
30. **OPEN** Are sampler caches, data port / HDC buffers and L3 data fully cleared or only tagged invalid by the PIPE_CONTROL bits
    (data still readable through SLM/URB remapping after a mode change)? Looked: skl07 p.48-53, p.746-749.
    -> No statement found.
31. **PARTLY** Which user-writable registers are not saved per context? In the image list B118h, 2B00h, 91B8-91C4h are absent: is that
    right, what are their reset/safe values, and does a client's value affect others (B118h is L3 control)? Looked: skl06
    p.45-47, skl07 p.58-72.
    -> 16.9: B118h resets to 40400000h. Left: 2B00h, 91B8-91C4h values and whether they matter.
32. **ANSWERED** FORCE_TO_NONPRIV appears in the power context list but not the render context list: is it per context or global?
    Default 2094h for all 12? Looked: skl07 p.55-72, skl02c-al p.674.
    -> 16.5: global registers, privileged, power-context saved.
33. **PARTLY** Restore inhibit leaves the previous context's registers in place: is there a documented way to force default values
    for a new client's first run (null/golden state list and reset values)? Looked: skl06 p.23, skl07.
    -> Golden-context method (section 4). Left: a documented list of reset values / null state; the first golden context itself inherits what firmware left.

## Initialisation and configuration

34. **PARTLY** The required order of engine initialisation in execlist mode, and what firmware may have left behind (GFX_MODE says to
    change execlist enable only after a full reset: is that needed at start?). Looked: skl06, skl02c GFX_MODE, ring pages.
    -> 16.1, 16.4: force wake around ELSP writes (CHV only). Left: order, and firmware leftovers.
35. **ANSWERED** Recommended L3CNTLREG value per GT for a 3D/GPGPU client, and is the reset value 0 usable? Page shows default 0 but
    field defaults 30h. Looked: skl02c-al p.1103, skl07 p.746-749.
    -> 16.9: values derived by arithmetic from the Gen9 table and field sizes (GT2 60000060h); GT1 and GT4 per-way size not given.
36. **PARTLY** R_PWR_CLK_STATE: must it be filled (enable bit) on GT2; what are the subslice count fields (the format page shows
    nothing between bits 14 and 8); which value for GT3/GT4 and for fused parts? Looked: skl02d p.409-410, skl02c-mz p.639.
    -> 16.9: subslice fields (APL). Left: values for GT3/GT4 Core parts and fused parts.
37. **OPEN** Fuses: is the subslice disable field (9120h bits 23:20) the same for every slice; where is the "project specific table"
    of SKU and slice values; EU disable 2 top byte is labelled "Slice1 - Subslice3". Looked: skl02c-mz p.423-429, skl04.
    -> No per-slice statement for Gen9 and no SKU table found (Gen8 FUSE2 has another layout).

## Commands

38. **PARTLY** PIPE_CONTROL: the manual calls an argument-less one invalid but asks for one before VF invalidate. Which "HDC flush"
    bit is meant by the L3 and R_PWR_CLK_STATE notes (the SKL command page has only DC Flush)? Is a CS stall alone, without
    another bit, legal (table says no restrictions)? Looked: skl02a p.1057-1064, skl07 p.48-53, p.747.
    -> L3 pages in kbl07 repeat "HDC flush"; no bit by that name in the Gen9 command; CS stall has "no restrictions" (kbl07 p.53). The empty-pipe-control contradiction stays.
39. **ANSWERED** MI_BATCH_BUFFER_START from the ring with the PPGTT bit: does the batch keep running with the privilege of a user batch
    in all respects when it chains, predicates or uses second level (SBB_STATE) buffers left by another client? Looked:
    skl02a p.926-930, skl06 p.48.
    -> Section 7: a child of a PPGTT batch can only be PPGTT; SBB_STATE reset is only needed for privileged second-level batches.

## Workarounds and chips

40. **OPEN** Which workarounds and steppings apply to CFL, CML (incl. the WHL-stepping ids 9B41/9B21)? No vol16 for them; only
    "CFL baseline = KBL R G0" plus unnamed ECOs, and CML GT versions "CFL C0/E0/F0". Looked: cfl01, cml01, skl16, kbl16.
    -> No CFL/CML workaround volume among the new ones.
41. **OPEN** Does "SIWA_FROM_x" / "UNTIL_x" include stepping x? Which PCI revision ids are A0, B0, ... (volumes give only the
    revisions of shipped parts)? Looked: skl16, kbl16, skl04, kbl04, cfl01.
    -> No definition of the FROM/UNTIL boundaries found.
42. **PARTLY** Register and bit for: disabling mid-thread preemption (0551), sampler power bypass (0831), "Disable Gather at Set
    Shader Common Slice" (indirect context note), "4AAC flush" (0800/0808); and the meaning of register 7300h (no page).
    Looked: skl02c, kbl02c by address and name.
    -> 16.10: sampler bypass register (Gen8 only), 4AACh (Gen11). Left: mid-thread preemption value, gather-reset register.
43. **PARTLY** 0540 (bit 5 of 7300h, SKL) is not in kbl16, which has 0550 (bit 4, until D0) instead: does 0540 apply to KBL and later?
    Looked: skl16 p.16, kbl16 p.5.
    -> 16.10: Gen8 has both bits; APL lists neither. Left: whether bit 5 is wanted on KBL and later.
44. **OPEN** Device ids for Amber Lake, and any Whiskey Lake ids other than 9B41/9B21 (cml01 tags only those "WHL V0"; CFL's 3EAx
    rows are not named Whiskey Lake). Looked: cfl01, cml01, kbl04, skl04.
    -> The new volumes are other families.

## Clock, power and throughput (third pass)

45. **OPEN** Which registers request and report the render frequency on Gen9, in which unit, and what enables them? Only
    Broadwell/Cherryview describe A008h/A01Ch/A024h (HARDWARE 17.1); SKL, KBL, APL volumes list nothing at A000h-AFFFh.
46. **OPEN** Where are the lowest, efficient and highest ratios of a given part (graphics MMIO or the 140000h-147FFFh
    alias)? No volume lists them.
47. **OPEN** What clock does the render engine get when no request is ever made, and what does firmware usually leave?
48. **OPEN** How is the ring / last-level-cache clock coupled to the GT clock, and can or must the driver influence it?
49. **PARTLY** Do PAT entries with cache target 00 keep PPGTT write-back pages out of the LLC on parts without eDRAM, and
    what value does the hardware want? The entry format is given (apl-vol02b p.1067); the effect on such parts is not.
    (This also narrows 23: the entry format is known, the index formula is not.)
50. **OPEN** Is 04A30h bit 31 valid on SKL/KBL/CFL/CML? Memory views say set it, the register page says reserved.
51. **OPEN** Which other register settings does a driver need for full throughput (none beyond 17.7 found)?

## For the Linux reader

Only what is still open and needed for SPEC.md. Answer per chip family and stepping where it differs.

L1 (from 1). What is the layout of the context control value in the ring context: every bit a driver sets for a context's
    first submission and for later ones, and whether writes to it are masked?
L2 (2). How many bytes must be allocated for a render context image, and does the amount differ by GT or family?
L3 (5). What are the fields of the context status buffer pointer register, their values after a reset, and what must
    software write to it?
L4 (7, 8, 9). When may a new execlist be written after an earlier one, and at what point is a context's memory (image,
    ring, address space) no longer touched by the hardware? Which descriptor bits or other steps are used when a context
    is resubmitted or its memory is reused?
L5 (11, 34). For force wake on these chips: which request and acknowledge registers and bits, what time limits, any wait
    needed after wake before registers are read, and which registers used in HARDWARE.md need which domain?
L6 (12, 13). What is the full sequence for resetting the render engine alone, with its time limits, the handling of an
    engine that never reports ready, and the list of registers that must be written again afterwards?
L7 (14). What is done to make sure the device reaches no system memory any more when the engine is stopped, or when a
    reset fails?
L8 (16). Which registers are read to decide whether a running job is making progress?
L9 (18, 19, 25). What is done so that no translation of an unmapped page can be used any more (per client, engine
    running or idle), and after writing global page table entries?
L10 (23, 24). Which page table bits and PAT settings give cached-coherent and uncached mappings, for per-process and
    global tables, with memory that the CPU keeps write-back cached? Do rings, context images, page tables or batches need
    CPU cache flushes?
L11 (27). Which parts of the global address space must be left alone or padded (beyond the display's part), and what
    lies behind the last used entry?
L12 (28, 30, 31). What does a driver do between clients so that registers, EU registers, shared local memory, URB,
    sampler and data-port buffers and L3 contents do not reach the next one, including the exact command stream and any
    kernel, per GT? Which user-writable registers are restored by hand?
L13 (33). How is the initial register state of a new client's context produced?
L14 (35, 36, 37). Which values are given to the L3 configuration and the power clock state register for each GT, and how
    are enabled slices and subslices determined?
L15 (40, 41, 42, 43). Which workarounds for the render engine and memory apply to CFL, WHL, AML and CML by stepping,
    and which registers and values implement: mid-thread preemption control, sampler power bypass, the gather reset in the
    indirect context, and the two settings in register 7300h?
L16 (44). Which PCI device ids belong to Amber Lake and Whiskey Lake, with their GT level?
L17 (17). At what frequency does the render engine's timestamp (2358h) count on each of these chips, and how is it found at run time?
L18. What is register 20D8h on these chips, and which of its bits can be changed without harm while the 3D pipeline is idle?

L19 (45, 47). On these chips, what does a driver write and read to get and to observe a render frequency: registers,
    fields, units, order, any enable or mode registers, and whether force wake must be held?
L20 (46). From where are the frequency limits of a part read, and how are the values decoded?
L21 (48). Does anything have to be done about the ring or last-level-cache clock for render throughput?
L22 (17.3, 17.5 of HARDWARE). If hardware-driven frequency selection and render standby are used, which thresholds,
    intervals and enable values are programmed, and must any of them be disabled around submission or reset?
L23 (49, 50, 51). Which values are written for the PAT entries, and which other registers are changed from their reset
    values for rendering performance, per chip?

