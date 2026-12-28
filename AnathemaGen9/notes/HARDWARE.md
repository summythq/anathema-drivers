# Gen9 render engine: hardware notes (from Intel's public PRMs only)

Citations: `short-name p.N` = PDF page N (form-feed count, starting at 1) of the file in gen9-manuals.
Short names: skl06 = skl-vol06-command-stream, kbl06, skl16/kbl16 (workarounds), skl02a (instructions),
skl02c-al / skl02c-mz / kbl02c-al / kbl02c-mz (registers), skl02d (structures), skl05/kbl05 (memory views),
skl07, skl12, skl13/kbl13, skl04/kbl04, cfl01, cml01.
"SKL" register volumes are used for all chips unless a KBL difference is noted.

## 1. Chips, device ids, steppings

### PCI device ids (device 2; vendor id 8086h at config 0, device id at 2, revision at 8: skl02c-mz p.1282, skl02c-al p.519, skl02c-mz p.773)

| Family | Device id : GT | Source |
|---|---|---|
| SKL | 1902, 1906, 190B: GT1(F), 12 EU. 1912, 1916, 191B, 191D, 191E: GT2, 24 EU. 1923, 1926, 1927, 192D: GT3(e/fe), 48 EU. 193B, 193D: GT4e, 72 EU | skl04 p.16 |
| KBL | 5902, 5906: GT1. 5912, 5916, 591A, 591B, 591D, 591E: GT2. 5926, 5927: GT3 | kbl04 p.14 |
| CFL | 3E9C (12 EU), 3E93 (12), 3E90 (12), 3E99 (12): GT1F. 3E91, 3E92, 3E94, 3E96, 3E98, 3E9A, 3E9B: GT2 (23/24). 3EA5, 3EA6, 3EA8 (47/48 EU): GT3. 3EA9 (23/24 EU, fused from GT3 die) | cfl01 p.14-17 |
| CML (and WHL stepping) | 9B41 (23/24), 9B21 (12): CPU stepping "WHL V0". 9BCA, 9BCC, 9BC4, 9BC5, 9BC6, 9BC8, 9BE6, 9BF6 (24/23): GT2. 9BAA, 9BAC, 9BA4, 9BA8 (12): GT1F | cml01 p.13-14 |
| Amber Lake | no volume lists an Amber Lake id (gap) | |

### Revision id to GT stepping

| Family | Revision id (PCI) : GT/display stepping | Source |
|---|---|---|
| SKL | 6: G0/G1; 7: H0; 9: J0; A: I1 (by SKU: 191x DT=6, 1916/191E/1906/190B=7, GT3=A, GT4/192D=9) | skl04 p.15 |
| KBL | 2: C0/B0; 4: F0/C0; 6: D1/B1 (GT3 U) | kbl04 p.14 |
| CFL | 0: A0 (U0 CPU) / "KBL F0"/D0 parts; 1: B0 (P0); 2: C0 (R0). "CFL GT baseline = KBL R G0" plus ECOs | cfl01 p.14-17 |
| CML | 2 (WHL V0): "CFL C0"; 4: "CFL E0"; 5: "CFL F0"; all "KBL C0" display | cml01 p.13-14 |

### GT configurations

| GT | slices x subslices x EU | L3 | URB | SLM | threads/EU | Source |
|---|---|---|---|---|---|---|
| GT1F | 1x2x6 | 384K, 2 banks | 128-192K | 0/128K | 7 | skl04 p.11, kbl04 p.10, cml01 p.9 |
| GT1.5F | 1x3x6 | 768K | 384K | 0/192K | 7 | same |
| GT2 | 1x3x8 (one EU may be fused off) | 768K, 4 banks | 384K | 0/192K | 7 | same |
| GT3 | 2x3x8 | 1536K, 8 banks | 768K | 0/384K | 7 | same |
| GT4 (SKL) | 3x3x8 | 2304K, 12 banks | 1008K | 0/576K | 7 | skl04 p.11 |

All: 48-bit graphics virtual, 39-bit graphics physical address (skl04 p.11).
When slice 0 is fused off, reads of slice registers must be steered to slice 1 or return 0; ranges:
5500-5FFF, 7000-7FFF, 9400-97FF, B000-B0FF, B100-B3FF, E000-E7FF (skl13 p.5).

## 2. Power: force wake (skl13 p.4; kbl13 has no force wake table)

| Domain | Request | Poll ack | CPU MMIO ranges |
|---|---|---|---|
| GTI/"blitter" (all others) | write A188h | 130044h | all offsets not listed below |
| Render | write A278h [15:0] | 0D84h [15:0] | 2000-26FF, 3000-3FFF, 5200-7FFF, 8140-814C, 8150-815C, 8300-84FF, 8C00-8CFF, 9400-97FF*, 94D0-951C, 9520-956C, B000-B47F, E000-E8FF, 24400-247FF |
| Media | write A270h [15:0] | 0D88h [15:0] | 8130-813C, 8800-89FF, 9400-97FF*, 9480-94CC, D000-D7FF, 12000-13FFF, 1A000-1E9FF, 30000-3FFFF |
| Uncore, no wake needed | | | 0B00-1FFF |

*9400-97FF is replicated: render and media must both be awake. Bit meanings of the request/ack registers: see section 2b.

## 3. Execlists, context descriptor, context status (skl06 p.19-26; kbl06 same pages, same content)

- Needs GFX_MODE (229Ch) Execlist Enable; otherwise the registers are UNDEFINED (skl06 p.19). "Change only after a full reset, before any command" (skl02c-al p.918).
- Two execlists (current and pending), 2 elements each. Submitting while one is already pending is UNDEFINED. Software should see the interrupt/status that the pending list became current before submitting another, also for the very first one (skl06 p.19-20).
- The two elements must be different contexts (skl06 p.20).
- A switched-out context no longer exists in hardware; only resubmission brings it back. Submitting a new list is the only trigger for a list switch (preemption) (skl06 p.20).
- Registers: MMIO offsets below are for the render command streamer (base 2000h).
- Before the first submission the image must have ring context (ring start, head/tail, control) and page directory filled; engine state need not be filled if restore is inhibited (skl06 p.21-23).

### Context descriptor (64 bit) (skl02d p.130-133)

