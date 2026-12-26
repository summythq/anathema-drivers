# Facts for the gaps L1 to L23

Upstream Linux tag v7.4, all files of that one tag.

How sure each fact is:

| Mark | Meaning |
|---|---|
| [M] | also stated in Intel's manuals (HARDWARE.md) |
| [WA name] | a workaround, with its name |
| [D] | only what this driver does; not shown to be required |

"Gen9" below means SKL, KBL, AML, CFL, WHL and CML. "Differs" marks a disagreement with the manuals.

## L1. Context Control (2244h) in the ring context

It is a masked register: bits 31:16 enable writing bits 15:0. [D]

| Bit | Meaning | Value the driver gives |
|---|---|---|
| 0 | engine context restore inhibit | 1 on a first run with no prepared image, else 0 |
| 1 | resource streamer context enable | 0 |
| 2 | engine context save inhibit | 0 |
| 3 | inhibit synchronous context switch | 1 |

So the dword (ring context DW 03h) is 000F0009h for a first run with restore inhibited, and 000F0008h for a context started from a prepared image. [D]

- The driver writes this dword only when it builds or rebuilds an image. Later submissions leave whatever the hardware saved. [D]
- The source does not say what the hardware saves back into this dword.
- The other ring context dword it sets then: BB_OFFSET (2158h, value at DW 65h) = 0, and CTX_TIMESTAMP (DW 23h) = the accumulated value. [D]
- LRI header bit 12 is "force posted" for the register writes. The first two ring context headers have it (1100101Bh, 11001011h), the third does not (11000001h), the engine state header at DW 51h has it. [D]
- In the initial image of a context with restore inhibited, the driver puts MI_BATCH_BUFFER_END (05000000h) after the last register list it lays out, at DW AAh from the ring context start. [D]
- MI_MODE is at DW 54h (value DW 55h). Before (re)submitting an image, the driver makes that value clear the stop-rings bit: mask bit 24 set, bit 8 clear. A context saved after the parser was stopped may otherwise carry the stop bit. [D]

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 49-106, 330-412, 841-866, 913-958
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_regs.h, lines 181-186
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gpu_commands.h, lines 155-160

## L2. Size of the render context image

- 22 pages of 4 KB (90112 bytes) in the global address space, the per-process status page included. [D]
- The same for every Gen9 family and every GT. [D]
- Page 0 is the per-process status page. The ring context starts at byte 4096. [M]
- Differs: skl06 p.21 says 20 pages. HARDWARE.md derives at least 21.3 pages from the layout table. The driver allocates 22.
- Which parts the hardware writes when, and the largest write it can make, are not stated.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_cs.c, lines 46-51, 274-342
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 1074-1119

## L3. Context status buffer pointer (CTXT_ST_PTR, 23A0h)

| Bits | Content |
|---|---|
| 2:0 | write pointer: index 0..5 of the entry written last |
| 10:8 | read pointer |
| 31:16 | write mask for 15:0 |

- Before first use, after every engine or GT reset, and after sleep, the driver sets both pointers to 5 (the last entry): write FFFF0505h, then read it back. The next entry the hardware writes is then entry 0. [D]
- The value the register has after a reset is not stated. The driver does not rely on it.
- At the same time it sets DW31 of the global status page to 5 and fills the six entries (DW16-27) with all ones. Then it writes 23A0h a second time. [D]
- While running, the driver never writes 23A0h again. It keeps its read position in software. [D] Differs: skl06 p.26 says software sets the read pointer to the write pointer after reading.
- The write pointer is read from global status page DW31, not from the register. [M for DW31]
- Read DW31 first, then a read barrier, then the entries.
- The driver overwrites each consumed entry with all ones. If it finds all ones in an entry the pointer says is new, it waits up to 10 us and then reads the register copy at 2370h + 8 * index. This guard was added for Ice Lake and Tiger Lake. [D]
- After draining, it flushes the CPU cache lines of the entry area. [D]

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc_reg.h, lines 43-66
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_execlists_submission.c, lines 1742-1798, 1807-1975, 2797-2837
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine.h, lines 200-205

## L4. Next execlist, and when context memory is free

### When to write the next list

- At most one list is unacknowledged at a time. [M]
- A list counts as taken over when a status entry has bit 0 (idle to active) or bit 1 (preempted) set. Only then is another written. [D]
- Every other entry means: the first still running element of the current list has finished. [D]
- Element 1 is written first, then element 0, high dword before low dword each. An unused element is all zero. [M]
- The two elements are never the same context and never carry the same context id. [M]
- CPU writes to the image and ring are made visible (write barrier) before the port write. [D]

### Resubmitting a running context (lite restore)

- The tail must move forward on every resubmission. [WA WaIdleLiteRestore, BDW and SKL]
- To make sure it can, each job ends with a spare MI_ARB_CHECK plus MI_NOOP past the tail that is first submitted. A resubmission moves the tail over them. [WA WaIdleLiteRestore]
- If the new tail would be equal to or behind the previous one, the driver sets force restore (descriptor bit 2). [D]
- A lite restore is reported with bit 15 together with bit 1. [M]

### Descriptor

- Fixed bits: valid (0), addressing mode 11b (bits 4:3), privilege access (bit 8). Fault handling 00b. [M]
- Force restore (bit 2) is set on the first submission after the image was (re)placed in the global address space or rebuilt, then cleared. [D]
- Force PD restore (bit 1) is never used. [D]
- The context id only has to differ between contexts that are in hardware at the same time. The driver takes a small number (1 and up) from a free pool and puts it at descriptor bit 37. The number is returned when the status buffer shows the context has left. [D]

### When memory is no longer touched

- A status entry saying complete or switched out is not enough for the driver to free a context image, its ring or its address space. [D]
- It frees them only after a later job in a different context, the driver's own permanent idle context, has completed. That job's completion proves the earlier context was saved. [D]
- So before going idle the driver always submits one job in that idle context. [D]
- Editing the ring tail of a running context's image is done (lite restore). Other edits of an image are made only while it is not in hardware. [D]
- No manual rule for this was found.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_execlists_submission.c, lines 150-160, 472-525, 672-731, 905-931, 1736-1740, 1896-1975, 2420-2476
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_pm.c, lines 151-243
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen8_engine_cs.c, lines 611-626
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 1521-1574
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.h, lines 75-108

## L5. Force wake

### Registers

| Domain | Request | Acknowledge |
|---|---|---|
| GT ("blitter", all others) | A188h | 130044h |
| media | A270h | 0D88h |
| render | A278h | 0D84h |

- All three request registers are masked: bits 31:16 enable 15:0. [D]
- The driver's bit is bit 0: set = 00010001h, release = 00010000h. [D]
- Bit 15 is a spare bit used only for the recovery below. [WA]
- At start and after sleep, clear every bit of each request register: FFFF0000h. [WA WaRsClearFWBitsAtReset]

### Order and time limits

1. Wait until acknowledge bit 0 reads 0.
2. Write the set value.
3. Wait until acknowledge bit 0 reads 1.

When several domains are needed, do steps 1 and 2 for all, then step 3 for all. Each wait is limited to 50 ms. [D] An acknowledge register reading FFFFFFFFh means MMIO no longer works. [D]

Release: write the release value. The driver does not wait for the acknowledge to drop. The next acquire does that in step 1. [D]

### Recovery when a wait times out [WA WaRsForcewakeAddDelayForAck; all Gen9, also later chips]

Repeat up to 10 passes, pass counting from 1:
1. Wait for acknowledge bit 15 to be 0.
2. Set request bit 15 (80008000h).
3. Delay 10 us times the pass number.
4. Wait for acknowledge bit 15 to be 1.
5. Note whether acknowledge bit 0 now has the wanted value.
6. Clear request bit 15 (80000000h).

Stop once step 5 succeeded. If it never does, wait for bit 0 once more as usual.

- No extra wait (thread status or C6 exit) is done on Gen9 after the acknowledge. [D]

### Which domain

| Domain to hold | Offset ranges |
|---|---|
| render | 2000-26FF, 3000-3FFF, 5200-7FFF, 8140-815F, 8300-84FF, 8C00-8CFF, B000-B47F, E000-E8FF, 24400-247FF |
| media | 8130-813F, 8800-89FF, D000-D7FF, 12000-13FFF, 1A000-1E9FF, 30000-3FFFF |
| render and media | 9400-97FF |
| none | 0B00-1FFF, 40000 and above (101008h, 130044h) |
| GT | every other offset below 40000 |

Differs slightly from skl13 p.4: the manual lists 9400-97FF as replicated and also lists 94D0-951C and 9520-956C as render and 9480-94CC as media. The driver wakes both for the whole 9400-97FF block.

For registers in HARDWARE.md:

| Registers | Domain |
|---|---|
| 0D00h, 0D84h, 0D88h, 0FDCh | none |
| 20xx-25xx (2030h-23A8h, 24D0h) | render |
| 4080h-4DFFh (4090h, 4094h, 40E0h, 4260h, 4AB0h, 4AB8h, 4DD4h) | GT |
| 5200h-7FFFh (7004h, 7034h, 7300h) | render |
| 9120h-913Ch | GT |
| 9400h-97FFh (940Ch, 941Ch, 9430h) | render and media |
| B004h-B11Ch | render |
| E100h-E4F0h | render |

### During engine work

- Engine initialisation and reset are done with all three domains held. [D]
- On these chips the driver writes the four submit port dwords without requesting force wake for them. [D] Differs: the CHV manual asks for force wake around the port writes (HARDWARE 16.1).

Source: Linux v7.4, drivers/gpu/drm/i915/intel_uncore.c, lines 43, 139-152, 162-343, 613-637, 1289-1322, 2231-2242
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_regs.h, lines 54-59, 864-911, 1496-1500
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_execlists_submission.c, lines 723-733, 2921-2927, 3545-3560

## L6. Reset of the render engine alone

### Sequence

| Step | Action | Limit |
|---|---|---|
| 1 | hold all force wake domains | L5 |
| 2 | stop the parser: MI_MODE (209Ch) = 01000100h | |
| 3 | wait for MI_MODE bit 9 (idle) | 1 ms busy, then up to 100 ms sleeping |
| 4 | read 209Ch once more, to push the engine's memory writes out | |
| 5 | read the context id of the element in hardware: EXECLIST_STATUS high dword (2238h) | |
| 6 | RESET_CTRL (20D0h): if bit 1 (ready) is not already set, write 00010001h and wait for bit 1 | 700 us |
| 7 | GDRST (941Ch) = 00000002h, wait for bit 1 to read 0 | 2 ms |
| 8 | do step 7 a second time | 2 ms |
| 9 | delay 50 us | |
| 10 | RESET_CTRL = 00010000h (always, also after a failure) | |
| 11 | bring the engine up again (below), then MI_MODE = 01000000h | |

- Steps 2 and 3: if the idle bit never comes but ring head (2034h bits 20:2) equals tail (2030h), the driver treats it as stopped. A timeout does not abort the reset. [D]
- The 100 ms wait of step 3 is used only where the driver may sleep. Otherwise only the 1 ms. [D]
- Stopping before reset: on KBL a reset while a batch is progressing can hang the whole system, even with "ready" acknowledged. [D, stated as observed]
- Step 8 is done because engine state was seen still changing after the first acknowledge. [D]
- RESET_CTRL bit 2 reads as "catastrophic error". If set, the driver writes 00040004h instead of the request, and waits for bit 2 to clear (700 us). [D]

### Engine that never reports ready

- On the first try the driver does not write GDRST. It clears the request and reports failure. [D]
- It then escalates to a full GT reset (GDRST bit 0 = 1). That is tried up to 3 times. From the second try on, GDRST is written even without "ready". This risks corrupt contexts, and on KBL a system hang. [D]
- If that still fails, the driver waits 10, 20, 30 ms between up to 3 more attempts, then gives the GPU up for good. [D]

### What is written again after an engine reset [D]

The driver treats engine registers as back at their defaults.