| Bits | Field |
|---|---|
| 0 | valid. Unused elements must have it clear |
| 1 | force PD restore (reload page directory even on LRCA match) |
| 2 | force restore (full restore even if CCID's LRCA matches); normally with Render Context Restore Inhibit set for a new context |
| 4:3 | addressing mode: 01b legacy 32-bit, 11b legacy 64-bit (48b canonical PPGTT, PDP0 = PML4); 00b/10b advanced |
| 7:6 | fault handling: 00 fault and hang (required for legacy) |
| 8 | "privilege access": PPGTT enabled in legacy context mode (reserved, 0, in advanced) |
| 11:9 | 0 |
| 31:12 | LRCA: 4 KB aligned global-GTT address of the context image (the PPHWSP page) |
| 63:32 | context id. 52:32 software's, unique; 53, 54 must be 0; 63:55 group id. Bits 63:32 are what lite restore matches and what status reports carry |

skl06 p.22 shows an older software layout of the id (bits 63:61 engine, 60:55 counter, 54:53 HW, 52:32 SW id).

### Submit port and status

- EXECLIST_SUBMITPORT 2230h, write only, 32 bit. Four writes, in order: element 1 high DW, element 1 low, element 0
  high, element 0 low. All four even with one context (element 1 valid = 0). Element 0 must be valid. The write of
  element 0 low triggers the switch ("as soon as possible") (skl02c-al p.639-640).
- Resubmitting the LRCA that is running as element 0 does not switch: hardware only re-reads the ring tail from the image
  ("lite restore") (p.639-640).
- A context with head == tail is legal in a list (p.639).
- EXECLIST_STATUS 2234h (64 bit, RO): 63:32 current context id; low dword: 16 arbitration enable; 15:14 active element
  (00 none, 01 element 0, 10 element 1); 13:5 last switch reason (= status bits 8:0); 4 execlist 0 valid; 3 execlist 1
  valid; 2 queue full (current and pending); 1 write pointer; 0 current pointer (default 1). Default value 00000001h
  (skl02c-al p.636-638).
- Execlist contents readable at 2250h-225Fh (and a second set on the next page) (skl02c-al p.634-635).

### Context status buffer

- Events: every context switch or execlist change writes a 64-bit entry and raises the context switch interrupt
  (skl06 p.24).
- Entry: low dword = reason bits, high dword = context id (skl02d p.134-135): 0 idle-to-active (other fields, id
  undefined, not valid), 1 preempted, 2 element switch, 3 active-to-idle, 4 context complete (head = tail), 5 wait on
  sync flip, 6 wait on vblank, 7 wait on semaphore, 8 wait on scanline, 11 semaphore wait mode, 14:12 and 19:16 display
  plane, 15 lite restore (only with preempted). Reason bits can combine (skl06 p.25).
- Six entries (QW 0..5), wrapping (skl06 p.26). On-chip copy at 2370h-239Fh (MMIO readable and writable) (skl02c-al
  p.389-390; skl06 p.24). In memory in the global HWSP: DW16-27 entries, DW31 last written offset (skl02d p.285); bits
  2:0 of it name the entry just written (skl06 p.26). Context status buffer pointer register 23A0h (name CTXT_ST_PTR,
  saved in the power context, skl07 p.55): read and write pointers; its format is not described (GAPS).
- Software: read from where it left off up to the write pointer, then set the read pointer to the write pointer
  (skl06 p.26).

## 4. Render context image (skl07 p.53-72; skl06 p.17-23)

First restore (what software fills): ring context pairs for ring head/tail/start/control, PDP0, CTX_TIMESTAMP = 0 on the
very first submission (skl02c-al p.391), R_PWR_CLK_STATE (must be right at first submission, skl02c-mz p.639), and
Context Control with the engine (render) context restore inhibit set (skl06 p.21-23; bit position not found, GAPS).
With restore inhibited the engine keeps whatever state the previous context left; the ring must then program all state;
after a switch-out the image is complete and can serve as a template ("golden context") (skl06 p.23).

- Image = per-process HW status page (PPHWSP, 4 KB, the address in the context descriptor) followed by the register
  state; ring context starts at LRCA+4 KB (skl06 p.17-18, 23). All in the global address space; PPHWSP accesses are
  cacheable and snooped, so it must not be in stolen memory (skl06 p.43).
- Alignment: skl07 p.53 says contexts are 256-byte aligned; the CCID note and descriptor use 4 KB (see 3).
- Size: skl06 p.21 says 20 pages. The layout table ends at DW offset 5150h (20816 DW, 81.3 KB) after the ring
  context start, counting RS and the 8192-DW URB atomic storage (skl07 p.72). CXT_SIZE (21A8h) defaults to 015E6600h:
  render engine context 15Eh cache lines (excluding URB, ring context and CS front end part), SOL offset 66h lines (skl02c-al p.386).
  Contradiction: see GAPS. Allocate at least 1 + 21 pages (the 5150h DW layout rounded up) to be safe.
- The layout is documented for internal use; software "must not access directly" except the initial fill (skl07 p.53).

### Ring context part, DWord offsets from LRCA+4K (skl07 p.57-58). Each pair is (register offset, value)

| DW | content | DW | content |
|---|---|---|---|
| 00 | NOOP | 01 | MI_LOAD_REGISTER_IMM header 1100101Bh |
| 02 | 2244h Context Control | 04 | 2034h ring head |
| 06 | 2030h ring tail | 08 | 2038h ring start |
| 0A | 203Ch ring control | 0C | 2168h batch head UDW |
| 0E | 2140h batch head | 10 | 2110h batch state |
| 12 | 211Ch second-level batch addr UDW | 14 | 2114h second-level batch addr |
| 16 | 2118h second-level state | 18 | 21C0h BB_PER_CTX_PTR |
| 1A | 21C4h RCS_INDIRECT_CTX | 1C | 21C8h RCS_INDIRECT_CTX_OFFSET |
| 1E-20 | NOOPs | 21 | LRI header 11001011h |
| 22 | 23A8h CTX_TIMESTAMP | 24 | 228Ch PDP3 high |
| 26 | 2288h PDP3 low | 28 | 2284h PDP2 high |
| 2A | 2280h PDP2 low | 2C | 227Ch PDP1 high |
| 2E | 2278h PDP1 low | 30 | 2274h PDP0 high |
| 32 | 2270h PDP0 low | 34-40 | NOOPs |
| 41 | LRI header 11000001h | 42 | 20C8h R_PWR_CLK_STATE |
| 44 | GPGPU_CSR_BASE_ADDRESS command (3 DW) | 47-50 | NOOPs |

Address at DW n, value at DW n+1. The LRI length fields: 1Bh = 14 pairs, 11h = 9 pairs, 01h = 1 pair.
(The table's header at DW 24 row carries a stray "0x1100_1029" text; ignore, see GAPS.)

### Engine context (written by hardware; DW offsets from ring context start, skl07 p.58-72)

| DW | section (LRI header) | notable registers |
|---|---|---|
| 51 | CS (11001057h) | 2028h EXCC@52, 209Ch MI_MODE@54, 20C0h INSTPM@56, watchdog 2178h/217Ch@58/5A, 2358h TIMESTAMP@5C, 2170/2150/2154/2158h@5E-64, 241Ch@66, CS_GPR 2600h x16 (64 DW)@68, 2068h IPEHR@A8 |
| B1 | CS (11001085h) | 2184h@B4, pipeline statistics 2300h-2340h@B6-D6, 22C8/22D8h@DA/DE, dispatch dims 2500-2508h@E4-E8, predicate 2400-2418h@EA-F6, 3DPRIM 2420-2440h@F8-102, others to 134 |
| 141-17F | CS commands | PIPELINE_SELECT@143, STATE_BASE_ADDRESS@144 (19 DW), push constant alloc, pool allocs |
| 181 | GAMT (1100108Bh) | GFX MOCS 0-63 (C800h-C8FCh)@182-200; tiled resource regs 4DE0h-4DF4h@202-20C |
| 211 | LNCF | L3CNTLREG 7034h@212; LNCF MOCS 0-31 (B020h-B09Ch)@216-254 |
| 260 | SVG | 3D state commands; 6B1Ch@31D |
| 320 | SVL | 3D state; 7000h Cache_Mode_0@38E, 7004h Cache_Mode_1@390, 7008h GT_MODE@392, 7020h/7024h, 7028h SAMPLER_MODE@39C, 7030h |
| 3B0 | TDL | E400h TD_CTL, E404h TD_CTL2, E408-E4B4h masks, EU perf counters |
| 3F0 | WM | 5524h, stipple and line state |
| 430 | SC | monofilter, chroma key |
| 450 | DM | sampler palettes |
| 660 | SOL | 5200h-528Ch stream-out counters, SO buffers, decl list |
| 7B0 | VF | index/vertex buffer state; 8300h-84FFh VF registers |
| 970-165F | VFE | TDL, GW, TSG data (thread/barrier state) |
| 1660 | VFE | media/GPGPU state commands |
| 1690-314F | RS (extended) | gather and binding-table and DX9 constant state |
| 3150-514F | GAFS URB atomic storage, 8192 DW | |

The RCS power context (separate image, not per client) holds e.g. GFX_MODE, HWS_PGA, ring registers, IMR/EIR/EMR, CCID,
context status buffer and pointer, the 12 RCS FORCE_TO_NONPRIV registers (24D0h, 24 DW) and EXECLIST_STATUS (skl07 p.54-56).
So FORCE_TO_NONPRIV is not part of a render context per that table (see 6 and GAPS).

## 1b. Fuses and what is enabled (GT register offsets in MMIO; all RO)

| Offset | Name | Fields | Source |
|---|---|---|---|
| 911Ch | FUSE1 mirror | bit 11 render disable; bit 24 EU DP disable | skl02c-mz p.426 |
| 9120h | FUSE2 mirror | 31:29 GT SKU; 27:25 slice 2..0 ENABLE (1 = enabled, bit 25 = slice 0); 23:20 subslice 3..0 DISABLE (one field, not per slice); 19:18 VDBox/VEBox config | skl02c-mz p.428 |
| 9134h | EU disable 0 | 8 bits per subslice, slice 0 subslices 0..3 from bit 0 | skl02c-mz p.423 |
| 9138h | EU disable 1 | slice 1, same layout | p.424 |
| 913Ch | EU disable 2 | slice 2 (page says "Slice1 - Subslice3" for the top byte; surely a typo, see GAPS) | p.425 |

## 2b. Force wake registers

| Register | Meaning | Source |
|---|---|---|
| D84h | render wake ack. 15:0 data bits (page style: a "message register"; 1 = cannot power down) | skl02c-al p.569 |
| A278h | render wake request (only named in the table, no register page found) | skl13 p.4 |
| A188h / 130044h | "multiple force wake" request / status for GTI/blitter ranges | skl13 p.4; skl02c-al (130044h page), GTFORCEAWAKE p.941 says 130090h is no longer used |

Message-register write convention: [31:16] is a write mask for [15:0]; set bit 0 = write 00010001h, clear = 00010000h
(skl02c-al p.569). The sequence "write request with a driver bit, poll the same bit of the ack" follows from the table;
which bit a driver owns, timeouts and release polling are not stated (GAPS).
Related: the ring mode notes ask for Force Wakeup to be held while initialising or disabling the engine, and for idle
messaging to be disabled around disabling the ring: write 2050h = 00010001h, wait for 22A4h[6:0] = 30h, disable, then
write 2050h = 00010000h (skl02c-mz p.776-778, ring buffer mode).
R_PWR_CLK_STATE (20C8h, per context) can also demand slice/EU counts: see 9.

## 5. MMIO BAR, global GTT, stolen memory

- PCI device 2 BAR at config 10h (GTTMMADR, 64-bit): 16 MB; MMIO first 2 MB, offsets 2..8 MB reserved, the global GTT
  alias at +8 MB (8 MB). GMADR (config 18h) is the CPU aperture, separate (skl02c-al p.922, p.788).
- PCI command (04h): bit 1 memory enable, bit 2 bus master (skl02c-mz p.528).
- GMCH graphics control GGC (config 50h, 16 bit; also a 32-bit mirror at GT offset 9094h): bits 15:8 stolen data size
  (01h..10h = 32 MB steps, 20h 1 GB, 30h 1.5 GB, 40h 2 GB, F0h..FEh = 4 MB..60 MB in 4 MB steps); bits 7:6 GTT size:
  0 none, 1 = 2 MB, 2 = 4 MB, 3 = 8 MB (skl02c-al p.759; skl02c-mz p.434-437).
- Entries are 8 bytes, one per 4 KB page; 8 MB covers 4 GB (32-bit global address space) (skl05 p.89, kbl05 p.89).
- Global PTE: bit 0 present; bits (HAW-1):12 physical page; bits 11:1 ignored; HAW = 39 (client). No read-only, no
  memory type bits in the listed format (skl05 p.89). The GPU reads GGTT entries uncached (skl05 p.89).
- Software must write PTEs through the BAR alias, not directly to the table memory; the device snoops these writes to
  invalidate cached translations (skl02c-al p.922-923).
- Stolen: data stolen base BDSM (config B0h/5Ch bits 31:20); GTT stolen base = data base minus GTT size (GSMB mirror
  90A4h) (skl02c-al p.149, skl02c-mz p.440). The GTT itself (GSM) is BIOS-preallocated.
- Display and aperture keep using the global GTT (skl05 p.89). The ring, context images, status pages and workaround
  batches are all global-GTT addresses (skl06 p.17-18; skl02c-mz p.781). Ring start must have bits 31:29 zero and map
  "uncached" main memory pages (skl02c-mz p.781, see GAPS).

## 6. Per-process page tables (48-bit, 4 levels, "legacy context") (skl05/kbl05 p.79-110)

Selection is by the context descriptor (section 3): legacy context, 64-bit VA (addressing mode 11b), PDP0 = physical address
of the PML4; PDP1-3 ignored (skl02d p.132). PDP registers in the ring context carry it.

| Level | index bits | entry bits used in 48-bit legacy (skl05/kbl05 p.103-110) |
|---|---|---|
| PML4E | 47:39 | 0 present; 1 R/W ("can not be used for RO pages"); (HAW-1):12 address of PDP table |
| PDPE | 38:30 | same; (1 GB page form: bit 9 null, 7 PAT, 4 PCD, 3 PWT, address (HAW-1):30) |
| PDE | 29:21 | same; (2 MB form: address (HAW-1):21) |
| PTE 4 KB | 20:12 | 0 present; 1 R/W; 3 PWT, 4 PCD, 7 PAT ("indirectly" select memory type); 9 null (tiled resources: reads 0, writes dropped); (HAW-1):12 address. Other low bits ignored |

- "In 64b Legacy, R/W in PML4/PDP/PD entry can not be used for RO pages" (kbl05 p.81-83): only the leaf R/W bit can make
  a page read only. The GPU does not support supervisor mode, U/S is ignored in legacy formats (p.109).
- HAW = 39 for client parts (kbl05 p.85). IA32e-style bits (XD, A, D, U/S) belong to advanced mode only (p.111-125).
- The page walker loads entries on demand; no PD preload. Adding pages needs nothing; removing pages needs a TLB
  invalidate (kbl05 p.134, text about 32b legacy but stated generally for removals).
- Paging structures must be write-back memory: "GPU does not support any memory type but WB when accessing paging
  structures" (skl05 p.111-125, advanced-mode entry pages).
- Walker memory is the driver's ordinary memory; A/D bits are not written in legacy mode as far as stated (GAPS).

### Faults (skl05 p.151-152)

Only legacy faulting is usable ("unrecoverable"): a not-present or forbidden access signals a fatal error and the hardware
"may get stuck" until a GPU-only reset. Fault register 4094h (FAULT_REG): bit 0 valid (write by SW clears), 2:1 level
(PTE/PDE/PDPE/PML4E), 10:3 source id, 14:12 engine (000 = GFX) (skl02c-al p.106). Descriptor fault handling field must be
"fault and hang" (00b) for legacy contexts (skl02d p.131). There is no hardware scratch page mechanism in the manuals: a
scratch page is just a present entry the driver installs.

### TLB invalidation

| Method | Detail | Source |
|---|---|---|
| Context switch | the walker treats the context reload message from the CS as a form of TLB invalidation | skl05 p.147 |
| MMIO 4260h (render TLB control) | write bit 0 = 1; hardware clears when done; engine pipeline must be flushed and have no memory accesses outstanding | skl02c-mz p.741 |
| PIPE_CONTROL "TLB Invalidate" | needs CS stall in the same command; see 8 | section 8 |
| After an engine reset | software is expected to issue a "TLB invalidate" before using the engine again | kbl05 p.135 |

Which of these covers the HDC's private mini TLB: GAM sends HDC invalidations itself as part of a global invalidate
(skl05 p.148-151). Intermediate walk caches (PML4/PDP/PD) are separate from the final TLB (skl05 p.138); see GAPS.

### Memory types: PAT and MOCS

- Private PAT registers: 40E0h (PAT index low), 40E4h (PAT index high), 40E8h private PAT (and 40ECh per the MOCS text)
  (skl02c-mz p.525-527, p.663; skl05 p.156). Entry format on the "PAT Index" page: 1:0 memory type (0 UC, 1 WC, 2 WT, 3 WB),
  3:2 target (0 eLLC, 1 LLC, 2/3 both), 5:4 age, 9:8 class of service (skl02c-mz p.525). The "Private PAT" page gives a
  byte format: 1:0 (0 uncached with fence, 1 WC, 2 WT, 3 WB), 3:2 cache target, 5:4 age; its bits 15:8 = PPGTT private
  PAT, 7:0 the other (p.664). The mapping of PTE bits PAT/PCD/PWT to a PAT entry is not given (GAPS).
- MOCS field in state: bits 6:1 = table index, 64 entries (skl02d p.335). Two tables, both per context and saved in the
  image (skl07 p.60-63): GFX MOCS 0-63 at C800h+4*n (LLC/eLLC control) and LNCF MOCS 0-31 at B020h+4*n (L3 control, two
  16-bit entries per register by the sizes B020-B09F). Index 63 (and 62 in GAMT) is reserved for hardware (skl05 p.154, 156).
- GFX MOCS bits (skl05 p.156-158): 1:0 LeCC (0 use page table, 1 UC, 2 WT, 3 WB), 3:2 target (0 from page table,
  1 LLC, 2/3 LLC+eLLC), 5:4 age, 6 no allocate on miss, 7 reverse skip, 10:8 skip caching, 13:11 fault mode (0),
  14 snoop (client parts: do not set), 16:15 class of service.
- LNCF MOCS bits (skl05 p.154-155): 0 enable skip caching, 3:1 skip control, 5:4 L3 cacheability (01 UC, 11 WB,
  00 = from binding table index, direct EU accesses only).
- Ring, batch, context and store-dword accesses take their type from the GTT only (skl05 p.153). PPHWSP is snooped.
  Do not set MOCS snoop on client parts. Batch buffers should not be mapped as snooped PCI memory (skl03 p.18).

## 7. Commands

MI commands: DW0 bits 31:29 = 0, 28:23 = opcode. Command sequences in ring and batch must be QWord aligned and padded
(skl06 p.5). PPGTT batch = non-privileged; GGTT batch and ring = privileged (skl06 p.48).

| Command | Opcode | Layout / notes | Source (skl02a) |
|---|---|---|---|
| MI_NOOP | 00h | bit 22 write NOPID, 21:0 value | p.979 |
| MI_USER_INTERRUPT | 02h | raises user interrupt, parsing continues | p.1028 |
| MI_ARB_CHECK | 05h | preemption point in execlist mode; not allowed in indirect-ctx / per-ctx batches | p.913 |
| MI_ARB_ON_OFF | 08h | bit 0: context switch (preemption) enable. Privileged (NOOP in user batch). Always use as off/on pair; lite restore still possible while off; a wait or ring-empty while off hangs | p.915-916 |
| MI_BATCH_BUFFER_END | 0Ah | | p.924 |
| MI_STORE_DATA_IMM | 20h | bit 22 use global GTT (privileged only), bit 21 QWord, 9:0 length = total-2 (2 dword, 3 qword); DW1-2 address [47:2]; DW3.. data. Write only "eventually" complete, not ordered with the pipeline | p.1004-1005 |
| MI_LOAD_REGISTER_IMM | 22h | 11:8 byte write disables, 7:0 length = total-2 (1 for one pair; 2n-1 for n pairs); DW1 offset [22:2], DW2 data. Needs a preceding stalling flush for most registers; not for 8800-88FFh or >= C0000h | p.958-959 |
| MI_BATCH_BUFFER_START | 31h | DW0: bit 8 address space (1 = PPGTT), bit 22 second level (ignored in ring), bit 16 add BB_OFFSET, 15 predication, 10 resource streamer, 7:0 length 1; DW1-2 address [63:2], 63:48 canonical | p.926-930 |

- A batch ends with MI_BATCH_BUFFER_END or chains. Hardware over-fetches: the 4 KB page after the batch must be mapped
  (skl02a p.926). Batch is QWord aligned and a multiple of QWords (skl03 p.18).
- A child of a PPGTT batch can only be PPGTT, enforced by hardware even with privilege checks disabled (skl02a p.927;
  GFX_MODE bit 0 note, skl02c-al p.918). Before a second level start from privileged code, zero SBB_STATE (p.926).

### What a PPGTT (non-privileged) batch can do (skl06 p.48-51; kbl06 p.48-52)

- Turned into NOOP / address space denied: MI_UPDATE_GTT, MI_STORE_DATA_INDEX, MI_ARB_ON_OFF, MI_DISPLAY_FLIP,
  MI_SET_CONTEXT, any global-GTT variant of SDI/SRM/LRM/SEMAPHORE_WAIT/ATOMIC/COPY_MEM_MEM/REPORT_PERF/COND_BB_END,
  LRI/LRM/LRR to a privileged register; PIPE_CONTROL post-sync to GGTT, store-data-index or privileged LRI.
- MI_STORE_REGISTER_MEM still READS any register (only a global-GTT write is dropped). User batches can therefore read
  MMIO state.
- Non-privileged writable registers (RCS): 7000h CACHE_MODE_0, 7004h CACHE_MODE_1, 7008h GT_MODE, 7034h L3 config,
  E400h/E404h TD_CTL/2, B118h L3SQCREG4, 2094h NOPID, 20C0h INSTPM, pipeline statistics 2300-2340h and 22C8-22F8h,
  2448-2450h, SO counters/offsets 5200-528Ch, predicate 2400-2418h, 241Ch, 23BCh, 3DPRIM 2420-2440h, dispatch dims
  2500-2508h, 2290h, BB_OFFSET 2158h, CS_GPR 2600h (32 DW), OA 2360h/2364h/2B00h, PERF_CNT 91B8-91C4h.
- Of these, B118h, 2B00h and 91B8-91C4h are NOT in the render context image list (skl07 p.58-66): a client's write can
  stay for the next client. The driver must restore them itself (GAPS).
- "Command privilege violation" is only an EIR report; the EMR note says that bit is not dependable and must not be
  unmasked (skl02c-al p.584).
- GFX_MODE bit 0 "privilege check disable" must stay 0.
- FORCE_TO_NONPRIV: 12 registers 24D0h-24FCh, each opening one more register to user batches; default 2094h
  (skl02c-al p.674-679).

## 8. PIPE_CONTROL (skl02a p.1057-1064; skl07 p.48-53)

6 DWords: DW0 header type 31:29=3, 28:27=3, 26:24=2, 23:16=0, 7:0=4 (value 7A000004h). DW1 flags. DW2 address [31:2]
(QWord aligned for post-sync). DW3 [15:0] address [47:32]. DW4-5 immediate data.

| Bit | Flag | Documented rules |
|---|---|---|
| 26 | Flush LLC (frame buffer lines) | needs post-sync = write immediate |
| 24 | destination 1 = GGTT, 0 = PPGTT | ignored when no write |
| 23 | LRI post-sync (DW3 to MMIO offset in address) | post-sync field must be 0; GPGPU mode: CS stall pipe control first |
| 21 | store data index | index into PPHWSP (dest PPGTT bit 0) or global HWSP (GGTT bit 1) in execlist mode |
| 20 | CS stall | waits for all earlier flushes to complete |
| 19 | global snapshot count reset | never use |
| 18 | TLB invalidate (all render engine TLBs after flush) | needs CS stall (or a post-sync op) or nothing is invalidated |
| 16 | generic media state clear | needs CS stall; in GPGPU mode a CS stall pipe control first |
| 15:14 | post-sync: 0 none, 1 write immediate QWord, 2 PS depth count, 3 timestamp | GPGPU mode: CS stall pipe control first |
| 13 | depth stall | only with depth count writes; not with RT flush |
| 12 | render target cache flush | must be 0 for read fences/depth count/timestamp; not with depth stall; needed for write fences |
| 11 | instruction cache invalidate | independent |
| 10 | texture cache invalidate | needs CS stall for GPGPU |
| 9 | indirect state pointers disable | needs CS stall; afterwards push constants must be re-programmed |
| 8 | notify (sync completion interrupt) | |
| 7 | pipe control flush enable | waits for earlier post-sync ops |
| 5 | DC flush (L3 data) | coherent lines only with L3SQCREG4 "flush coherent lines" |
| 4 | VF cache invalidate | a null PIPE_CONTROL (all 0) must precede; post-sync must be a write/count/timestamp |
| 3 | constant cache invalidate | |
| 2 | state cache invalidate | |
| 1 | stall at pixel scoreboard | ignored with depth stall; 0 for read fences/queries |
| 0 | depth cache flush (depth, stencil, HiZ) | 0 for read fences/queries |

- A PIPE_CONTROL with no arguments is "Invalid" (skl07 p.52), yet the VF rule asks for a null one (contradiction, GAPS).
- End of pipe / breadcrumb: CS stall + post-sync write immediate + the write-cache flush bits needed; write-cache flush
  bits alone do not guarantee global visibility; the post-sync write is a fence behind the earlier writes, optionally with
  Notify for the interrupt (skl07 p.49).
- Read-only caches must be invalidated (top of pipe) before new data is used; software guarantees no accesses to them are
  outstanding (skl07 p.48).
- At most 8 (skl07 p.51; another line on the same pages says 32) pipe controls outstanding on 3D; 1 on the media pipe.
- MI_SEMAPHORE_SIGNAL / MI_ATOMIC with post-sync count like PIPE_CONTROL (skl06 p.46).

### Breadcrumbs and status

- MI_STORE_DATA_IMM / PIPE_CONTROL write to PPGTT or GGTT; PPHWSP dword offsets: 4 ring head (auto report /
  MI_REPORT_HEAD), 16 cumulative context run time, 17 element-switch flag, 18-23 timestamps, 24-27 semaphore wait; rest
  free (skl02d p.411-412; index store lands there).
- Global HWSP (HWS_PGA 2080h, 4 KB global-GTT page, bits 31:12; required in execlist mode for the status reports):
  DW0 ISR copy, DW4 ring head, DW16-27 context status (6 QWords), DW31 last written status offset, DW48-1023 free
  (skl02c-al p.971; skl02d p.281-285).
- Automatic ring head report (ring control bits 2:1) must be off with execlists (skl02c-mz p.776-778).

### Interrupts

Render bits (same layout for IMR 20A8h, HWSTAM 2098h; 1 = masked, reset all masked): 0 user interrupt, 3 command parser
master error, 4 PIPE_CONTROL notify, 6 timeout counter, 7 page fault, 8 context switch, 9 TR invalid tile, 10 L3 counter
save, 11 wait on semaphore (skl02d p.56-57; skl02c-al p.1095, p.969). HWSTAM note: at most one bit unmasked, and IMR clear
too. The GT interrupt registers that route these to the CPU (GT Interrupt 0 Definition etc.) are needed only if interrupts
are used (skl02c-al p.917 ff.; not extracted).
Errors: EIR 20B0h (write 1 clears, except page table error bit 4 and instruction error bit 0: reset only), EMR 20B4h
(default FFh all masked, bits 31:8 must be 1), ESR 20B8h (current) (skl02c-al p.582-587).

## 9. Engine initialisation (render, execlists)

The manuals give no single init sequence. Documented pieces:

| Step | Register / action | Source |
|---|---|---|
| wake the render domain | section 2 | skl13 p.4 |
| global GTT ready for HWSP, rings, images | section 5 | |
| status page | HWS_PGA 2080h = GGTT address of a 4 KB page | skl02c-al p.971 |
| interrupt masks | IMR 20A8h, HWSTAM 2098h (reset: all masked); EMR 20B4h | skl02d p.56; skl02c-al |
| execlist enable | GFX_MODE 229Ch bit 15, masked write (bit 31 = write enable). Keep bit 0 (privilege check disable) 0. Bit 9/bit 7 (PPGTT enable, 48-bit) are ring-buffer-mode controls; the descriptor decides in execlist mode. Change only after a full reset, before any command | skl02c-al p.918-920 |
| parser running | MI_MODE 209Ch (masked): bit 8 stop rings = 0; bit 9 = rings idle (RO) | skl02c-mz p.452-455 |
| first context | context with restore inhibit whose ring sets up all state; registers inside the image (MOCS, L3CNTLREG, chicken bits) set with LRI in that context are then saved with it | skl06 p.23; skl07 p.56 |

- MMIO registers that are part of the context must be written by commands (LRI/LRM/LRR) in the context, not from the CPU;
  in execlist mode there is no active context when idle (skl07 p.56).
- Masked registers: bits 31:16 enable writing 15:0 (GFX_MODE, MI_MODE, INSTPM, RESET_CTRL...).
- CXT_SIZE 21A8h defaults correctly; no need to write (skl02c-al p.386; KBL page shows default 0, kbl02c-al).
- R_PWR_CLK_STATE 20C8h: bit 31 enable (else ignored), slices/subslices requested in the state format (bit 18 enable +
  17:15 slice count; 7:4 EU max, 3:0 EU min, even values 2..8) (skl02d p.409-410). The register page says "Valid
  Projects: SKL:GT3, GT4" (skl02c-mz p.639). Not writable from CPU MMIO; "NON-SLM indication" is the only field a ring
  may change by LRI after a CS-stall + HDC flush (p.639).
- Boot-time register settings required by workarounds: section 13.

### L3 / SLM configuration (skl07 p.746-752; skl02c-al p.1103)

- L3CNTLREG 7034h (in the context image, LNCF section): 31:25 all-client ways, 24:18 DC ways, 17:11 read-only ways,
  9 hang on uncorrectable error (then URB/SLM must be zeroed first), 8 GPGPU credit mode, 7:1 URB ways, 0 SLM mode
  enable (skl02c-al p.1103-1105; 8 KB per way on GT2, 16 KB on GT3; even values only). Register default shows 0
  although fields show defaults of 30h. With all-client non-zero, DC and RO must be 0; all ways must be assigned; no odd values. It is in the non-privileged
  register list: a client can change its own.
- Change only with the pipeline completely flushed: PIPE_CONTROL (CS stall, HDC/DC flush, RO invalidate as needed), then a
  second PIPE_CONTROL (CS stall, HDC flush), then the LRI. SLM mode change: CS-stalling flush before and after; coherent
  lines need L3SQCREG4 "flush coherent lines" first (skl07 p.747, p.749).
- SLM: 64 KB per L3 bank, software managed, contents "uninitialized after creation", not coherent with memory
  (skl07 p.174, p.749). URB and SLM have no automatic initialisation (p.753). Hardware never clears them.
- After a GFX soft reset, send a PIPE_CONTROL with read-only invalidation before any new context (L3 read-only lines may
  survive) (skl07 p.749).

## 10. Between contexts: what carries over

| State | What the manuals say | How it can be cleared, as documented |
|---|---|---|
| Registers in the context image | saved/restored per context (section 4) | restore of the next context's image; NOT done when restore is inhibited |
| Registers not in the image but user writable (B118h, 2B00h, 91B8-91C4h) | stay | driver writes them back (LRI in ring before/after each job, or per-context batch) |
| Coherent L3 lines | not flushed at context switch (workaround 0572) | L3SQCREG4 bit 21, PIPE_CONTROL DC flush, clear bit 21, in the indirect context batch (skl16 p.17) |
| Render, depth, DC, L3 write caches | | PIPE_CONTROL bits 12, 0, 5 + CS stall |
| RO caches (instruction, texture, constant, state, VF) | | PIPE_CONTROL bits 11, 10, 3, 2, 4 |
| TLBs | context reload acts as invalidation | section 6 |
| Indirect state pointers, media state | saved/restored unless invalidated | PIPE_CONTROL bits 9, 16 |
| SLM, URB | software managed, not initialised by hardware | URB: 3DSTATE_URB_CLEAR (skl02a p.245); SLM: a kernel (SCRUB.md) |
| EU GRF, flags, thread state | nothing about clearing between contexts found. KBL only: a register EU_GRF_CLEAR at E550h exists (31:0 GRF_CLEAR, listed RO, no description; kbl02c-al p.591) | GAPS |
| CS_GPR, predicate, statistics counters | in the image | image restore |
| Sampler/other internal buffers | not stated | GAPS |

Ways software can run its own commands at each switch:
- RCS_INDIRECT_CTX (21C4h: address 31:6, size in cache lines 5:0, up to 63; 0 = off) with RCS_INDIRECT_CTX_OFFSET (21C8h:
  bits 15:6 = offset in cache lines; default 980h i.e. field 26h; not below 5; below the RS context start). Executed during
  context restore, between CS and SVG engine context by default, not on power restore (skl02c-al p.1083-1088).
- BB_PER_CTX_PTR (21C0h: address 31:12, bit 0 valid, bit 1 RS enabled). Executed after restore, before the ring; not
  preemptible (p.156-158).
- Both are read from the image, so only the driver sets them. Forbidden inside: MI_ARB_CHECK, MI_WAIT_FOR_EVENT,
  MI_BATCH_BUFFER_START, semaphore signal/poll, MI_SUSPEND_FLUSH, draws and walkers, binding-table/constant commands and
  others (full lists on the pages). Indirect ctx batch ends with MI_BATCH_BUFFER_END per the list wording (GAPS).
- Global workaround batch buffer: do not enable with execlists (skl16 p.40; kbl16 p.16).

## 11. Reset of the render engine alone

| Order | Action | Source |
|---|---|---|
| 1 | (engine stop, optional) MI_MODE bit 8 = 1 (masked write 01000100h), wait bit 9 = 1. Not part of the reset text | skl02c-mz p.453-454 |
| 2 | RESET_CTRL 20D0h: set bit 0 "request reset" (masked: 00010001h); poll bit 1 "ready for reset". Hardware then allows no context switch and finishes a switch in progress | skl02c-mz p.766-767 |
| 3 | read EXECLIST_STATUS to learn which context is in hardware (that one gets reset). Clearing bit 0 instead resumes execution | p.766 |
| 4 | GDRST 941Ch: write bit 1 (render) = 1 (bit 0 = full GT, 2 media, 3 blitter, 4 VE); hardware clears it when done; "non-posted" | skl02c-al p.781-783 |
| 5 | request-reset and ready bits clear by themselves with the engine reset | skl02c-mz p.766 |
| 6 | invalidate TLBs before using the engine again | kbl05 p.135 |
| 7 | PIPE_CONTROL with read-only invalidation before the first new context | skl07 p.749 |

- A not-ready engine / not-clearing GDRST: no timeout or fallback documented (workaround 0803 SKL until C0: do a full
  reset when a GAM fault is pending).
- Lost: EIR (skl02c-al p.582), CTX_TIMESTAMP (p.391). Not reset: TIMESTAMP 2358h (skl02c-mz p.762). Which other render
  registers (GFX_MODE, HWS_PGA, chicken bits, MOCS, L3) lose their value is not stated (GAPS). The context that was
  resident is not saved; an engine reset "means the context is complete or taken out" (kbl05 p.135).
- PCIe device (function level) reset covers most of the walker but not IOMMU-facing state (kbl05 p.135).

## 12. Progress and hang registers

| Register | What it shows | Source |
|---|---|---|
| ACTHD 2074h | dword being parsed: GGTT/PPGTT address [31:2] in a batch, ring offset in the ring | skl02c-al p.27 |
| 2140h / 2168h | batch head, low and upper dword | skl02c-al p.154; skl07 p.57 |
| 2034h ring head | bits 20:2 offset, 31:21 wrap count | skl02c-mz p.779 |
| 2030h ring tail | bits 20:3 | p.782 |
| 2068h IPEHR | saved per context; no register description for render | skl07 p.58 |
| 2234h EXECLIST_STATUS, status buffer | which context, why it switched | section 3 |
| 209Ch bit 9 | parser and arbiter idle | skl02c-mz p.453 |
| 2358h TIMESTAMP (36 bit), 23A8h CTX_TIMESTAMP (32 bit, toggles 8 times slower than the reported timestamp's bit 3) | time base unit not given | skl02c-mz p.762, skl02c-al p.391 |
| 2178h/217Ch watchdog control/threshold | bits 30:0 of control: 0 counts, 1 stops; bit 31 clock source; raises interrupt bit 6; saved per context; counter cleared on switch | skl02c-mz p.1336-1337, skl06 p.42 |
| EIR 20B0h / ESR 20B8h, FAULT_REG 4094h | errors, page faults | sections 6, 8 |

There is no documented "instruction done" style register for the render units in these volumes (GAPS).
Preemption by submitting another list happens only at preemption points (MI_ARB_CHECK, element boundary, primitive and
walker boundaries...); it is not a way to stop a shader loop (skl06 p.45-46).

## 13. Workarounds (render engine and memory)

Sources: skl16 (SKL), kbl16 (titled for SKL/BXT/GLK, with KBL steppings), register pages. No CFL or CML workaround volume
was supplied (GAPS). Page numbers are PDF pages.

### 13a. The driver (kernel side) has to do these

| Id / name | Chips, steppings | What to do | Source |
|---|---|---|---|
| 0572 WaFlushCoherentL3CacheLinesAtContextSwitch | SKL, KBL forever | in the indirect context batch: set bit 21 of B118h, PIPE_CONTROL with DC flush, clear bit 21 | skl16 p.17, kbl16 p.7 |
| (register page) indirect context | SKL (render) | RCS_INDIRECT_CTX batch must always reset "Disable Gather at Set Shader Common Slice" by LRI, offset register left at default. Register/bit not identified (GAPS). The KBL page does not have this note | skl02c-al p.1085-1088 |
| 0540 WaForceContextSaveRestoreNonCoherent | SKL forever (not in kbl16) | at boot set bit 5 of 7300h (masked) | skl16 p.16 |
| 0550 WaForceEnableNonCoherent | KBL until D0 | at boot set bit 4 of 7300h (masked) | kbl16 p.5 |
| 0776 WaBarrierPerformanceFixDisable | SKL from E0 | set bit 14 of 7300h | skl16 p.33 |
| 0556 Wa4x4STCOptimizationDisable | SKL, KBL forever | set bit 6 of 7004h, at boot and in every save/restore path (client-writable register) | skl16 p.16, kbl16 p.5 |
| 0551 WaDisableMidThreadPreempt | SKL, KBL forever ("until B0" in the text) | disable GPGPU mid-thread preemption (register not named; 20E4h bits 2:1 select the GPGPU preemption level, skl06 p.46) | skl16 p.16, kbl16 p.5 |
| 0838 | all Gen9 | set bits 3:1 of 0D00h | skl16 p.38, kbl16 p.13 |
| 0703 WaDisableL3ErrorDetectionHangOnError | SKL from B0 | set bit 9 of L3CNTLREG (7034h) for GPGPU contexts | skl16 p.23 |
| 0831 WaDisableSamplerPowerBypassForSOPingPong | SKL, KBL forever | disable sampler power bypass (register not given) | skl16 p.36, kbl16 p.12 |
| 0837 WaSpuriousIOMMUFaults | SKL, KBL all | IOMMU context entry present, page tables not present | skl16 p.37, kbl16 p.12 |
| 0872 | SKL all; KBL all except GT4 | never enable the global workaround batch with execlists | skl16 p.40, kbl16 p.16 |
| 0867 | KBL all | never use fault-and-halt in HDC/EU | kbl16 p.15 |
| 0866 | KBL A0/B0 | PIPE_CONTROL with invalidation at the end of ring/batch before idle and preemption | kbl16 p.15 |
| 0875 | KBL A0/B0 | with a TLB invalidating fence: disable TRTT (preferred) or disable lite restore and CS-stall before and after | kbl16 p.16-17 |
| 0860 / 0864 | KBL A0/B0 | set bit 22 of 9400h (GAM clock gating off) | kbl16 p.13-14 |
| 0865 | KBL A0/B0 | set bit 28 of 4AB8h (no dynamic credit sharing) | kbl16 p.14 |
| 0574 WaDisableSDEUnitClockGating | KBL until B0 | set bit 14 of 9430h | kbl16 p.7 |
| 0581 WaSetVfGuardbandPreemptionVertexCount | KBL until B0 | write FFFF0020h to 83A4h | kbl16 p.7 |
| 0538 WaSkipStolenMemoryFirstPage | KBL until B0 | do not use the first page of stolen memory | kbl16 p.5 |
| 0803 | SKL from C0 (table column; read as affected range GAPS) | GAM faults pending make the GFX reset not complete: do a full reset if a GAM fault occurred | skl16 p.35 |
| 0917 | KBL until F0 | non-render engine reset may hang under traffic (not render) | kbl16 p.21 |
| 0910 | KBL early | PASID table pointer (advanced mode only) | kbl16 p.21 |
| 0540-like WaProgram L3 RO after reset | all | RO invalidate after GFX soft reset (section 11) | skl07 p.749 |
| 0876 WaForceCsStallOnTimestampQueryOrDepthCount | SKL, KBL GT4 | CS stall on timestamp/depth count post-syncs, or "flush enable" PIPE_CONTROLs around batches | skl16 p.41, kbl16 p.18 |
| 0596 | SKL until H0 | lite restore during a semaphore wait can skip the wait | skl16 p.18 |
| 0763 | SKL forever | if preemption by context switch is disabled and a wait is met, set "inhibit sync context switch" to keep DOP clock gating | skl16 p.32 |
| 0711 | SKL forever | no MI_SEMAPHORE_SIGNAL in the per-context batch | skl16 p.26 |
| 0800/0808 | SKL from B0 | "backup 4AAC flush" (unexplained, GAPS) | skl16 p.35 |
| 0717 | SKL from B0 | mask-based TLB shootdown must mask the lookup address (SVM style) | skl16 p.27-28 |
| 0729 | SKL from A0 | keep render powered when OA used for media only | skl16 p.28 |
| 0755, 0290 | SKL (C0 / all) | before MI_WAIT_FOR_EVENT, STATE_BASE_ADDRESS, PIPELINE_SELECT in GPGPU: PIPE_CONTROL CS stall + RT flush | skl16 p.11-12, p.30-31 |
| EMR note | SKL | never unmask command privilege violation (bit 2) | skl02c-al p.584 |
| Ring control note | SKL | automatic head report off with execlists | skl02c-mz p.776-778 |

The "Valid Steppings" column says "SIWA_FROM_x" / "UNTIL_x" without saying whether x itself is affected (GAPS).

### 13b. Command-stream rules that fall on whoever writes the batch (userspace, listed for completeness)

PIPE_CONTROL rules of section 8; 0245 (MEDIA_VFE_STATE after set-context or media state clear); 0249/0750
(MEDIA_STATE_FLUSH before batch end), 0240, 0243; 0642 (null CC state pointers before pipeline switch, GPGPU); 0673
(CS stall before post-sync in GPGPU); 0689 (null PIPE_CONTROL before VF invalidate); 0743 (SKL until G0); 0794 (MI_FLUSH
before MEDIA_VFE_STATE); 0796 (from E0); 0765/0210/0798/0816 (disable mid-draw preemption for some topologies/instancing);
0832, 0878 (push constants); 0877 (no header-only PS dispatch); 0696; 0742 (RS control) (skl16 p.5-44). KBL also 0566
(until D0, patching a preempted GPGPU context image at 0E90h), 0699, 0909, 0915 (kbl16 p.5-21). Shader-compiler and
surface-state items (0236-0288, 0517, 0709 etc.) do not concern the core. Display items are out of scope.

## 14. Differences between the chips (as documented)

| Topic | SKL | KBL | CFL / CML |
|---|---|---|---|
| ids, steppings | section 1 | section 1 | section 1 |
| GT configs | GT1F..GT4 | GT1F..GT3 (GT4 named in workarounds) | GT1F..GT3; CML GT1F, GT2 |
| workaround list | skl16 | kbl16 | none supplied; CFL "GT baseline = KBL R G0" plus ECOs (cfl01 p.17); CML GT versions "CFL C0/E0/F0" (cml01 p.13) |
| context image, ring context layout | skl07 | no kbl07; KBL volumes add nothing different found | no volumes |
| commands, registers used here | | KBL vol02c pages for the registers in these notes match SKL except: CXT_SIZE default 0; EMR default shown as all ones; no gather-reset note on INDIRECT_CTX; register-poll semaphore allowed in indirect ctx | |
| privileged list, CSB, descriptor | skl06 | kbl06 same text | |

## 15. Not read or not covered here

All 22 volumes exist. Read for these notes: the relevant parts of skl/kbl 06, 16; skl/kbl 02c register pages named above;
skl 02a (MI commands used, PIPE_CONTROL), 02d, 03 (part), 04, 05 and kbl 05 (translation, TLB, MOCS), 07 (context
image, PIPE_CONTROL, L3/SLM), 13, cfl/cml 01, kbl 04. Not read in detail: the EU ISA, sampler, media and 3D state
chapters of vol07; vol02a/02d state commands needed to build a state-clearing batch (PIPELINE_SELECT,
MEDIA_VFE_STATE, GPGPU_WALKER, shader encoding; now in SCRUB.md); GT
interrupt routing registers; vol12 display (only searched); skl02b.

## 16. Second pass: answers from 22 more volumes

Marks: [G9] Gen9 manual (skl, kbl, apl = Apollo Lake / BXT, a Gen9 part); [G8] Broadwell/Cherryview only; [G11] Ice Lake
only. A neighbour's manual is evidence, not proof. "Check" = what would show at run time.

### 16.1 Force wake (gap 11)
- [G8] Register A188h protocol (bdw-vol02c-registers p.535-537): bits 15:0 are per-software-thread request bits, 31:16 the
  write mask. A newly loaded driver first clears all (write FFFF0000h); pick a bit n nobody else uses; write bit n and
  n+16; poll 130044h bit n until 1; work; write only n+16; before setting again, see bit n read 0.
- [G9] A278h/0D84h are not given a protocol page; 0D84h has the same 16+16 mask convention (skl02c-al p.569; same in
  kbl02c-al, icl [G11]). [G8 CHV] has its own request/ack pair with the same per-thread scheme (chv-vol02c p.1115-1116),
  at other addresses that do not apply here.
- Check: write one bit, poll the same bit of D84h with a time limit; then release and see it drop. A bit already reading
  1 in D84h before the request belongs to someone else.
- [G8] CHV ELSP page: hold force wake while writing the four ELSP dwords (chv-vol02c p.325).

### 16.2 Context image on KBL (gaps 2, 3)
- [G9] The register state context table of kbl-vol07 (p.59-74) equals the skl07 table: 510 rows compared by script
  (description offset, unit, size, DW offset), one difference only in a truncated multi-value LRI header text at DW 1660h.
  Same end at 3150h + 8192 DW. No CFL/CML volumes.

### 16.3 Status buffer (gaps 5, 6)
- [G9] HWSP layout: DW31 holds "last written status offset" (skl02d p.285). [G11] agrees in form: its buffer starts at
  DW28h, the offset is at DW47h, the upper dword of the last QWord of that region (icl-vol08 p.48-49). So DW31 = upper
  half of "QW7" for Gen9; the "lower byte of this QWord" wording is loose. Check: after one submission, DW31 bits 2:0
  should index the newest non-empty entry in DW16-27.
- CSB pointer register (23A0h): no volume of any generation here gives the Gen8/9 field layout. [G11] only says a read
  pointer in it selects the entry returned by a separate read register (icl-vol02c-al p.270-272).

### 16.4 Submission rules (gaps 7, 8, 9)
- [G9 APL, BXT C0] Never submit a context whose ring head equals its tail (WaIdleLiteRestore 0522) and set force restore
  when resubmitting a preempted context (0523) (apl-vol08 p.5). [G8] BDW and CHV state the same for all submissions and
  preempted contexts (bdw-vol02c p.481, chv-vol02c p.325-326). Following it on all chips costs a few NOOPs of tail.
- [G9 APL] Render CS, execlists: keep arbitration off during context restore: MI_ARB_ON_OFF(disable) in RCS_INDIRECT_CTX,
  MI_ARB_ON_OFF(enable) as the last command before MI_BATCH_BUFFER_END in BB_PER_CTX_PTR, for every context; not needed
  if nothing can preempt it (no second submission while it runs) (apl-vol02b p.33; also [G8] bdw-vol15 p.22, chv-vol16).
  The SKL and KBL register pages do not carry this note.
- Force restore (descriptor bit 2) is the defined way to defeat an LRCA/CCID match; force PD restore (bit 1) for changed
  page directories (skl02d p.132).

### 16.5 Reset and stop (gaps 12-15)
- [G8] CHV: "Stop Rings can be used by SW before resetting the engine"; it must not be used to pause and resume batches
  (chv-vol02c p.1124). Check: MI_MODE bit 9 reads 1 before the reset request.
- No volume gives a time limit for ready-for-reset or for GDRST to clear. [G11] RESET_CTRL text is the same
  (icl-vol02c-mz p.800).
- [G9] FORCE_TO_NONPRIV registers are privileged, global (not per context) and power context save/restored
  (skl02c-al p.679; kbl02c-al p.681) (gap 32).
- [G9] PCI command has an MMIO mirror at 912Ch (bit 2 bus master, listed R/W) (skl02c-mz p.441). Whether writing the
  mirror changes bus mastering is not said. Check: read it next to config 04h.
- [G9] GDRST bit 0 is defined as render + media + blitter (skl02c-al p.781-783); nothing says display.

### 16.6 Global GTT (gaps 25, 26)
- [G9 APL] GFX_FLSH_CNT 101008h (write only): any write flushes the graphics TLB in the GUNIT; value ignored
  (apl-vol02b p.268). CHV and ICL list the same address [G8, G11] (chv-vol02e p.54; icl-vol02c-al p.764). SKL/KBL volumes
  do not list it. Use: after a batch of GGTT PTE writes, write it (then a posting read of any register).
- [G9 APL] GGC mirror at 108040h (RO, GMS 15:8) (apl-vol02b p.1043); [G9 SKL] 9094h. Check: compare both with PCI config
  50h on the test machine; prefer config space if the caller can read it.

### 16.7 Page tables (gaps 20, 21, 22)
- [G9] Changing Present 0 -> 1 (or R/W 0 -> 1) needs no invalidation: software "may choose not to"; it only matters where
  the GPU cached a faulted entry for fault-capable contexts (skl05 p.147-148). Removal and downgrades need it.
- [G9] Write-permission violation is a distinct fault code of the walker (seen by the data port) (skl05 p.149); in legacy
  context any fault is fatal for the engine (p.151-152). Check: a test batch writing a read-only page must fault and not
  change the page.
- [G9] Overfetch: the sampler and data port read beyond surfaces and fault if the pages are not mapped; padding rules
  are on skl05 p.304-305. [G8] binding table fetch reads two extra cache lines (bdw-vol15 p.11, chv-vol16 p.11). A client
  that ignores them only hangs itself.

### 16.8 Coherency (gap 24)
- [G9] Two physical address types: MM (main memory, unsnooped) and SM (system memory, snooped in the processor cache)
  (kbl05 p.48). The ring page asks for "Main Memory (uncached)" pages (skl02c-mz p.781); batch buffers mapped as SM are
  treated as MM and not snooped (skl03 p.18). Which of the two a GGTT or PPGTT entry gets on these chips is not said.
  Safe for SPEC's write-back DMA memory only if verified: see GAPS.

### 16.9 L3 and power clock state (gaps 35, 36)
- [G9] GT2 no-SLM configuration 0: URB 384 KB + "Rest" (all clients) 384 KB (skl07 p.747; same table kbl-vol07 p.766).
  With 8 KB per way on GT2 that is URB = 30h and All = 30h, the two field defaults: L3CNTLREG = 60000060h (my
  arithmetic from the register fields, not a printed value). GT3 uses 16 KB per way, so the same value gives double;
  GT4 scales by 3 per p.747 but no per-way size is given. SLM config 1: SLM bit 0 set, URB 128 KB (10h), All 384 KB
  (30h) = 60000021h on GT2 (same arithmetic).
- [G9 APL] Power clock state format has subslice fields: bit 11 subslice count enable, 10:8 count (001, 010, 100b = 1, 2,
  3), 7:4 EU max, 3:0 EU min (apl-vol02c p.29-30). The SKL format page omits them; SKL register page: the register is
  for GT3/GT4 (skl02c-mz p.639). Leaving it at 0 (disabled) on GT2 is the documented "no specific power state".
- [G9] L3SQCREG4 (B118h) reset value 40400000h (skl02c-al p.1118; kbl02c-al p.1132): the value to restore between
  clients (gap 31).

### 16.10 Workaround details (gaps 42, 43)
- [G8] Sampler power bypass disable = masked bit 1 of E184h at boot (bdw-vol15 p.25). Gen9 lists the workaround
  without the register.
- [G11] 4AACh is "media control surface cache invalidate" (RCP/WCP) (icl-vol02c-mz p.159): the meaning of the "4AAC
  flush" in 0800/0808.
- [G8] 7300h bit 5 (ForceContextSaveRestoreNonCoherent) and bit 4 (ForceEnableNonCoherent) both exist on BDW and CHV
  (bdw-vol15 p.23-24, chv-vol16 p.22-23).
- [G9] 0551: 20E4h bits 2:1 select the GPGPU preemption level (skl06 p.46); no value table found.

## 17. Clock and power of the render engine

Marks as in section 16. Important: the SKL, KBL and APL register volumes here contain NO register in A000h-AFFFh (the
power-management block), and no volume lists frequency-capability registers. Everything about requesting a clock below is
[G8] and unproven for Gen9.

### 17.1 Frequency request and status [G8: bdw-vol02c-registers; CHV in brackets]

| Offset | Register | Fields | Page |
|---|---|---|---|
| A008h | RP_FREQ_NORMAL, software request | 31 turbo disable; 30:24 requested P-state in units of 100 MHz; 23:18 offset the energy-efficient logic may fall, 100 MHz steps; 17:14 energy policy | p.1412 (chv p.1178 same) |
| A00Ch | video turbo request | same layout | p.1415 |
| A004h | request hysteresis 5:0, 1.28 us units | | p.1413 |
| A01Ch | RP_STATUS0 | 13:7 current actual ratio, 6:0 previous ratio ("MLC ratio"); 19:16 gear; 15 last request was turbo | p.1366. CHV has no frequency fields there (chv p.1126) |
| A024h | RP_CTRL | 10:9 who writes the PCU request: 00 GT writes nothing (reset), 01 either by turbo mode, 10 A008h, 11 A00Ch; 7 hardware up/down counters enable; 8 media counts as busy; 11 media turbo | p.1360-1362 |

Units: 100 MHz on Gen8 (register text; A014h example "6 = 600 MHz"). Gen9 unit: not in any volume here (GAPS).

So on Gen8 a driver asks by writing the ratio to A008h bits 30:24 with A024h bits 10:9 = 10b, and reads A01Ch.

### 17.2 Limits (lowest, efficient, highest)

- No register in any volume gives RP minimum, efficient or maximum ratio, in GT space or in the memory controller.
- [G9] The CPU can reach memory controller registers through graphics MMIO 140000h-147FFFh ("MCHBAR aperture", alias of
  the device 0 MCHBAR; CPU access only, command-stream LRI is dropped and SRM returns 0) (skl05 p.14). Which offsets in
  it hold frequency limits is not listed.
- A014h (interrupt limiter) holds software-chosen up/down bounds (30:24, 22:16), not hardware capabilities [G8] (p.1410).

### 17.3 Hardware's own up/down thresholds [G8]

| Offset | Meaning (24 bits, 1.28 us units) | Page |
|---|---|---|
| A068h / A06Ch | evaluation interval up / down | p.1414, p.1407 |
| A02Ch / A030h | busy/idle threshold for raise / lower (meaning set by mode bits in A024h) | p.1408, p.1406 |
| A010h | idle time-out that raises the "down" interrupt | p.1409 |
| A014h | ratios above/below which up/down interrupts are suppressed | p.1410 |
| A050h/A054h, A05Ch/A060h | time and busy time in the current up, down interval | p.347-350 |
| A058h, A064h | busy time of the previous up, down interval | p.1288, p.1287 |

- [G9] Interrupts exist on Gen9 (names only): GT interrupt 2 (ISR 44320h, IMR 44324h, IIR, IER up to 4432Ch) bits 1/2
  Geyserville down/up evaluation interval, 4 P-state down threshold, 5 up threshold, 6 frequency down time-out during
  RC6, 8 engines idle, 10-13 frequency up/down from NFADFL and unslice control (skl02c-al p.947-948; kbl02c-al same).

### 17.4 If nobody ever asks

- [G8] A024h resets to 0: GT writes no request to the PCU and keeps the hardware counters at 0 (p.1360-1362). What clock
  the power controller then gives the render engine is not stated anywhere (GAPS). Firmware may have set any of these.
- Check: read A008h, A01Ch, A024h after wake; time a fixed job (PIPE_CONTROL timestamps are in a fixed time base, not
  GT clocks), then raise the request and time it again.
- Link to the ring / last-level-cache clock: nothing found beyond the word "MLC ratio" for the GT ratio. No coupling rule
  or ring frequency register is documented (GAPS).

### 17.5 Render standby (RC6) and force wake [G8 unless marked]

| Offset | Register | Page |
|---|---|---|
| A090h | RC control: 31 hardware state machine enable, 27 evaluation-interval method, 28 time-out method, 20 RC1e, 18 RC6 (17, 16 deeper states unused on BDW); "enable modes first, then bit 31; disable modes first, then bit 31" | p.1357-1358 |
| A094h | software target state 18:16 (000 RC0, 100 RC6) | p.1359 |
| A0A8h-A0C0h | RC evaluation interval, idle hysteresis (A0ACh, not above 5 ms), promotion timers, minimum RC0 time (A0B0h) | p.1338-1344, p.1599 |
| A098h-A0A4h | wake-rate limits, wake counter | p.1350-1353 |

- Force wake keeps the GT from powering down (bdw-vol02c p.535); no volume says it raises or holds a frequency. A held
  force wake and the clock request are separate mechanisms as far as documented.
- CHV asks for force wake around ELSP writes (chv-vol02c p.325).

### 17.6 EU, subslice and slice power gating

- [G9] R_PWR_CLK_STATE bit 31 = 0 means "no specific power state", all other bits ignored (skl02c-mz p.639-640). It must
  be set and valid only when slice shutdown is used or render power gating is enabled in "POWERGATE_ENABLE" (p.640), a
  register not listed. On GT2 the documented way to leave everything as it is, is 0.
- [G9] With bit 31 set: subslice and EU fields restrict what is powered (16.9); values below the maximum cost throughput.
- [G9] Per-slice / per-subslice power gate control registers exist (skl/kbl02c, "Power Gate Control Request"); they are
  hardware messaging registers, not a driver interface.

### 17.7 What can limit linear-buffer throughput (reset defaults worth checking)

Read each register after wake before changing anything: firmware may already differ from the reset value.

| Setting | Reset value | Why it matters | Source |
|---|---|---|---|
| PAT entries 40E0h/40E4h (8 bytes; entry 0 = bits 7:0 of 40E0h) [G9] | 03030303h both: every entry 03h | byte = 1:0 type (3 WB), 3:2 target where 00 = "Override to eLLC Only. This setting overrides the memory_object_control_state", 5:4 age. A part without eDRAM then may not use the LLC at all for PPGTT pages whose PTE selects such an entry. Try 3Bh (WB, LLC only, age 3) or 3Fh (eLLC/LLC, age 3) and measure | apl-vol02b p.1066-1067; skl02c-mz p.526-527, p.663-664 |
| L3CNTLREG 7034h | default 0 (fields show 30h) | with no ways assigned the data port has no L3 allocation; see 16.9 for 60000060h (GT2) | skl02c-al p.1103 |
| 4A30h bit 31 [G9] | 0 (0200FE00h) | "Color and Z TLBs ... single memory request per cycle. To achieve a higher throughput ... mmio 04A30h [31] needs to be enabled". The register page calls bit 31 reserved | skl05 p.139, kbl05 p.139, apl-vol04 p.8; skl02c-mz p.1348 |
| B004h bit 7 | 0 (29124100h) | "always needs to be programmed to 1 as part of the BIOS sequence" (GAPS TSV credit fix); firmware should have | skl02c-al p.112 |
| GFX MOCS C800h+4n | index 0 = 30h (use page table), 9 = 3Bh (WB, LLC/eLLC, age 3); 1:0 = 3 at indexes 7-9 and 13-15 | surfaces naming index 0 take the type from the PAT above | skl02c-al p.790-808; values of 1-15 read from their pages |
| LNCF MOCS B020h+4n (two per register) | L3CC = WB only at indexes 9, 25, 41, 57; index 0 = "use binding table", most others UC | data-port writes through any other index bypass L3 | skl02c-al p.1144 ff. (and pages for B024h-B09Ch) |
| GT_MODE 7008h | 0: 8x8 subslice hashing, no cross-slice hashing on GT2 | hashing choice affects rasteriser balance, not stated as a slow default | skl02c-al p.955-956 |
| B004h bit 30 (L3 bank hash disable) | 0 = hashing on | leave | p.112 |
| 9008h IDI control | 181h | QoS and eDRAM hashing only; SKL needs no programming | skl02c-al p.1067 |
| L3SQCREG1 B100h | 00810000h: 32 general, 8 high-priority credits | documented defaults | p.1121 |

- Color (render cache) writes are not an L3 client: the L3 pools are SLM, URB, DC, instruction/state, constants,
  textures (skl07 p.746). Linear render targets therefore depend on the LLC/memory path (PAT, MOCS), not on L3 ways.
- Linear surfaces cost more than tiled ones; a linear base not cache-line aligned is "a very large performance hit in
  addition" (kbl-vol07 p.106, sampling section). Render surface base and pitch should be 64-byte aligned (inference for
  writes).

## 18. Routing the render engine's interrupts to the CPU (added by the driver writer for SPEC D19)

| What | Detail | Source |
|---|---|---|
| GT interrupt 0 | 44300h ISR, 44304h IMR, 44308h IIR, 4430Ch IER; bits 15:0 render CS, 31:16 blitter CS; reset "soft", power well PG0 | skl02c-al p.943-944; kbl02c-al p.952 |
| Render bits used | 0 MI user interrupt, 4 PIPE_CONTROL notify, 8 context switch (3 error, 7 page fault, 11 semaphore wait) | same |
| Engine mask | IMR 20A8h, default FFFFFFFFh; unmasked bits are reported in the IIR and persist until cleared | skl02c-al p.1095; kbl02c-al p.1108 |
| Flow | event, ISR, AND NOT IMR, rising edge sets sticky IIR (write 1 clears; a second event is queued and sets it again), AND IER, ORed by category into MASTER_INT_CTL, AND bit 31, then PCI device 2 (MSI or line) | skl12 p.153-154 |
| Service routine | clear master bit 31, read categories, read and clear the IIRs, set bit 31 | skl12 p.154 |
| Master control 44200h | bit 31 R/W master enable for all graphics interrupts; 30, 24:16 display and PCU pending; 0 render pending; all but bit 31 read only; reset "soft", default 0 | skl02c-mz p.35-37; kbl02c-mz p.37-39 |
| MSI | one message; "if the device writes the same message multiple times, only one of those messages is guaranteed to be serviced" | skl02c-mz, Message Control (PCI AEh) |

Every enable behind the master (added by the glue writer for SPEC D20; kext/irq_line.h reads them and writes none). Each block is ISR,
IMR, IIR, IER at +0, +4, +8, +Ch; all "Reset: soft". PDF pages of the register volumes, the same addresses in both:

| IER | Block (MASTER_INT_CTL pending bit, skl02c-mz p.35-37) | skl02c | kbl02c |
|---|---|---|---|
| 4430Ch (31:16) | GT 0: render 15:0 (bit 0), blitter 31:16 (bit 1) | al p.943 | al p.952 |
| 4431Ch | GT 1: VCS1, VCS2 (bits 2, 3) | al p.945 | al p.954 |
| 4432Ch | GT 2: GTPM (bit 4) | al p.947 | al p.956 |
| 4433Ch | GT 3: video enhancement (bit 6) | al p.949 | al p.958 |
| 4440Ch, 4441Ch, 4442Ch | display pipes A, B, C (bits 16-18); pipe A in power well PG1, B and C in PG2 | al p.470 | al p.476 |
| 4444Ch | display ports (bit 20) | al p.513 | al p.518 |
| 4446Ch | display miscellaneous (bit 22) | al p.511 | al p.516 |
| 4448Ch | audio codec (bit 24) | al p.144 | al p.150 |
| 444ECh | PCU (bit 30) | mz p.541 | mz p.547 |
| C400Ch | south display / PCH (bit 23), "Always on" | mz p.879 | mz p.902 |