| Register | Content |
|---|---|
| the engine workaround registers of L15 marked "engine" | by MMIO |
| 24D0h-24FCh (12 FORCE_TO_NONPRIV) | allowed registers; unused slots = 2094h |
| C800h-C8FCh, B020h-B09Ch | MOCS tables |
| 23A0h plus status page | as in L3 |
| HWSTAM 2098h | FFFFFFFFh |
| GFX_MODE 229Ch | 80008000h (execlist enable) |
| MI_MODE 209Ch | 01000000h (parser runs) |
| HWS_PGA 2080h | status page address, then read it back |
| EMR 20B4h | FFFFFFFFh |
| EIR 20B0h | FFFFFFFFh (clear) |
| ESR 20B8h | read; if non zero, reset again |
| EMR 20B4h | FFFFFFFEh (only the instruction error reports) |

- After a full GT reset, also the GT registers of L15 marked "GT". [D]
- The driver unmasks only the instruction error. The privilege violation bit is left masked (it fires for harmless cases). [M]
- When it records an error before a reset, it also writes 0 to 2064h and EIR, and clears FAULT_REG (4094h) bit 0. After sleep it clears FAULT_REG too. [D]

### The contexts

- The context that was in hardware at reset may have a corrupt image, even if it had finished. [D]
- The driver rebuilds that image's ring start, head, tail and control, and clears the saved stop bit (L1). It sets head past the guilty job, or back to the start of an unfinished innocent one, and submits with force restore. [D]
- Every job begins with a TLB and read-only cache invalidation (L9), which covers the first job after the reset. [D]

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_reset.c, lines 268-318, 562-665, 766-795, 1331-1378, 1497-1502
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_cs.c, lines 1573-1579, 1624-1697
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_execlists_submission.c, lines 2878-2943, 2958-2998, 3017-3092
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt.c, lines 246-301

## L7. No more memory access after stop or a failed reset

Stop, sleep and removal, in order [D]:
1. Wait for all jobs, ending in the driver's idle context. On timeout, cancel: reset all engines and give up the GPU.
2. For sleep that removes power, and for removal: reset the engines (GDRST bit 0) and reset the status buffer pointers. Removal resets once more at the very end.
3. The driver turns the PCI device off through the operating system only when start-up fails, and puts it in D3hot on a graphics-switching suspend. Otherwise PCI power handling is left to the operating system.

- The full GT reset on Gen9 is treated as leaving the display alone. [D]
- The driver writes no register that switches off bus mastering itself (neither PCI command nor its mirror 912Ch).
- When a reset fails, the driver stops submitting and rejects new work. It does nothing more to block memory access, and it does not keep the memory reserved. So the source gives no guarantee here. This question is not settled.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_pm.c, lines 161-218, 298-382
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_reset.c, lines 969-1015
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt.c, lines 654-660, 790-820
Source: Linux v7.4, drivers/gpu/drm/i915/i915_driver.c, lines 813-931, 1017-1040, 1109-1145, 1169-1195

## L8. Is a job making progress?

- The driver reads no progress register to decide that. [D]
- It uses preemption. Every 2500 ms it submits an empty job of the lowest priority, and raises its priority step by step while it is not done. When a submitted higher priority context does not take over within 640 ms (7500 ms on compute engines, which Gen9 lacks), the engine is reset. A job still unfinished at the final step is reset too. [D]
- A separate overall limit per job is 20 s. [D]
- A job that yields at preemption points but never ends is caught only by the 20 s limit. [D]

Registers it dumps after a hang, for diagnosis only:

| Offset | Content |
|---|---|
| 2030h, 2034h | ring tail, ring head |
| 205Ch:2074h | ACTHD, 64 bit |
| 2064h | instruction parser error information |
| 2068h | IPEHR |
| 206Ch | instruction done bits of the command streamer and front end |
| 2140h, 2168h | batch head |
| 7100h | instruction done, common slice |
| E160h | instruction done, sampler, per subslice |
| E164h | instruction done, row, per subslice |

- The last two are read once per enabled slice and subslice, steered with 0FDCh (L14). [D]
- The bit meanings of the instruction done registers are not used and not given.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_heartbeat.c, lines 139-243
Source: Linux v7.4, drivers/gpu/drm/i915/Kconfig.profile, lines 1-139
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_cs.c, lines 1581-1595, 1769-1838
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_regs.h, lines 56-66, 108-116

## L9. No stale translations

### Per-process tables

1. A removed page is not made non-present. Its entry is pointed at a read-only scratch page. A removed table's entry points at a scratch table. [D]
2. The CPU cache lines of each changed entry are flushed. [D]
3. Before the pages are given back: write 1 to the render TLB control register 4260h, then wait for bit 0 to read 0. [D, M for the register]
4. The wait is 100 us busy, then up to 4 ms. A timeout is only logged. [D]
5. Force wake all domains around it. Do not let it overlap a GT reset. [D]

- Step 3 is done while the engine may be running another context, without any pipeline flush first. Differs: skl02c-mz p.741 asks for a flushed pipeline with no memory accesses outstanding.
- Step 3 is skipped when the engine is idle and parked (only the driver's idle context loaded). [D]
- Independently, every job starts with a PIPE_CONTROL with CS stall and TLB invalidate, and ends with another TLB invalidate. [D]
- The order on Gen9 at the start of a job: first a PIPE_CONTROL with all flags zero, then one with CS stall (bit 20), TLB invalidate (18), instruction (11), texture (10), VF (4), constant (3), state (2) invalidates, post-sync write immediate (14) with store data index (21) into the per-process status page, byte offset D0h. [D; the zero one before VF invalidate is M]
- KBL before stepping C0 only: put a PIPE_CONTROL with DC flush after the zero one, and a CS stall only one after the invalidating one. [WA WaForGAMHang]
- Adding pages needs no explicit invalidation beyond the start-of-job one. [D]
- Whether walk caches and the data port's small TLB are covered by 4260h is not stated.

### Global table

- After writing global entries, write 00000001h to GFX_FLSH_CNT, 101008h. On the Core chips the entries are written through a write-combined mapping, and this uncached write also pushes them out. [D]
- No posting read follows there. [D]

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_tlb.c, lines 20-111
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_cs.c, lines 1130-1242
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen8_engine_cs.c, lines 15-79
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ggtt.c, lines 200-230
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen8_ppgtt.c, lines 236-300, 826-890

## L10. Memory types with write-back DMA memory

### Selecting a PAT entry

Index = 4 * PAT (bit 7) + 2 * PCD (bit 4) + PWT (bit 3). [D; bdw05 names the three bits as the index]

### PAT registers

One byte per entry, entry 0 lowest: 40E0h holds entries 0-3, 40E4h entries 4-7. Byte: bits 1:0 type (0 UC, 1 WC, 2 WT, 3 WB), bits 3:2 target (0 eLLC, 1 LLC, 2 and 3 both), bits 5:4 age.

| Entry | Byte | Type |
|---|---|---|
| 0 | 07h | WB, LLC |
| 1 | 09h | WC, both |
| 2 | 03h | WB, target 00 (the driver calls this an eLLC override) |
| 3 | 00h | UC |
| 4 | 0Bh | WB, both, age 0 |
| 5 | 1Bh | WB, both, age 1 |
| 6 | 2Bh | WB, both, age 2 |
| 7 | 3Bh | WB, both, age 3 |

So 40E0h = 00030907h and 40E4h = 3B2B1B0Bh, written at initialisation and after sleep. [D]

### Per-process entries

| Use | PAT, PCD, PWT | Entry |
|---|---|---|
| cached data pages | 1, 0, 0 | 4 |
| table entries (PML4E, PDPE, PDE) pointing to normal tables | 0, 0, 0 | 0 |
| uncached pages, scratch pages | 0, 1, 1 | 3 |

- Present is bit 0, R/W is bit 1. Read only = R/W 0 in the leaf. [M]
- The driver relies on read-only scratch pages: writes to them are not fatal and may only raise the (masked) privilege error. [D] Differs: skl05 p.151 says any fault in legacy mode is fatal. The source does not show that a read-only write raises a fault at all.

### Global entries

- Present bit plus address only. No memory type bits. [M]
- The global table selects no PAT entry: the hardware always uses entry 0. So entry 0 decides how rings, context images and status pages are accessed. [D, stated for BDW and CHV]

### CPU caches (these chips all share the LLC)

| Memory | CPU mapping and flush |
|---|---|
| context images, rings | write-back, no explicit flush [D] |
| global status page | the status entry area is flushed (L3), the whole page after sleep [D] |
| page tables | write-back, the driver flushes the CPU cache lines after every write [D] |
| batches | written by user programs; that path was not read |

The source does not say the page table flushes are needed.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gtt.c, lines 609-630, 632-666
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gtt.h, lines 132-155
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen8_ppgtt.c, lines 19-52, 826-890
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ggtt.c, lines 281-291
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ppgtt.c, lines 87-96
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt.c, lines 994-1008

## L11. Global address space: keep away and pad

- Every global entry not in use points to a scratch page. None is left non-present. [D]
- The very last page of the global space is always the scratch page. The command streamer reads past the end of a batch, also across the end of the table. [D]
- Offset 0: the driver keeps the first two pages unused (scratch) when firmware does not occupy them, and never puts a ring or context image in the first 4 KB. A ring wrapping at offset 0 sometimes hangs. [D, cause unknown]
- No guard page between neighbouring objects is used on chips with a shared LLC. [D]
- The reserved top region for the GuC applies only when GuC firmware is used. [D]
- What firmware or display already occupies was not read (display code). Not settled.
- No minimum guard size behind the display's part is given.

Ring rules:

| Rule | Note |
|---|---|
| size a power of two; control register value = size - 4096, plus bit 0 (valid) | [D] |
| tail is 8 byte aligned and smaller than the size (never equal to it) | equal hangs some GPUs [D] |
| if head and tail are in the same 64 byte line, head must not be greater than tail | [M] |
| so free space = (head - tail - 64) modulo size | |
| at the wrap, fill the rest of the ring with MI_NOOP | [D] |

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ggtt.c, lines 37-55, 96-101, 861-960
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ring.c, lines 35-83, 227-300
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ring.h, lines 68-139

## L12. Between clients

### What this driver does on Gen9

It runs no kernel and clears no EU register, SLM, URB or sampler state by its own program. The only step at a context switch is the indirect context batch below. [D]

- 21C4h = batch address, with the length in 64 byte lines in the low bits. 21C8h = 26h shifted to bit 6 (980h). [M]
- The batch is in the global address space, shared by all contexts, padded with MI_NOOP to a whole line, with no MI_BATCH_BUFFER_END. [D]

Commands needed, with what must come before what:
1. Arbitration off (MI_ARB_ON_OFF) before everything else, on again at the end. [D]
2. Flush coherent L3 lines: store the current B118h to a global scratch dword; load B118h with 40600000h (default plus bit 21); PIPE_CONTROL with CS stall and DC flush; reload B118h from the scratch dword. In that order. [WA WaFlushCoherentL3CacheLinesAtContextSwitch; all Gen9 get it]
3. A PIPE_CONTROL with CS stall, flag bit 27, store data index, post-sync write immediate, to per-process status page offset D0h. [WA WaClearSlmSpaceAtContextSwitch; named for CFL, KBL, SKL and the Atom parts]
4. LRI: 7014h clear bit 12; 2088h set bit 1; 2090h set bit 12. All masked writes. [WA WaDisableGatherAtSetShaderCommonSlice for the first]

- Differs: skl02a lists PIPE_CONTROL DW1 bit 27 as reserved. The driver sets it (it calls it an L3 flush), for the purpose "clear SLM". Its effect on SLM or EU state cannot be checked in the source.
- The per-context batch (21C0h) is not used on Gen9. [D]

At the end of each job: PIPE_CONTROL with CS stall, TLB invalidate, render target (12), depth (0) and DC (5) flush. Then a second PIPE_CONTROL with flush enable (7) and CS stall that writes the completion value. At the start of each job: the invalidations of L9. A batch is started with arbitration on, followed by arbitration off. [D]

### A kernel to clear EU state

- For Gen9 the source has none. Not settled for Gen9.
- The driver has such a mechanism only for Gen7 (IVB, HSW). What it has to achieve there: run on every hardware thread of every EU, so work must be issued faster than threads finish until all are occupied; zero the thread-local registers. It runs in the driver's own context and address space, with restore inhibited, when the engine passes from one client to a different one, followed by a flush and then an invalidation.

### User registers

- Registers the driver opens to user batches through FORCE_TO_NONPRIV: 2248h, 2580h, 7014h, 7304h on all Gen9; B118h on SKL and KBL; 2348h-2357h read only on CFL and CML. [WA names: WaVFEStateAfterPipeControlwithMediaStateClear, WaEnablePreemptionGranularityControlByUMD, WaAllowUMDToModifyHDCChicken1, WaSendPushConstantsFromMMIO, WaDisableLSQCROPERFforOCL, WaAllowPMDepthAndInvocationCountAccessFromUMD]
- The driver restores none of B118h, 2B00h, 91B8h-91C4h between clients. Step 2 above puts back whatever value B118h had. [D]
- Nothing is done about sampler buffers, data port buffers or L3 contents beyond the flushes and invalidations listed.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 1639-1664, 1733-1800, 1849-1857
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen8_engine_cs.c, lines 15-79, 572-600, 669-687
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gpu_commands.h, lines 285-320
Source: Linux v7.4, drivers/gpu/drm/i915/gt/gen7_renderclear.c, lines 44-53
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_ring_submission.c, lines 920-969
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_workarounds.c, lines 1909-2030

## L13. Initial register state of a new context

All Gen9 chips use the same method. It is done once, at driver start. [D]

1. Reset the engine first, so every register holds its default.
2. Start a fresh context with restore inhibit set. In it, write the context registers of L15 by LRI, between flushes.
3. Then run a privileged batch from the global space that programs the 3D state once.
4. Switch to another context so the hardware saves the image. Wait until that has completed.
5. Keep a copy of the whole image.

A new context starts as that copy, with: the per-process status page zeroed, the ring registers and page table pointer filled in, restore inhibit cleared (L1), R_PWR_CLK_STATE set (L14), force restore on the first submission.

What step 3 has to achieve. The source gives no reason in words; the reason below is my reading: the saved image must not hold undefined state that a later restore would load.

State it touches, all on the 3D side [D]:
- pipeline selection (3D), state base addresses, system routine pointer
- URB and push constant allocation, constants
- vertex fetch, every geometry stage and stream out
- clip, setup, rasteriser, pixel stages, multisample, drawing area, stipple
- viewport, blend, depth, stencil, samplers, binding tables

It also issues one draw (3DPRIMITIVE). It programs no media or GPGPU state. Which of these items are strictly required is not stated.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt.c, lines 517-631
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 1016-1042
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_renderstate.c, lines 52-140

## L14. L3 configuration, power clock state, fuses

### L3CNTLREG (7034h)

- The driver writes no value to it on any Gen9 chip. New contexts carry the hardware's own default. [D]
- Bit 9 (hang on error) is not set either. [D]
- So no per-GT value can be taken from this source. Not settled.

### R_PWR_CLK_STATE (20C8h, ring context DW 43h)

Rewritten in the image each time the context is made resident. It asks for everything the fuses left enabled. [D]

| Bits | Field | Set when |
|---|---|---|
| 31 | enable | any field below is set |
| 18 | slice count valid | more than one slice enabled |
| 17:15 | slice count = number of enabled slices | with bit 18 |
| 11 | subslice count valid | never on these chips (BXT and GLK only) |
| 7:4 | EU max = 8 | more than 2 EUs per subslice |
| 3:0 | EU min = 8 | same |

| Enabled slices | Value |
|---|---|
| 1 (GT1, GT2) | 80000088h |
| 2 (GT3) | 80050088h |
| 3 (GT4) | 80058088h |

The EU fields are 8 even on parts with 6 EUs per subslice. Reason given for programming it at all: on Gen9 and later, powering down parts of the render engine may leave only some slices or EUs on. Differs: skl02c-mz p.639 marks the register for SKL GT3 and GT4 only; the driver writes it on GT2 and GT1 too.

The driver can change the value of a context that is in use only from a different context, by writing the dword in the image with a global memory write. [D]

### Fuses

| Register | Field | Meaning |
|---|---|---|
| 9120h | 27:25 | slice enable, bit 25 = slice 0 |
| 9120h | 23:20 | subslice disable, one field that applies to every enabled slice |
| 9134h, 9138h, 913Ch | byte n | EU disable bits of subslice n in slice 0, 1, 2 (1 = off) |

At most 3 slices, 4 subslices per slice, 8 EUs per subslice. [D]

### Steering reads of per-slice registers

At initialisation and after a GT reset, set 0FDCh bits 27:26 to the lowest enabled slice and bits 25:24 to the lowest enabled subslice of it. [WA WaProgramMgsrForCorrectSliceSpecificMmioReads]

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_sseu.c, lines 377-480, 654-767
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_sseu.h, lines 109-119
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_context_sseu.c, lines 20-97
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_engine_regs.h, lines 88-101
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_workarounds.c, lines 1142-1177

## L15. Workarounds for CFL, WHL, AML, CML

### Chips and steppings

- CFL, WHL, CML and AML 87CAh get one common set, with no stepping checks at all. [D]
- AML 591Ch and 87C0h are treated as KBL, so KBL stepping rules apply to them. [D]
- KBL revision id to GT stepping: 1 = B0, 2 = C0, 3 = D0, 4 = F0, 5 = C0, 6 = D1, 7 = G0. SKL: 6 = G0, 7 = H0, 9 = J0, Ah = I1.
- "Until X" below means stepping X is not included.

### Context registers (set by LRI in the context that makes the initial image, L13)

"m" = masked register. In the chip column, "all" = SKL, KBL, CFL, WHL, CML and AML. "CFL" covers CFL, WHL, CML, AML 87CAh. "KBL" covers AML 591Ch and 87C0h.

| Address | Change | Chips | Workaround |
|---|---|---|---|
| 2580h m | bit 0 = 0; bits 2:1 = 10b | all | WaDisable3DMidCmdPreemption, WaDisableGPGPUMidCmdPreemption |
| 7004h m | set bits 6 and 1 | all | Wa4x4STCOptimizationDisable, WaDisablePartialResolveInVc |
| 7008h m | see below | SKL only | hashing tune |
| 7014h m | set bit 8 | CFL, KBL from C0 | WaToEnableHwFixForPushConstHWBug |
| 7014h m | set bit 13 | all with LLC | WaCompressedResourceSamplerPbeMediaNewHashMode |
| 7300h m | set bits 15, 5, 4 | all | WaForceContextSaveRestoreNonCoherent, WaForceEnableNonCoherent |
| E100h m | set bit 4 | CFL, KBL | WaDisableSbeCacheDispatchPortSharing |
| E180h m | set bit 13 | all | WaDisableSTUnitPowerOptimization |
| E184h m | set bit 1 | all | WaDisableSamplerPowerBypassForSOPingPong |
| E188h m | clear bit 3 | all | WaCcsTlbPrefetchDisable |
| E194h m | set bits 4 and 2 | all | WaEnableYV12BugFixInHalfSliceChicken7, WaEnableSamplerGPGPUPreemptionSupport |
| E194h m | set bit 8 | all with LLC | same as 7014h bit 13 |
| E4F0h m | set bits 15 and 8 | all | WaClearFlowControlGpgpuContextSave, WaDisablePartialInstShootdown |

- The two hashing bits (7014h bit 13, E194h bit 8, and 4DDCh below) must match what the display is set to. [D]
- 2580h answers the preemption question: bits 2:1 = 10b is command level preemption for GPGPU, so mid-thread and thread group preemption are off. Bit 0 = 0 is meant to turn object level 3D preemption off. Differs: skl06 p.46 puts the GPGPU level in 20E4h bits 2:1. The driver uses 2580h, after setting 20E0h bit 14 (engine table).
- Sampler power bypass is E184h bit 1.
- The indirect context "gather" reset is 7014h bit 12 cleared (L12).
- 7300h: bit 4 force non-coherent, bit 5 force non-coherent context save and restore, bit 15 switches off an override of the non-coherent forcing for CSR accesses. All these chips get all three. So the manual's "0540" bit is wanted on KBL and later too.
- 7008h, SKL only: where a slice has exactly one subslice with 7 EUs, write 3 minus that subslice's number into the slice's field (slice 0 bits 1:0, slice 1 bits 3:2, slice 2 bits 5:4).

### Engine registers (MMIO, again after every engine reset)

| Address | Change | Chips | Workaround |
|---|---|---|---|
| 20D4h m | set bit 2 | all | WaContextSwitchWithConcurrentTLBInvalidate |
| 20E0h m | set bit 14 | all | per-context preemption control |
| B004h | set bit 7 | all | WaEnableGapsTsvCreditFix |
| B008h | clear bit 0 | all | L3 atomics off, against hangs |
| B118h | set bit 21 | all | WaOCLCoherentLineFlush |
| B118h | clear bit 22 | all | L3 atomics off |
| B11Ch | set bit 2 | all | WaEnableLbsSlaRetryTimerDecrement |
| B11Ch | clear bit 8 | all | L3 atomics off |

### GT registers (MMIO, at start, after sleep, after a GT reset)

| Address | Change | Chips | Workaround |
|---|---|---|---|
| 0FDCh | steering (L14) | all | WaProgramMgsrForCorrectSliceSpecificMmioReads |
| 4024h | = 0 (GTT cache off) | all; needed because this driver uses 2 MB pages | WaGttCachingOffByDefault |
| 4090h | set bit 8 | SKL, KBL (not CFL, CML) | WaDisableKillLogic |
| 4090h | set bit 25 | all | WaDisableHDCInvalidation |
| 4AB0h | set bit 18 | CFL, KBL; SKL until H0 | WaInPlaceDecompressionHang |
| 4AB8h | set bit 28 | KBL until C0 | WaDisableDynamicCreditSharing |
| 4DD4h | = 67F1427Fh | all (Core) | WaIncreaseDefaultTLBEntries |
| 4DDCh | set bits 31 and 27 | all with LLC | hashing mode, as above |
| 940Ch | set bit 14 | all | WaDisableGafsUnitClkGating |

- A further rule: no MOCS table entry may use the LNCF skip caching bits. [WA WaDisableSkipCaching]
- The indirect context steps of L12 are workarounds too and apply to all these chips.
- Compared with KBL, CFL and CML have no change of their own here. They lack 4090h bit 8, 4AB8h bit 28, the pre-C0 PIPE_CONTROL rule of L9, and user access to B118h.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_workarounds.c, lines 452-648, 952-975, 1180-1269, 2454-2520
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_regs.h, lines 72-77, 107-123, 164-179, 287-310, 403-500, 940-1150
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gtt.c, lines 444-505
Source: Linux v7.4, drivers/gpu/drm/i915/intel_step.c, lines 30-45
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_mocs.c, lines 514-523

## L16. Amber Lake and Whiskey Lake device ids

| Family | Id | GT | Handled as |
|---|---|---|---|
| Amber Lake | 591Ch | GT2 | KBL |
| Amber Lake | 87C0h | GT2 | KBL |
| Amber Lake | 87CAh | GT2 | CFL |
| Whiskey Lake | 3EA1h, 3EA4h | GT1 | CFL |
| Whiskey Lake | 3EA0h, 3EA3h | GT2 | CFL |
| Whiskey Lake | 3EA2h | GT3 | CFL |

The source marks the Whiskey Lake group as shared with CFL U. It lists 9B41h (GT2) and 9B21h (GT1) as Comet Lake, not Whiskey Lake. Differs: cml01 p.13-14 tags them with CPU stepping "WHL V0".

Source: Linux v7.4, include/drm/intel/pciids.h, lines 453-560
Source: Linux v7.4, drivers/gpu/drm/i915/i915_pci.c, lines 838-861

## L17. Frequency of the render timestamp (2358h)

Found at run time from two registers. [D] It is the same rule for SKL, KBL, AML, CFL, WHL and CML, with no per-family difference. CTX_TIMESTAMP counts at the same rate on these chips. [D]

First read A26Ch (GT force wake domain):

| Bits of A26Ch | Meaning |
|---|---|
| 0 | clock source: 0 = crystal, 1 = divide logic |
| 2:1 | shift value S, used with the crystal source |

- Crystal source: frequency = 24 MHz shifted right by (3 - S). The 24 MHz is assumed for these chips, not read. (BXT and GLK use 19.2 MHz.)
- Divide logic source: read 44074h (no force wake needed). Frequency in Hz = (bits 9:0 + 1) * 1000000 + 1000000 / (bits 15:12 + 1), integer division.

One tick is 1 second divided by that frequency. The driver reads it once at start and, in debug builds, checks after sleep that it has not changed.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_clock_utils.c, lines 14-29, 87-106, 172-199
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_regs.h, lines 882-886
Source: Linux v7.4, drivers/gpu/drm/i915/i915_reg.h, lines 728-732

## L18. Register 20D8h

What the source shows for Gen9:

- It is a masked register: bits 31:16 enable writing 15:0. [D]
- It belongs to the render context: it is saved and restored with the context image. [D]
- The graphics virtualisation code lets a guest's command stream write it (stated for BXT). [D]
- The kernel driver itself never writes it on any Gen9 chip.

What it does not show:

- No name, bit layout or reset value is given for Gen9, and none was found in the manual texts by address.
- For Gen12 only, the driver writes its bit 6 (masked, 00400040h) to invalidate the instruction and state caches at a context switch. That says nothing certain about Gen9.

So which bits can be changed without harm on these chips is not settled.

Source: Linux v7.4, drivers/gpu/drm/i915/gvt/mmio_context.c, lines 53-59, 157, 507
Source: Linux v7.4, drivers/gpu/drm/i915/gvt/handlers.c, line 2812
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_regs.h, lines 167-168
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_lrc.c, lines 1342-1349

## L19. Requesting and reading the render frequency

These facts cover the Core chips (SKL, KBL, AML, CFL, WHL, CML). All [D] unless marked.

### Unit

One step is 50/3 MHz (16.67 MHz). MHz = step * 50 / 3, rounded to nearest. Step = MHz * 3 / 50, rounded to nearest. Any integer step within the part's limits is used.

### Registers

| Offset | Use | Field |
|---|---|---|
| A008h | request | bits 31:23 = step |
| A00Ch | video request | bits 31:23; set once to the efficient step (L20) |
| A01Ch | status, read only | bits 31:23 = the step running now |
| A014h | interrupt limits | bits 31:23 upper, 22:14 lower; only for hardware interrupts |
| A024h | mode and enable | see below |
| A070h | idle hysteresis of the up and down logic | 0Ah |
| A168h | power management interrupt mask | 7FFFFFFFh masks them all |

- A024h value used: 00000D92h. Bit 11 media turbo, bits 10:9 = 10b (media "hardware normal" mode), bit 8 media counts as graphics, bit 7 enable, bits 5:3 = 010b (up: busy average), bits 2:0 = 010b (down: idle average). Differs: the Gen8 manual reads bits 10:9 = 10b as "requests are taken from A008h".
- The hardware does not pick the frequency in this driver. It runs what A008h asks. The driver changes A008h itself, from its own measure of how busy the engines are. It does not use the hardware's up and down interrupts on these chips.

### Force wake

- Writes to A008h and A00Ch need no force wake. The driver writes them without it after start-up.
- Reading A01Ch is done with GT force wake.
- The first setup of all these registers is done with all domains held.

### Order at start and after sleep

1. A00Ch = efficient step.
2. A070h = 0Ah.
3. A008h = lowest step.
4. The interval and threshold registers (L22).
5. A024h = 00000D92h.

### A plain fixed frequency

The source has no such mode as a setup of its own. What it shows:
- It always runs with A024h enabled and the hardware interrupts not used. In that state a write of A008h is all that changes the frequency.
- To switch the logic off it writes A024h = 0 and requests nothing. Whether A008h is still honoured then is not shown. The Gen8 manual says no (bits 10:9 = 00 sends no request).
- So the nearest thing shown to a fixed request: keep the sequence above, leave A168h fully masked, and write A008h. That the thresholds could then be left out is my inference.

### Reset, sleep, idle

- After an engine or GT reset the driver writes none of these again. The source does not state their values after a reset.
- After sleep everything above is written again.
- When nobody asks, the driver asks for the lowest step before going idle, with media force wake held, so the request takes effect. The power controller applies a change only when the GPU is awake. When work returns it asks again for the last step, clamped to the limits.
- What the hardware runs if nothing was ever written is not stated.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_rps.h, lines 15-16
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_rps.c, lines 80-158, 197-285, 681-745, 803-825, 866-955, 1077-1106, 1240-1256, 1547-1630, 1657-1689, 2091-2113
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_regs.h, lines 800-870
Source: Linux v7.4, drivers/gpu/drm/i915/intel_uncore.c, lines 1019-1025

## L20. The part's frequency limits

Core chips:

- Read 145998h (no force wake). Units of 50 MHz here, so multiply by 3 to get steps.

| Bits | Value |
|---|---|
| 7:0 | highest |
| 15:8 | efficient, first guess |
| 23:16 | lowest |

- A better efficient value comes from the power controller mailbox, command 1Ah: bits 15:8 of the reply, units of 50 MHz, times 3, then clamped between lowest and highest. If the mailbox fails, keep the first guess.
- If highest is not above lowest, the driver leaves the frequency alone.
- No overclock value is read on these chips.
- BXT and GLK differ: 138170h, highest in bits 23:16, lowest in 7:0, already in steps.

### Mailbox

1. 138124h bit 31 must read 0.
2. Write the data to 138128h, and 0 to 13812Ch.
3. Write 80000000h plus the command to 138124h.
4. Wait for bit 31 to clear: 500 us busy, then 20 ms for a read; 250 us, then 1 ms for a write.
5. Bits 7:0 of 138124h are the status: 0 success, 1 illegal command, 2 ratio out of range, 3 timeout, FFh unknown command.
6. For a read, the reply is in 138128h.

No force wake. Only one mailbox exchange at a time.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_rps.c, lines 1108-1220
Source: Linux v7.4, drivers/gpu/drm/i915/intel_pcode.c, lines 60-133
Source: Linux v7.4, drivers/gpu/drm/i915/i915_reg.h, lines 585-595, 700-704
Source: Linux v7.4, include/drm/intel/mchbar_regs.h, lines 222-228
Source: Linux v7.4, include/drm/intel/intel_pcode_regs.h, lines 7-17, 83

## L21. Ring and last level cache clock

Yes: on Core chips with an LLC the driver fills a table in the power controller, at start and after sleep. [D] It is not redone after resets.

For every GPU ratio g from the highest down to the lowest, in units of 50 MHz (the L20 bytes as read):
- mailbox command 08h (L20), data = g in bits 7:0, g in bits 23:16, 0 in bits 15:8.

Bits 23:16 are the ring frequency wanted, in units of 100 MHz. Writing g there asks for a ring clock of twice the GPU clock. The CPU ratio field (bits 15:8) stays 0 on Gen9. These are minimum requests; the power controller decides. Whether rendering is slower without the table is not measured or stated.

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_llc.c, lines 52-148
Source: Linux v7.4, drivers/gpu/drm/i915/i915_reg.h, lines 700-704

## L22. Thresholds and render standby

All [D] unless marked.

### Up and down logic

Time counts are in units of 16 render timestamp ticks (L17), rounded up: count = time * frequency / 16. At 12 MHz a unit is 1.33 us. Differs: the Gen8 manual says 1.28 us units.

| Level of request | A068h up interval | A06Ch down interval |
|---|---|---|
| low | 16000 us | 32000 us |
| middle | 13000 us | 32000 us |
| high | 10000 us | 32000 us |

- A02Ch = 95 percent of the up interval. A030h = 85 percent of the down interval.
- The level follows the current request: low near the bottom and the efficient step, high near the top.
- Since the hardware interrupts are not used here (L19), these do not need switching off around submission or reset, and the driver does not.

### Render standby and power gating

| Offset | Value | Meaning |
|---|---|---|
| A09Ch | 006C0000h on SKL, 00360000h on others | wake rate limit (doubled on SKL: WaRsDoubleRc6WrlWithCoarsePowerGating) |
| A0A8h | 125000 | evaluation interval |
| A0ACh | 25 | idle hysteresis |
| 2054h (engine base + 54h, each engine) | 10 | engine idle count |
| C3E4h | 0Ah | GuC idle count |
| A0B0h | 0 | sleep count |
| A0C4h, A0C8h | 250 | media and render power gating hysteresis |
| A0B8h | 37500 | standby threshold |
| A210h | 3 (bit 0 render, bit 1 media power gating) | left 0 on SKL GT3 and GT4: WaRsDisableCoarsePowerGating |

- Gen9 has a workaround for corruption of the standby context (no official name in the source). Under it, automatic standby is never enabled while there is work: A090h = 0.
- When the GPU goes idle the driver asks for standby by hand: A090h = 00040000h (bit 18), then A094h = 00040000h (target state 4). When work arrives it writes A090h = 0.
- After standby setup and at each idle it reads 8504h. Zero means the standby context is corrupt, and standby is then given up for good.
- Before the setup, and to switch off: A210h = 0, A090h = 0, A094h = 0.
- Nothing of this is switched around a submission or a render reset. Force wake held during a reset keeps the GPU awake (L6).

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_rps.c, lines 656-785, 2004-2070
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_gt_clock_utils.c, lines 206-237
Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_rc6.c, lines 140-222, 494-577, 636-700
Source: Linux v7.4, drivers/gpu/drm/i915/i915_drv.h, lines 546, 582-590
Source: Linux v7.4, drivers/gpu/drm/i915/gt/uc/intel_guc_reg.h, line 62

## L23. Other registers changed for speed

Apart from the PAT (L10) and what L15 lists, the one group is the two MOCS tables. No other register is changed for rendering speed on the Core chips. 4A30h, L3CNTLREG (7034h), B100h and 9008h are not written, and 7008h only as in L15. [D]

### MOCS tables

All 64 entries are written. C800h + 4 * n is render (GFX) entry n. B020h + 4 * k holds two L3 entries: 2k in bits 15:0, 2k+1 in bits 31:16.

| Index | C800h table | B020h half | Meaning |
|---|---|---|---|
| 0 | 09h | 0010h | uncached everywhere |
| 1 | 30h | 0030h | type from the page table, L3 cached |
| 2 | 3Bh | 0030h | write back in LLC and eLLC, L3 cached |
| 63 | 37h | 0010h | write back in LLC, not in L3 (used by the hardware) |
| all others | 30h | 0030h | same as index 1 |

- So B020h = 00300010h and B09Ch = 00100030h.
- Differs: the manual's reset values give other entries (for one, index 9) their own setting. The driver overwrites them with the index 1 values.
- User programs built for Linux rely on indexes 0 to 2. For another driver the choice is free, apart from 63.

### Missing from L15

These are not speed settings, but the driver also writes them.

| Offset | Change | Chips | Workaround |
|---|---|---|---|
| 9044h | set bit 30 | SKL, KBL, CFL, CML | WAC6entrylatency |
| 9400h | set bit 22 | KBL until C0 | WaDisableGamClockGating |
| 9424h | clear bit 0 | SKL | WaDisableDopClockGating |
| 9430h | set bit 14 | KBL until C0 | WaDisableSDEUnitClockGating |

Source: Linux v7.4, drivers/gpu/drm/i915/gt/intel_mocs.c, lines 130-156, 438-465, 538-649
Source: Linux v7.4, include/uapi/drm/i915_drm.h, lines 140-156
Source: Linux v7.4, drivers/gpu/drm/i915/intel_clock_gating.c, lines 166-205, 495-505
